#!/usr/bin/env python3
import argparse
import dataclasses
import fcntl
import hashlib
import os
import pathlib
import re
import struct
import sys
import zlib

import pe_check
import quest_param as qp

PAYLOAD = "payload.efi"
CONSUMED = "payload.ran"
MANAGED = (PAYLOAD, CONSUMED)
LOG = "toolsfv.log"
MAX_PAYLOAD_SIZE = 4 << 20
LOG_RESERVE = 64 << 10
SUBSYSTEMS = {pe_check.APPLICATION: "UEFI application", pe_check.BOOT_SERVICE_DRIVER: "boot service driver"}
ATTR_LFN = 0x0F
ATTR_LABEL = 0x08
ATTR_ARCHIVE = 0x20


@dataclasses.dataclass
class Entry:
    name: str
    slots: tuple
    attribute: int
    cluster: int
    size: int


class Volume:
    def __init__(self, image):
        self.root, self.data, self.cluster_size = qp.fat_layout(image)
        sector = struct.unpack_from("<H", image, 0x0B)[0]
        total = struct.unpack_from("<H", image, 0x13)[0] or struct.unpack_from("<I", image, 0x20)[0]
        self.fat = struct.unpack_from("<H", image, 0x0E)[0] * sector
        self.fat_size = struct.unpack_from("<H", image, 0x16)[0] * sector
        self.copies = image[0x10]
        self.end = total * sector
        self.last = (self.end - self.data) // self.cluster_size + 1
        tables = {bytes(image[self.fat + index * self.fat_size:self.fat + (index + 1) * self.fat_size])
                  for index in range(self.copies)}
        if len(tables) != 1:
            raise qp.Abort("logfs FAT copies differ")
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
                raise qp.Abort(f"{entry.name}: empty file with cluster {entry.cluster}")
            return []
        clusters = [entry.cluster]
        while True:
            if not 2 <= clusters[-1] <= self.last:
                raise qp.Abort(f"{entry.name}: cluster {clusters[-1]} out of range")
            following = self.entry(clusters[-1])
            if following >= 0xFF8:
                break
            if len(clusters) == count:
                raise qp.Abort(f"{entry.name}: cluster chain longer than {entry.size} bytes")
            clusters.append(following)
        if len(clusters) != count or len(set(clusters)) != count:
            raise qp.Abort(f"{entry.name}: cluster chain does not match {entry.size} bytes")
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
                raise qp.Abort(f"two root directory entries named {name!r}")
            found[key] = Entry(name, (*pending, slot), entry[0x0B],
                               struct.unpack_from("<H", entry, 0x1A)[0], struct.unpack_from("<I", entry, 0x1C)[0])
            pending = []
    return found


def copy_fat_entry(target, source, table, cluster):
    offset = table + cluster + cluster // 2
    keep = 0xF000 if cluster % 2 == 0 else 0x000F
    word = (struct.unpack_from("<H", target, offset)[0] & keep) | (struct.unpack_from("<H", source, offset)[0] & ~keep)
    struct.pack_into("<H", target, offset, word & 0xFFFF)


def check_changes(before, after, data):
    old, new = Volume(before), Volume(after)
    if old.layout() != new.layout():
        raise qp.Abort("logfs layout changed")
    old_entries, new_entries = entries(before, old), entries(after, new)
    others = set(old_entries) - set(MANAGED)
    if set(new_entries) - set(MANAGED) != others:
        raise qp.Abort("root directory entries other than the payload appeared or vanished")
    if {name for name in MANAGED if name in new_entries} != ({PAYLOAD} if data is not None else set()):
        raise qp.Abort(f"after the write: {sorted(name for name in MANAGED if name in new_entries)}")
    for name in others:
        if old_entries[name].slots != new_entries[name].slots:
            raise qp.Abort(f"root directory entry {old_entries[name].name!r} moved")

    removed = [old_entries[name] for name in MANAGED if name in old_entries]
    freed = {cluster for entry in removed for cluster in old.chain(entry)}
    old_slots = {slot for entry in removed for slot in entry.slots}
    taken = {slot for name in others for slot in old_entries[name].slots}
    allocated, new_slots = [], set()
    if data is not None:
        entry = new_entries[PAYLOAD]
        if entry.attribute & ~ATTR_ARCHIVE or entry.size != len(data):
            raise qp.Abort(f"{PAYLOAD}: attribute {entry.attribute:#x}, size {entry.size}")
        allocated = new.chain(entry)
        if any(old.entry(cluster) != 0 and cluster not in freed for cluster in allocated):
            raise qp.Abort(f"{PAYLOAD} took clusters that were in use")
        if new.read(after, entry) != data:
            raise qp.Abort(f"{PAYLOAD} clusters do not hold the payload")
        new_slots = set(entry.slots)
        if new_slots & taken or any(before[slot] not in (0x00, 0xE5) and slot not in old_slots for slot in new_slots):
            raise qp.Abort(f"{PAYLOAD} directory entry overwrote a used slot")

    expected = bytearray(before)
    for slot in old_slots - new_slots:
        if after[slot] != 0xE5 or after[slot + 1:slot + 32] != before[slot + 1:slot + 32]:
            raise qp.Abort(f"removed directory entry at {slot:#x} is not just marked deleted")
    for slot in old_slots | new_slots:
        expected[slot:slot + 32] = after[slot:slot + 32]
    for cluster in freed - set(allocated):
        if new.entry(cluster) != 0:
            raise qp.Abort(f"cluster {cluster} of a removed file was not freed")
    for cluster in freed | set(allocated):
        for copy in range(old.copies):
            copy_fat_entry(expected, after, old.fat + copy * old.fat_size, cluster)
    for cluster in allocated:
        expected[old.offset(cluster):old.offset(cluster) + old.cluster_size] = \
            after[old.offset(cluster):old.offset(cluster) + old.cluster_size]
    if bytes(expected) != after:
        first = next(index for index in range(len(after)) if after[index] != expected[index])
        raise qp.Abort(f"unexpected change at logfs offset {first:#x}")
    qp.log(f"partition diff: only {len(old_slots | new_slots)} directory slots, {len(freed)} freed and "
           f"{len(allocated)} allocated clusters changed")


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def describe(name, data):
    return f"{name}: {len(data)} bytes, sha256 {sha256(data)}, crc32 0x{zlib.crc32(data):08X}"


def check_pe(data):
    try:
        return SUBSYSTEMS[pe_check.check(data, SUBSYSTEMS, MAX_PAYLOAD_SIZE)]
    except pe_check.PeError as error:
        raise qp.Abort(f"payload: {error}") from None


def show(image, volume, files):
    qp.log(f"logfs free: {volume.free() * volume.cluster_size} bytes")
    for name in MANAGED:
        qp.log(describe(name, volume.read(image, files[name])) if name in files else f"{name}: none")
    _, block = qp.quest_param_location(image)
    state = qp.state_name(image[block:block + qp.SIZE])
    qp.log(f"quest_param: {state or 'UNKNOWN'}; next boot: {qp.NEXT_BOOT.get(state, 'unknown')}")
    if LOG in files:
        lines = volume.read(image, files[LOG]).decode("latin-1").splitlines()
        qp.log(f"{LOG}: {files[LOG].size} bytes, last lines:")
        for line in lines[-12:]:
            qp.log(f"  {line}")
    else:
        qp.log(f"{LOG}: none")


def fsck_summary(lines, volume):
    match = re.fullmatch(r".*: (\d+) files, (\d+)/(\d+) clusters", lines[-1])
    if not match or int(match[2]) != volume.last - 1 - volume.free() or int(match[3]) != volume.last - 1:
        raise qp.Abort(f"fsck.fat summary {lines[-1]!r} does not match the FAT")
    return lines[:-1]


def write(logfs, data):
    with qp.mounted(logfs, "rw") as quest_param_path:
        root = quest_param_path.parent
        for name in MANAGED:
            if (root / name).exists():
                (root / name).unlink()
        if data is not None:
            with open(root / PAYLOAD, "xb") as file:
                file.write(data)
                file.flush()
                os.fsync(file.fileno())
        qp.fsync_dir(root)


def verify(logfs, before, notes, data):
    after = qp.pread(logfs, 0, qp.LOGFS[1])
    check_changes(before, after, data)
    if fsck_summary(qp.fsck(logfs), Volume(after)) != notes:
        raise qp.Abort("fsck.fat notes changed")
    with qp.mounted(logfs, "ro") as quest_param_path:
        root = quest_param_path.parent
        present = [name for name in MANAGED if (root / name).exists()]
        content = (root / PAYLOAD).read_bytes() if PAYLOAD in present else None
    if present != ([PAYLOAD] if data is not None else []) or content != data:
        raise qp.Abort(f"fresh read-only mount shows {present}, payload matches: {content == data}")
    return after


def load_backup(path):
    sums = dict(reversed(line.split("  ", 1)) for line in (path / "SHA256SUMS").read_text().splitlines())
    image = (path / "logfs.img").read_bytes()
    if sha256(image) != sums.get("logfs.img") or len(image) != qp.LOGFS[1]:
        raise qp.Abort(f"{path}/logfs.img does not match SHA256SUMS or is not {qp.LOGFS[1]:#x} bytes")
    _, block = qp.quest_param_location(image)
    state = qp.state_name(image[block:block + qp.SIZE])
    if state not in ("disarmed", "consumed"):
        raise qp.Abort(f"restore never arms: the backup's quest_param is {state or 'UNKNOWN'}")
    entries(image, Volume(image))
    return image


def write_raw(logfs, image):
    try:
        fd = os.open(logfs, os.O_RDWR | os.O_EXCL | os.O_CLOEXEC)
    except OSError as error:
        raise qp.Abort(f"{logfs} is in use: {error}")
    try:
        if os.pwrite(fd, image, 0) != len(image):
            raise qp.Abort("short write")
        os.fsync(fd)
        fcntl.ioctl(fd, qp.BLKFLSBUF, 0)
    finally:
        os.close(fd)
    if qp.pread(logfs, 0, len(image)) != image:
        raise qp.Abort("read-back differs from the backup")


def main():
    parser = argparse.ArgumentParser(description="Show, install or remove the launcher payload in logfs "
                                                 "(run on the headset as root)")
    parser.add_argument("action", choices=("show", "install", "remove", "restore"))
    parser.add_argument("payload", nargs="?", type=pathlib.Path, help="install: the .efi file")
    parser.add_argument("--sha256", help="install: required sha256 of the payload file")
    parser.add_argument("--from", dest="restore_from", type=pathlib.Path, help="restore: backup directory")
    parser.add_argument("--dry-run", action="store_true", help="do every check, write nothing")
    parser.add_argument("--backup-dir", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent / "payload_backups")
    parser.add_argument("--logfs-dev", help="testing: logfs block device instead of the GPT label")
    args = parser.parse_args()

    if os.geteuid() != 0:
        raise qp.Abort("run as root")
    qp.private_mount_namespace()
    if (args.action == "install") != (args.payload is not None and args.sha256 is not None):
        raise qp.Abort("install takes the payload file and --sha256, other actions take neither")
    if args.sha256 is not None and not re.fullmatch(r"[0-9a-fA-F]{64}", args.sha256):
        raise qp.Abort("--sha256 must be a full sha256")
    if (args.action == "restore") != (args.restore_from is not None):
        raise qp.Abort("--from is required for restore and only for restore")

    logfs = qp.partition(qp.LOGFS, args.logfs_dev)
    qp.log(f"logfs {logfs}")
    qp.unused_and_uncached(logfs)
    before = qp.pread(logfs, 0, qp.LOGFS[1])
    volume = Volume(before)
    files = entries(before, volume)
    notes = fsck_summary(qp.fsck(logfs), volume)
    show(before, volume, files)
    if args.action == "show":
        return

    if args.action == "restore":
        image = load_backup(args.restore_from)
        if image == before:
            qp.log("logfs already equals the backup")
            return
        if args.dry_run:
            qp.log("dry run: nothing written")
            return
        backup_path = qp.backup(args.backup_dir, "restore", {"logfs.img": before})
        try:
            write_raw(logfs, image)
            qp.fsck(logfs)
        except (qp.Abort, OSError) as error:
            raise qp.Abort(f"{error}\n!!! logfs WAS WRITTEN with {args.restore_from}/logfs.img and may be "
                           f"inconsistent. Do not reboot. Previous content: {backup_path}.") from None
        qp.log(f"logfs restored from {args.restore_from}")
        return

    data = None
    if args.action == "install":
        data = args.payload.read_bytes()
        if sha256(data) != args.sha256.lower():
            raise qp.Abort(f"{args.payload}: sha256 {sha256(data)} != expected {args.sha256}")
        qp.log(describe(f"new {PAYLOAD}", data) + f", {check_pe(data)}")
    elif not any(name in files for name in MANAGED):
        qp.log("nothing to remove")
        return

    reclaimed = sum(len(volume.chain(files[name])) for name in MANAGED if name in files)
    needed = -(-len(data) // volume.cluster_size) if data is not None else 0
    free_after = (volume.free() + reclaimed - needed) * volume.cluster_size
    if data is not None and free_after < LOG_RESERVE:
        raise qp.Abort(f"only {free_after} bytes would stay free, {LOG} needs {LOG_RESERVE}")
    qp.log(f"logfs free after: {free_after} bytes")
    if args.dry_run:
        qp.log("dry run: nothing written")
        return

    backup_path = qp.backup(args.backup_dir, args.action, {
        "logfs.img": before, **{name: volume.read(before, files[name]) for name in MANAGED if name in files}})
    try:
        write(logfs, data)
        after = verify(logfs, before, notes, data)
    except (qp.Abort, OSError) as error:
        raise qp.Abort(f"{error}\n!!! logfs WAS WRITTEN ({args.action}). Do not arm or reboot until 'show' looks "
                       f"right.\n!!! Previous content: {backup_path} ('restore --from {backup_path}').") from None
    volume = Volume(after)
    show(after, volume, entries(after, volume))


if __name__ == "__main__":
    try:
        main()
    except qp.Abort as error:
        print(f"ABORT: {error}", file=sys.stderr)
        sys.exit(1)
