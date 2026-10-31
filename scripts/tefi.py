#!/usr/bin/env python3
import argparse
import contextlib
import dataclasses
import datetime
import fcntl
import hashlib
import itertools
import lzma
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib

LOGFS = ("logfs", 64 << 20, None)
PARAM = ("param", 10 << 20, None)
TOOLSFV = ("toolsfv", 2 << 20, "97745aba-135a-44c3-9adc-05616173c24c")

QUEST_PARAM = "quest_param"
QUEST_SIZE = 0x1E8
PARAM_COPY_OFFSET = 0x800000
FIELDS = {
    "Version": 0x00,
    "CurrStep": 0x28,
    "HlosRemainedCount": 0x30,
    "QuefiRemainedCount": 0x34,
    "SuefiRemainedCount": 0x38,
    "DdrscanRemainedCount": 0x3C,
    "ParamImportRequest": 0xE8,
}
DISARMED = {"Version": 1, "CurrStep": 0, "HlosRemainedCount": 0, "QuefiRemainedCount": 0,
            "SuefiRemainedCount": 0, "DdrscanRemainedCount": 0, "ParamImportRequest": 0}
CONSUMED = dict(DISARMED, CurrStep=3)
STATES = {"disarmed": DISARMED, "consumed": CONSUMED}
LAUNCHER_BOOTS = 3


def armed(boots):
    return dict(DISARMED, CurrStep=3, QuefiRemainedCount=boots)


ARMED = armed(1)

PAYLOAD = "payload.efi"
MANAGED = (PAYLOAD,)
LAST_KMSG = pathlib.Path("/proc/last_kmsg")
LOG_PREFIX = "toolsfv: "
BOOT_LOG_START = "Format: Log Type - Time(microsec)"
MAX_PAYLOAD_SIZE = 4 << 20
FREE_RESERVE = 64 << 10

LZMA_GUID = uuid.UUID("EE4E5898-3914-4259-9D6E-DC7BD79403CF").bytes_le
TOOLS_FV_NAME = uuid.UUID("C4BE3B58-1C19-4881-B101-8D02FCE6708B").bytes_le
LAUNCHER_FILE = uuid.UUID("5CB166DE-B0E1-4448-B043-7A0D34AB99B8").bytes_le

APPLICATION = 10
BOOT_SERVICE_DRIVER = 11
SUBSYSTEMS = {APPLICATION: "UEFI application", BOOT_SERVICE_DRIVER: "boot service driver"}
MAX_IMAGE_SIZE = 16 << 20
SCN_CODE = 0x20
SCN_EXECUTE = 0x20000000
DIR_IMPORT = 1
DIR_SECURITY = 4
DIR_RELOC = 5
DIR_DEBUG = 6
DIR_TLS = 9

FSCK_KNOWN = {
    "There is no label in boot sector, but there is volume label 'LOGFS' stored in root directory",
    "Auto-copying volume label from root directory to boot sector.",
    "Dirty bit is set. Fs was not properly unmounted and some data may be corrupt.",
    "Automatically removing dirty bit.",
    "Leaving filesystem unchanged.",
}
ENTRY_TIMES = (*range(0x0D, 0x12), *range(0x16, 0x1A))
ATTR_LFN = 0x0F
ATTR_LABEL = 0x08
ATTR_ARCHIVE = 0x20
BLKFLSBUF = 0x1261


class Abort(Exception):
    pass


class PeError(ValueError):
    pass


def log(message):
    print(message, flush=True)


def run(*args):
    return subprocess.run(args, capture_output=True, text=True)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def describe_file(name, data):
    return f"{name}: {len(data)} bytes, sha256 {sha256(data)}, crc32 0x{zlib.crc32(data):08X}"


def fields(data):
    return {name: struct.unpack_from("<I", data, offset)[0] for name, offset in FIELDS.items()}


def state_name(data):
    current = fields(data)
    if 1 <= current["QuefiRemainedCount"] <= LAUNCHER_BOOTS and current == armed(current["QuefiRemainedCount"]):
        return "armed"
    return next((name for name, state in STATES.items() if state == current), None)


def state_text(data):
    name = state_name(data)
    if name != "armed":
        return name or describe(data)
    boots = fields(data)["QuefiRemainedCount"]
    return f"armed, {boots} quest boot{'s' * (boots > 1)}"


def describe(data):
    return ", ".join(f"{name} {value}" for name, value in fields(data).items())


def patch(old, target):
    new = bytearray(old)
    allowed = set()
    for name, value in target.items():
        offset = FIELDS[name]
        if struct.unpack_from("<I", old, offset)[0] != value:
            struct.pack_into("<I", new, offset, value)
            allowed.update(range(offset, offset + 4))
    if not {index for index in range(QUEST_SIZE) if old[index] != new[index]} <= allowed or fields(new) != target:
        raise Abort("internal error: patch touched unexpected bytes")
    return bytes(new)


def partition(spec, override):
    label, size, type_guid = spec
    if override:
        device = override
    else:
        matches = []
        for uevent in pathlib.Path("/sys/class/block").glob("*/uevent"):
            entries = dict(line.split("=", 1) for line in uevent.read_text().splitlines() if "=" in line)
            if entries.get("PARTNAME") == label:
                matches.append("/dev/" + entries["DEVNAME"])
        if len(matches) != 1:
            raise Abort(f"partition label {label!r}: expected exactly one device, found {matches}")
        device = matches[0]
        if type_guid:
            found = run("blkid", "-p", "-o", "value", "-s", "PART_ENTRY_TYPE", device).stdout.strip().lower()
            if found != type_guid:
                raise Abort(f"{device} ({label}): partition type {found!r}, expected {type_guid}")

    sysfs = pathlib.Path("/sys/class/block") / pathlib.Path(os.path.realpath(device)).name
    actual = int((sysfs / "size").read_text()) * 512
    if actual != size:
        raise Abort(f"{device} ({label}): size {actual:#x}, expected {size:#x}")
    return device


def private_mount_namespace():
    os.unshare(os.CLONE_NEWNS)
    result = run("mount", "--make-rprivate", "/")
    if result.returncode != 0:
        raise Abort(f"mount --make-rprivate / failed: {result.stderr.strip()}")


def unused_and_uncached(device):
    try:
        fd = os.open(device, os.O_RDONLY | os.O_EXCL | os.O_CLOEXEC)
    except OSError as error:
        raise Abort(f"{device} is in use (mounted?): {error}")
    try:
        fcntl.ioctl(fd, BLKFLSBUF, 0)
    finally:
        os.close(fd)


def pread(device, offset, size):
    fd = os.open(device, os.O_RDONLY | os.O_CLOEXEC)
    try:
        data = os.pread(fd, size, offset)
    finally:
        os.close(fd)
    if len(data) != size:
        raise Abort(f"short read from {device} at {offset:#x}")
    return data


def fsck(device, volume):
    result = run("fsck.fat", "-n", device)
    lines = [line.strip() for line in result.stdout.splitlines()[1:] if line.strip()]
    unknown = [line for line in lines[:-1] if line not in FSCK_KNOWN]
    match = re.fullmatch(re.escape(device) + r": \d+ files, (\d+)/(\d+) clusters", lines[-1] if lines else "")
    if result.returncode not in (0, 1) or unknown or not match:
        raise Abort(f"fsck.fat -n {device} ({result.returncode}):\n{result.stdout}{result.stderr}")
    if int(match[1]) != volume.last - 1 - volume.free() or int(match[2]) != volume.last - 1:
        raise Abort(f"fsck.fat summary {lines[-1]!r} does not match the FAT")
    log(f"fsck.fat -n: {lines[-1]}, {len(lines) - 1} known notes")
    return lines[:-1]


@contextlib.contextmanager
def mounted(device, mode):
    unused_and_uncached(device)
    mountpoint = tempfile.mkdtemp(prefix="logfs.")
    result = run("mount", "-t", "vfat", "-o", f"{mode},noatime,nodev,nosuid,noexec", device, mountpoint)
    if result.returncode != 0:
        os.rmdir(mountpoint)
        raise Abort(f"mount -o {mode} {device} failed: {result.stderr.strip()}")
    try:
        yield pathlib.Path(mountpoint)
    finally:
        result = run("umount", mountpoint)
        if result.returncode != 0:
            raise Abort(f"umount {mountpoint} failed: {result.stderr.strip()}")
        os.rmdir(mountpoint)
    unused_and_uncached(device)


def fsync_dir(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def make_dirs_durable(path):
    missing = []
    while not path.exists():
        missing.append(path)
        path = path.parent
    for directory in reversed(missing):
        directory.mkdir()
        fsync_dir(directory.parent)


def backup(directory, action, files):
    stamp = f"{datetime.datetime.now():%Y%m%d-%H%M%S}-{action}"
    files = dict(files, SHA256SUMS="".join(f"{sha256(data)}  {name}\n" for name, data in files.items()).encode())
    path = directory / stamp
    try:
        make_dirs_durable(directory)
        for index in itertools.count(2):
            try:
                path.mkdir()
                break
            except FileExistsError:
                path = directory / f"{stamp}-{index}"
        fsync_dir(directory)
        for name, data in files.items():
            with open(path / name, "xb") as file:
                file.write(data)
                file.flush()
                os.fsync(file.fileno())
                os.posix_fadvise(file.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
            if (path / name).read_bytes() != data:
                raise Abort(f"backup {path / name} does not read back")
        fsync_dir(path)
    except OSError as error:
        raise Abort(f"backup to {path} failed, nothing written: {error}")
    log(f"backup: {path}")
    return path


@dataclasses.dataclass
class Entry:
    name: str
    slots: tuple
    attribute: int
    cluster: int
    size: int


class Volume:
    def __init__(self, image):
        if image[0x36:0x3E] != b"FAT12   " or image[0x1FE:0x200] != b"\x55\xaa":
            raise Abort("logfs is not the expected FAT12 volume")
        sector = struct.unpack_from("<H", image, 0x0B)[0]
        root_entries = struct.unpack_from("<H", image, 0x11)[0]
        total = struct.unpack_from("<H", image, 0x13)[0] or struct.unpack_from("<I", image, 0x20)[0]
        self.fat = struct.unpack_from("<H", image, 0x0E)[0] * sector
        self.fat_size = struct.unpack_from("<H", image, 0x16)[0] * sector
        self.copies = image[0x10]
        root = self.fat + self.copies * self.fat_size
        self.root = range(root, root + root_entries * 32)
        self.data = root + -(-root_entries * 32 // sector) * sector
        self.cluster_size = image[0x0D] * sector
        self.end = total * sector
        self.last = (self.end - self.data) // self.cluster_size + 1
        tables = {bytes(image[self.fat + index * self.fat_size:self.fat + (index + 1) * self.fat_size])
                  for index in range(self.copies)}
        if len(tables) != 1:
            raise Abort("logfs FAT copies differ")
        self.table = tables.pop()

    def layout(self):
        return self.root, self.data, self.cluster_size, self.fat, self.fat_size, self.copies, self.end

    def entry(self, cluster):
        word = struct.unpack_from("<H", self.table, cluster + cluster // 2)[0]
        return word >> 4 if cluster & 1 else word & 0xFFF

    def free(self):
        return sum(self.entry(cluster) == 0 for cluster in range(2, self.last + 1))

    def chain(self, entry):
        count = -(-entry.size // self.cluster_size)
        if count == 0:
            if entry.cluster != 0:
                raise Abort(f"{entry.name}: empty file with cluster {entry.cluster}")
            return []
        clusters = [entry.cluster]
        while True:
            if not 2 <= clusters[-1] <= self.last:
                raise Abort(f"{entry.name}: cluster {clusters[-1]} out of range")
            following = self.entry(clusters[-1])
            if following >= 0xFF8:
                break
            if len(clusters) == count:
                raise Abort(f"{entry.name}: cluster chain longer than {entry.size} bytes")
            clusters.append(following)
        if len(clusters) != count or len(set(clusters)) != count:
            raise Abort(f"{entry.name}: cluster chain does not match {entry.size} bytes")
        return clusters

    def offset(self, cluster):
        return self.data + (cluster - 2) * self.cluster_size

    def read(self, image, entry):
        data = b"".join(image[self.offset(cluster):self.offset(cluster) + self.cluster_size]
                        for cluster in self.chain(entry))
        return data[:entry.size]


def lfn_checksum(short_name):
    total = 0
    for byte in short_name:
        total = (((total & 1) << 7) + (total >> 1) + byte) & 0xFF
    return total


def long_name(image, slots, short_name):
    parts = {}
    for index, slot in enumerate(slots):
        entry = image[slot:slot + 32]
        ordinal = entry[0] & 0x1F
        if (entry[13] != lfn_checksum(short_name) or ordinal != len(slots) - index or
                bool(entry[0] & 0x40) != (index == 0)):
            return None
        parts[ordinal] = entry[1:11] + entry[14:26] + entry[28:32]
    text = b"".join(parts[ordinal] for ordinal in sorted(parts)).decode("utf-16-le", "replace")
    return text.split("\0")[0] if parts else None


def short_name(entry):
    base = bytes([0xE5 if entry[0] == 0x05 else entry[0]]) + entry[1:8]
    base, ext = base.rstrip(b" ").decode("latin-1"), entry[8:11].rstrip(b" ").decode("latin-1")
    base = base.lower() if entry[0x0C] & 0x08 else base
    ext = ext.lower() if entry[0x0C] & 0x10 else ext
    return f"{base}.{ext}" if ext else base


def entries(image, volume):
    found = {}
    pending = []
    for slot in range(volume.root.start, volume.root.stop, 32):
        entry = image[slot:slot + 32]
        if entry[0] == 0x00:
            break
        if entry[0] == 0xE5:
            pending = []
        elif entry[0x0B] == ATTR_LFN:
            pending.append(slot)
        else:
            name = long_name(image, pending, entry[:11]) or short_name(entry)
            key = "\0label" if entry[0x0B] & ATTR_LABEL else name.lower()
            if key in found:
                raise Abort(f"two root directory entries named {name!r}")
            found[key] = Entry(name, (*pending, slot), entry[0x0B],
                               struct.unpack_from("<H", entry, 0x1A)[0], struct.unpack_from("<I", entry, 0x1C)[0])
            pending = []
    return found


def quest_block(volume, files):
    entry = files.get(QUEST_PARAM)
    if entry is None or entry.size != QUEST_SIZE or len(volume.chain(entry)) != 1:
        raise Abort(f"logfs:\\{QUEST_PARAM} is missing or not a single {QUEST_SIZE:#x}-byte cluster")
    return volume.offset(entry.cluster)


def copy_fat_entry(target, source, table, cluster):
    offset = table + cluster + cluster // 2
    keep = 0xF000 if cluster % 2 == 0 else 0x000F
    word = (struct.unpack_from("<H", target, offset)[0] & keep) | (struct.unpack_from("<H", source, offset)[0] & ~keep)
    struct.pack_into("<H", target, offset, word & 0xFFFF)


def check_changes(before, after, data, quest):
    old, new = Volume(before), Volume(after)
    if old.layout() != new.layout():
        raise Abort("logfs layout changed")
    old_entries, new_entries = entries(before, old), entries(after, new)
    others = set(old_entries) - set(MANAGED)
    if set(new_entries) - set(MANAGED) != others:
        raise Abort("root directory entries other than the payload appeared or vanished")
    if {name for name in MANAGED if name in new_entries} != ({PAYLOAD} if data is not None else set()):
        raise Abort(f"after the write: {sorted(name for name in MANAGED if name in new_entries)}")
    for name in others:
        if old_entries[name].slots != new_entries[name].slots:
            raise Abort(f"root directory entry {old_entries[name].name!r} moved")

    removed = [old_entries[name] for name in MANAGED if name in old_entries]
    freed = {cluster for entry in removed for cluster in old.chain(entry)}
    old_slots = {slot for entry in removed for slot in entry.slots}
    taken = {slot for name in others for slot in old_entries[name].slots}
    allocated, new_slots = [], set()
    if data is not None:
        entry = new_entries[PAYLOAD]
        if entry.attribute & ~ATTR_ARCHIVE or entry.size != len(data):
            raise Abort(f"{PAYLOAD}: attribute {entry.attribute:#x}, size {entry.size}")
        allocated = new.chain(entry)
        if any(old.entry(cluster) != 0 and cluster not in freed for cluster in allocated):
            raise Abort(f"{PAYLOAD} took clusters that were in use")
        if new.read(after, entry) != data:
            raise Abort(f"{PAYLOAD} clusters do not hold the payload")
        new_slots = set(entry.slots)
        if new_slots & taken or any(before[slot] not in (0x00, 0xE5) and slot not in old_slots for slot in new_slots):
            raise Abort(f"{PAYLOAD} directory entry overwrote a used slot")

    expected = bytearray(before)
    for slot in old_slots - new_slots:
        if after[slot] != 0xE5 or after[slot + 1:slot + 32] != before[slot + 1:slot + 32]:
            raise Abort(f"removed directory entry at {slot:#x} is not just marked deleted")
    for slot in old_slots | new_slots:
        expected[slot:slot + 32] = after[slot:slot + 32]
    for cluster in freed - set(allocated):
        if new.entry(cluster) != 0:
            raise Abort(f"cluster {cluster} of a removed file was not freed")
    for cluster in freed | set(allocated):
        for copy in range(old.copies):
            copy_fat_entry(expected, after, old.fat + copy * old.fat_size, cluster)
    for cluster in allocated:
        expected[old.offset(cluster):old.offset(cluster) + old.cluster_size] = \
            after[old.offset(cluster):old.offset(cluster) + old.cluster_size]

    block = quest_block(old, old_entries)
    if after[block:block + QUEST_SIZE] != quest:
        raise Abort(f"{QUEST_PARAM} cluster does not hold the new bytes")
    if quest != before[block:block + QUEST_SIZE]:
        expected[block:block + QUEST_SIZE] = quest
        slot = old_entries[QUEST_PARAM].slots[-1]
        for field in ENTRY_TIMES:
            expected[slot + field] = after[slot + field]
        expected[slot + 0x0B] |= after[slot + 0x0B] & ATTR_ARCHIVE
    if bytes(expected) != after:
        first = next(index for index in range(len(after)) if after[index] != expected[index])
        raise Abort(f"unexpected change at logfs offset {first:#x}")
    log(f"partition diff: only {len(old_slots | new_slots)} payload directory slots, {len(freed)} freed and "
        f"{len(allocated)} allocated clusters" + (f", {QUEST_PARAM} data and entry times" if quest !=
                                                  before[block:block + QUEST_SIZE] else ""))


def check_pe(data, subsystems, max_file_size):
    try:
        return checked_pe(data, subsystems, max_file_size)
    except struct.error as error:
        raise PeError(f"truncated: {error}") from None


def need(condition, message):
    if not condition:
        raise PeError(message)


def checked_pe(data, subsystems, max_file_size):
    def u16(offset):
        return struct.unpack_from("<H", data, offset)[0]

    def u32(offset):
        return struct.unpack_from("<I", data, offset)[0]

    def file_offset(rva, size):
        for start, end, (raw_pointer, raw_size), _ in spans:
            if start <= rva and rva + size <= end and rva + size - start <= raw_size:
                return raw_pointer + rva - start
        return None

    need(0x40 <= len(data) <= max_file_size and data[:2] == b"MZ", f"not an MZ image of 0x40..{max_file_size:#x} bytes")
    pe = u32(0x3C)
    need(pe + 24 <= len(data) and data[pe:pe + 4] == b"PE\0\0", "no PE signature")
    machine, sections, optional_size, characteristics = u16(pe + 4), u16(pe + 6), u16(pe + 20), u16(pe + 22)
    need(machine == 0xAA64, f"machine {machine:#x} is not AArch64")
    need(characteristics & 0x0002, "not an executable image")
    need(not characteristics & 0x0001, "relocations stripped: LoadImage only accepts the link address")
    optional = pe + 24
    need(optional_size >= 112 and optional + optional_size <= len(data), "optional header truncated")
    need(u16(optional) == 0x20B, "not PE32+")
    entry, section_align, file_align = u32(optional + 16), u32(optional + 32), u32(optional + 36)
    image_size, headers_size, subsystem = u32(optional + 56), u32(optional + 60), u16(optional + 68)
    rva_count = u32(optional + 108)
    need(subsystem in subsystems, f"subsystem {subsystem}, expected one of {sorted(subsystems)}")
    need(rva_count <= 16 and optional_size == 112 + 8 * rva_count, "data directory count does not match the header")
    need(all(value and not value & (value - 1) for value in (section_align, file_align)) and file_align <= section_align,
         f"alignment {section_align:#x}/{file_align:#x}")
    table = optional + optional_size
    need(1 <= sections <= 96 and table + 40 * sections <= headers_size <= len(data), "section table or headers truncated")
    need(headers_size < image_size <= MAX_IMAGE_SIZE and image_size % section_align == 0, f"SizeOfImage {image_size:#x}")

    spans = []
    for index in range(sections):
        virtual_size, va, raw_size, raw_pointer = struct.unpack_from("<IIII", data, table + 40 * index + 8)
        flags = u32(table + 40 * index + 36)
        size = max(virtual_size, raw_size)
        need(size and va >= headers_size and va % section_align == 0 and va + size <= image_size,
             f"section {index} at {va:#x}+{size:#x} is outside the image")
        need(not raw_size or headers_size <= raw_pointer <= raw_pointer + raw_size <= len(data),
             f"section {index} data is outside the file")
        spans.append((va, va + size, (raw_pointer, min(raw_size, virtual_size or raw_size)), flags))
    spans.sort()
    need(all(left[1] <= right[0] for left, right in zip(spans, spans[1:])), "sections overlap")
    need(entry % 4 == 0 and any(start <= entry < end and flags & (SCN_CODE | SCN_EXECUTE)
                                for start, end, _, flags in spans),
         f"entry point {entry:#x} is not in an executable section")

    directories = [struct.unpack_from("<II", data, optional + 112 + 8 * index) for index in range(rva_count)]
    for index, (rva, size) in enumerate(directories):
        if not rva and not size:
            continue
        need(index not in (DIR_IMPORT, DIR_TLS), f"data directory {index}: imports and TLS are not supported")
        if index == DIR_SECURITY:
            need(headers_size <= rva <= rva + size <= len(data), "certificate table is outside the file")
        else:
            need(size and file_offset(rva, size) is not None, f"data directory {index} is outside the section data")

    if rva_count > DIR_RELOC and directories[DIR_RELOC][1]:
        offset = file_offset(*directories[DIR_RELOC])
        end = offset + directories[DIR_RELOC][1]
        while offset < end:
            need(offset + 8 <= end, f"relocation block at {offset:#x}")
            page, block = u32(offset), u32(offset + 4)
            need(block >= 8 and block % 2 == 0 and offset + block <= end and page % 0x1000 == 0,
                 f"relocation block at {offset:#x}")
            for item in range(offset + 8, offset + block, 2):
                kind, target = u16(item) >> 12, page + (u16(item) & 0xFFF)
                need(kind == 0 or (kind == 10 and file_offset(target, 8) is not None),
                     f"relocation type {kind} at {target:#x}")
            offset += block

    if rva_count > DIR_DEBUG and directories[DIR_DEBUG][1]:
        rva, size = directories[DIR_DEBUG]
        need(size % 28 == 0, "debug directory size")
        start = file_offset(rva, size)
        for offset in range(start, start + size, 28):
            kind, data_size, data_rva, data_pointer = u32(offset + 12), u32(offset + 16), u32(offset + 20), \
                u32(offset + 24)
            if not data_size:
                continue
            location = file_offset(data_rva, data_size)
            need(location is not None and location == data_pointer, f"debug data at {data_rva:#x}")
            if kind == 2:
                header = {b"RSDS": 24, b"NB10": 16, b"MTOC": 20}.get(data[location:location + 4])
                need(header and b"\0" in data[location + header:location + data_size], "CodeView entry without a name")
    return subsystem


def check_payload(data):
    try:
        return SUBSYSTEMS[check_pe(data, SUBSYSTEMS, MAX_PAYLOAD_SIZE)]
    except PeError as error:
        raise Abort(f"payload: {error}") from None


def holds_launcher(toolsfv):
    index = toolsfv.find(LZMA_GUID)
    if index < 4 or toolsfv[index - 1] != 0x02:
        return False
    section = index - 4
    size = int.from_bytes(toolsfv[section:section + 3], "little")
    start = section + struct.unpack_from("<H", toolsfv, index + 16)[0]
    try:
        inner = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE).decompress(toolsfv[start:section + size],
                                                                          max_length=MAX_IMAGE_SIZE)
    except lzma.LZMAError:
        return False
    return TOOLS_FV_NAME in inner and LAUNCHER_FILE in inner


@dataclasses.dataclass
class State:
    image: bytes
    volume: Volume
    files: dict
    notes: list
    quest: bytes
    param: bytes
    toolsfv_sha256: str
    launcher: bool


def read_state(logfs, param, toolsfv):
    unused_and_uncached(logfs)
    image = pread(logfs, 0, LOGFS[1])
    volume = Volume(image)
    files = entries(image, volume)
    notes = fsck(logfs, volume)
    block = quest_block(volume, files)
    quest = image[block:block + QUEST_SIZE]
    with mounted(logfs, "ro") as root:
        if (root / QUEST_PARAM).read_bytes() != quest:
            raise Abort(f"logfs:\\{QUEST_PARAM} read through the mount differs from its raw cluster")
    toolsfv_image = pread(toolsfv, 0, TOOLSFV[1])
    return State(image, volume, files, notes, quest, pread(param, PARAM_COPY_OFFSET, QUEST_SIZE),
                 sha256(toolsfv_image), holds_launcher(toolsfv_image))


def launcher_output(text):
    start = text.rfind(BOOT_LOG_START)
    if start < 0:
        return None
    return [line.strip() for line in text[start:].splitlines() if LOG_PREFIX in line]


def show(state):
    log(f"toolsfv: {'launcher' if state.launcher else 'NO launcher'}, sha256 {state.toolsfv_sha256}")
    log(f"logfs free: {state.volume.free() * state.volume.cluster_size} bytes")
    for name in MANAGED:
        log(describe_file(name, state.volume.read(state.image, state.files[name])) if name in state.files
            else f"{name}: none")
    log(f"quest_param: {state_text(state.quest)}" +
        ("" if state.param == state.quest else f"; param copy {state_text(state.param)}"))
    if state_name(state.quest) == "armed":
        if not state.launcher:
            log("next boot: quest boot, but toolsfv holds no launcher")
        elif PAYLOAD in state.files:
            log(f"next boot: quest boot, the launcher runs {PAYLOAD}")
        else:
            log(f"next boot: quest boot, but there is no {PAYLOAD}")
    else:
        log("next boot: normal")
    try:
        lines = launcher_output(LAST_KMSG.read_text("latin-1"))
    except OSError as error:
        log(f"{LAST_KMSG}: {error.strerror}")
        return
    if lines is None:
        log(f"{LAST_KMSG} holds no firmware log of this boot")
        return
    log(f"launcher output this boot ({LAST_KMSG}):" if lines else f"no launcher output this boot ({LAST_KMSG})")
    for line in lines:
        log(f"  {line}")


def check_param(state):
    copy = fields(state.param)
    if copy["Version"] != 1 or copy["ParamImportRequest"] != 0 or state_name(state.param) is None:
        raise Abort(f"param copy is not a known quest state with ParamImportRequest 0: {describe(state.param)}")


def write(logfs, data, old_quest, quest):
    with mounted(logfs, "rw") as root:
        for name in MANAGED:
            if (root / name).exists():
                (root / name).unlink()
        if data is not None:
            with open(root / PAYLOAD, "xb") as file:
                file.write(data)
                file.flush()
                os.fsync(file.fileno())
        if quest != old_quest:
            with open(root / QUEST_PARAM, "r+b") as file:
                if file.read() != old_quest:
                    raise Abort(f"{QUEST_PARAM} changed since it was read")
                file.seek(0)
                file.write(quest)
                file.flush()
                os.fsync(file.fileno())
        fsync_dir(root)


def verify(logfs, param, state, data, quest):
    after = pread(logfs, 0, LOGFS[1])
    check_changes(state.image, after, data, quest)
    volume = Volume(after)
    if fsck(logfs, volume) != state.notes:
        raise Abort("fsck.fat notes changed")
    with mounted(logfs, "ro") as root:
        present = [name for name in MANAGED if (root / name).exists()]
        content = (root / PAYLOAD).read_bytes() if PAYLOAD in present else None
        mounted_quest = (root / QUEST_PARAM).read_bytes()
    if present != ([PAYLOAD] if data is not None else []) or content != data or mounted_quest != quest:
        raise Abort(f"a fresh read-only mount shows {present}, payload matches {content == data}, "
                    f"{QUEST_PARAM} {describe(mounted_quest)}")
    if pread(param, PARAM_COPY_OFFSET, QUEST_SIZE) != state.param:
        raise Abort("param copy changed, it must not")
    return after


def load_backup(path):
    try:
        sums = dict(reversed(line.split("  ", 1)) for line in (path / "SHA256SUMS").read_text().splitlines())
        image = (path / "logfs.img").read_bytes()
    except (OSError, ValueError) as error:
        raise Abort(f"backup {path}: {error}") from None
    if sha256(image) != sums.get("logfs.img") or len(image) != LOGFS[1]:
        raise Abort(f"{path}/logfs.img does not match SHA256SUMS or is not {LOGFS[1]:#x} bytes")
    volume = Volume(image)
    block = quest_block(volume, entries(image, volume))
    quest = image[block:block + QUEST_SIZE]
    state = state_name(quest)
    if state is None:
        raise Abort(f"the backup's {QUEST_PARAM} is not a known quest state: {describe(quest)}")
    if state == "armed":
        log(f"the backup's {QUEST_PARAM} is armed, restoring it disarmed")
        image = image[:block] + patch(quest, DISARMED) + image[block + QUEST_SIZE:]
    return image


def write_raw(logfs, image):
    try:
        fd = os.open(logfs, os.O_RDWR | os.O_EXCL | os.O_CLOEXEC)
    except OSError as error:
        raise Abort(f"{logfs} is in use: {error}")
    try:
        if os.pwrite(fd, image, 0) != len(image):
            raise Abort("short write")
        os.fsync(fd)
        fcntl.ioctl(fd, BLKFLSBUF, 0)
    finally:
        os.close(fd)
    if pread(logfs, 0, len(image)) != image:
        raise Abort("read-back differs from the backup")


def restore(args, logfs, state):
    image = load_backup(args.restore)
    if image == state.image:
        log("logfs already equals the backup")
        return
    if args.dry_run:
        log("dry run: nothing written")
        return
    backup_path = backup(args.backup_dir, "restore", {"logfs.img": state.image})
    try:
        write_raw(logfs, image)
        volume = Volume(image)
        fsck(logfs, volume)
    except (Abort, OSError) as error:
        raise Abort(f"{error}\n!!! logfs WAS WRITTEN with {args.restore}/logfs.img and may be inconsistent. "
                    f"Do not reboot. Previous content: {backup_path}.") from None
    log(f"logfs restored from {args.restore}")


def main():
    parser = argparse.ArgumentParser(description="Run a UEFI application before Android on every boot, through the "
                                                 "toolsfv launcher (run on the headset as root)")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--install", type=pathlib.Path, metavar="EFI",
                        help=f"install EFI as logfs:\\{PAYLOAD} and arm a quest boot, the launcher keeps it armed")
    action.add_argument("--uninstall", action="store_true", help="remove the payload and disarm")
    action.add_argument("--status", action="store_true", help="show the payload, quest state and this boot's launcher output")
    action.add_argument("--restore", type=pathlib.Path, metavar="BACKUP",
                        help="write a backup's logfs back (an armed one disarmed)")
    parser.add_argument("--dry-run", action="store_true", help="do every check, write nothing")
    parser.add_argument("--backup-dir", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent / "tefi_backups")
    parser.add_argument("--logfs-dev", help=argparse.SUPPRESS)
    parser.add_argument("--param-dev", help=argparse.SUPPRESS)
    parser.add_argument("--toolsfv-dev", help=argparse.SUPPRESS)
    args = parser.parse_args()

    if os.geteuid() != 0:
        raise Abort("run as root")
    private_mount_namespace()
    logfs = partition(LOGFS, args.logfs_dev)
    param = partition(PARAM, args.param_dev)
    toolsfv = partition(TOOLSFV, args.toolsfv_dev)
    state = read_state(logfs, param, toolsfv)
    show(state)
    if args.status:
        return
    if args.restore:
        restore(args, logfs, state)
        return

    if state_name(state.quest) is None:
        raise Abort(f"logfs:\\{QUEST_PARAM} is not a known quest state: {describe(state.quest)}")
    check_param(state)
    data = None
    if args.install:
        if not state.launcher:
            raise Abort("toolsfv does not hold the launcher: flash build/launcher/toolsfv_launcher.img first")
        try:
            data = args.install.read_bytes()
        except OSError as error:
            raise Abort(f"cannot read {args.install}: {error}") from None
        log(describe_file(f"new {PAYLOAD}", data) + f", {check_payload(data)}")
        reclaimed = sum(len(state.volume.chain(state.files[name])) for name in MANAGED if name in state.files)
        free_after = (state.volume.free() + reclaimed - -(-len(data) // state.volume.cluster_size)) * \
            state.volume.cluster_size
        if free_after < FREE_RESERVE:
            raise Abort(f"only {free_after} bytes of logfs would stay free, keep at least {FREE_RESERVE}")
        quest = patch(state.quest, ARMED)
    else:
        quest = patch(state.quest, DISARMED)
        if quest == state.quest and not any(name in state.files for name in MANAGED):
            log("nothing to uninstall")
            return

    log(f"{QUEST_PARAM}: {state_text(state.quest)} -> {state_text(quest)}")
    if args.dry_run:
        log("dry run: nothing written")
        return
    action = "install" if args.install else "uninstall"
    backup_path = backup(args.backup_dir, action, {
        "logfs.img": state.image, "quest_param.logfs": state.quest, "quest_param.param": state.param,
        **{name: state.volume.read(state.image, state.files[name]) for name in MANAGED if name in state.files}})
    try:
        write(logfs, data, state.quest, quest)
        verify(logfs, param, state, data, quest)
    except (Abort, OSError) as error:
        raise Abort(f"{error}\n!!! logfs WAS WRITTEN ({action}) and may be armed. Do not reboot until --status "
                    f"looks right.\n!!! Previous content: {backup_path} (--restore {backup_path}).") from None
    show(read_state(logfs, param, toolsfv))


if __name__ == "__main__":
    try:
        main()
    except Abort as error:
        print(f"ABORT: {error}", file=sys.stderr)
        sys.exit(1)
