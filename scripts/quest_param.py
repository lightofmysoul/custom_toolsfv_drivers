#!/usr/bin/env python3
import argparse
import contextlib
import datetime
import fcntl
import hashlib
import itertools
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

SIZE = 0x1E8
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
ARMED = dict(DISARMED, CurrStep=3, QuefiRemainedCount=1)
CONSUMED = dict(DISARMED, CurrStep=3)
STATES = {"disarmed": DISARMED, "armed": ARMED, "consumed": CONSUMED}
NEXT_BOOT = {
    "disarmed": "nothing scheduled, normal boot",
    "armed": "QcomBds 'quefi will start' -> SetResetReason(0x41) -> Dispatch",
    "consumed": "step 3 with all counts 0: nothing scheduled, normal boot",
}

LOGFS = ("logfs", 64 << 20, None)
PARAM = ("param", 10 << 20, None)
TOOLSFV = ("toolsfv", 2 << 20, "97745aba-135a-44c3-9adc-05616173c24c")

FSCK_KNOWN = {
    "There is no label in boot sector, but there is volume label 'LOGFS' stored in root directory",
    "Auto-copying volume label from root directory to boot sector.",
    "Dirty bit is set. Fs was not properly unmounted and some data may be corrupt.",
    "Automatically removing dirty bit.",
    "Leaving filesystem unchanged.",
}

QUEST_LOG_SIZE = 1 << 20

ENTRY_TIMES = (*range(0x0D, 0x12), *range(0x16, 0x1A))
ATTR_ARCHIVE = 0x20

BLKFLSBUF = 0x1261


class Abort(Exception):
    pass


def log(message):
    print(message, flush=True)


def run(*args):
    return subprocess.run(args, capture_output=True, text=True)


def fields(data):
    return {name: struct.unpack_from("<I", data, offset)[0] for name, offset in FIELDS.items()}


def state_name(data):
    current = fields(data)
    return next((name for name, state in STATES.items() if state == current), None)


def describe(data):
    return ", ".join(f"{name} {value}" for name, value in fields(data).items())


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


def fsck(device):
    result = run("fsck.fat", "-n", device)
    lines = [line.strip() for line in result.stdout.splitlines()[1:] if line.strip()]
    unknown = [line for line in lines if line not in FSCK_KNOWN and not re.fullmatch(
        re.escape(device) + r": \d+ files, \d+/\d+ clusters", line)]
    if result.returncode not in (0, 1) or unknown:
        raise Abort(f"fsck.fat -n {device} ({result.returncode}):\n{result.stdout}{result.stderr}")
    log(f"fsck.fat -n: {lines[-1]}, {len(lines) - 1} known notes")
    return lines


def fat_layout(image):
    if image[0x36:0x3E] != b"FAT12   " or image[0x1FE:0x200] != b"\x55\xaa":
        raise Abort("logfs is not the expected FAT12 volume")
    sector = struct.unpack_from("<H", image, 0x0B)[0]
    reserved = struct.unpack_from("<H", image, 0x0E)[0]
    root_entries = struct.unpack_from("<H", image, 0x11)[0]
    fat_size = struct.unpack_from("<H", image, 0x16)[0]
    root = (reserved + image[0x10] * fat_size) * sector
    data = root + -(-root_entries * 32 // sector) * sector
    return range(root, root + root_entries * 32), data, image[0x0D] * sector


def free_bytes(image):
    _, data, cluster_size = fat_layout(image)
    sector = struct.unpack_from("<H", image, 0x0B)[0]
    total = struct.unpack_from("<H", image, 0x13)[0] or struct.unpack_from("<I", image, 0x20)[0]
    fat = struct.unpack_from("<H", image, 0x0E)[0] * sector
    free = 0
    for cluster in range(2, (total * sector - data) // cluster_size + 2):
        word = struct.unpack_from("<H", image, fat + cluster + cluster // 2)[0]
        free += (word >> 4 if cluster & 1 else word & 0xFFF) == 0
    return free * cluster_size


def find_entry(image, root, name):
    found = []
    parts = {}
    for offset in range(root.start, root.stop, 32):
        entry = image[offset:offset + 32]
        if entry[0] == 0x00:
            break
        if entry[0] == 0xE5:
            parts = {}
        elif entry[0x0B] == 0x0F:
            parts[entry[0] & 0x1F] = entry[1:11] + entry[14:26] + entry[28:32]
        else:
            long_name = b"".join(parts[index] for index in sorted(parts)).decode("utf-16-le", "replace")
            if long_name.split("\0")[0] == name and not entry[0x0B] & 0x18:
                found.append(offset)
            parts = {}
    if len(found) != 1:
        raise Abort(f"expected one root directory entry named {name!r}, found {len(found)}")
    return found[0]


def quest_param_location(image):
    root, data, cluster_size = fat_layout(image)
    entry = find_entry(image, root, "quest_param")
    cluster = struct.unpack_from("<H", image, entry + 0x1A)[0]
    size = struct.unpack_from("<I", image, entry + 0x1C)[0]
    if size != SIZE or cluster < 2:
        raise Abort(f"quest_param directory entry: cluster {cluster}, size {size}")
    return entry, data + (cluster - 2) * cluster_size


def check_changes(before, after, old, new):
    entry, block = quest_param_location(before)
    if quest_param_location(after) != (entry, block):
        raise Abort("quest_param directory entry or cluster moved")
    if before[block:block + SIZE] != old:
        raise Abort(f"quest_param cluster at {block:#x} did not hold the old bytes")

    expected = bytearray(before)
    expected[block:block + SIZE] = new
    for field in ENTRY_TIMES:
        expected[entry + field] = after[entry + field]
    expected[entry + 0x0B] |= after[entry + 0x0B] & ATTR_ARCHIVE
    if bytes(expected) != after:
        first = next(index for index in range(len(after)) if after[index] != expected[index])
        raise Abort(f"unexpected change at logfs offset {first:#x}")
    log(f"partition diff: only quest_param data at {block:#x} and its entry times at {entry:#x}")


@contextlib.contextmanager
def mounted(device, mode):
    unused_and_uncached(device)
    mountpoint = tempfile.mkdtemp(prefix="logfs.")
    result = run("mount", "-t", "vfat", "-o", f"{mode},noatime,nodev,nosuid,noexec", device, mountpoint)
    if result.returncode != 0:
        os.rmdir(mountpoint)
        raise Abort(f"mount -o {mode} {device} failed: {result.stderr.strip()}")
    try:
        yield pathlib.Path(mountpoint) / "quest_param"
    finally:
        result = run("umount", mountpoint)
        if result.returncode != 0:
            raise Abort(f"umount {mountpoint} failed: {result.stderr.strip()}")
        os.rmdir(mountpoint)
    unused_and_uncached(device)


def read_logfs(device):
    with mounted(device, "ro") as path:
        data = path.read_bytes()
    if len(data) != SIZE:
        raise Abort(f"logfs:\\quest_param is {len(data)} bytes, expected {SIZE}")
    return data


def write_logfs(device, old, new):
    with mounted(device, "rw") as path:
        with open(path, "r+b") as file:
            if file.read() != old:
                raise Abort("quest_param changed since it was read, nothing written")
            file.seek(0)
            file.write(new)
            file.flush()
            os.fsync(file.fileno())
        if path.stat().st_size != SIZE:
            raise Abort("quest_param size changed")


def patch(old, target):
    new = bytearray(old)
    allowed = set()
    for name, value in target.items():
        offset = FIELDS[name]
        if struct.unpack_from("<I", old, offset)[0] != value:
            struct.pack_into("<I", new, offset, value)
            allowed.update(range(offset, offset + 4))

    if not {index for index in range(SIZE) if old[index] != new[index]} <= allowed or fields(new) != target:
        raise Abort("internal error: patch touched unexpected bytes")
    return bytes(new)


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
    files = dict(files, SHA256SUMS="".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                                           for name, data in files.items()).encode())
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


def load_backup(path):
    sums = {}
    for line in (path / "SHA256SUMS").read_text().splitlines():
        digest, name = line.split("  ", 1)
        sums[name] = digest
    data = (path / "quest_param.logfs").read_bytes()
    if hashlib.sha256(data).hexdigest() != sums.get("quest_param.logfs") or len(data) != SIZE:
        raise Abort(f"{path}/quest_param.logfs does not match SHA256SUMS or is not {SIZE} bytes")
    return data


def main():
    parser = argparse.ArgumentParser(description="Show, arm, disarm or restore logfs:\\quest_param "
                                                 "(run on the headset as root)")
    parser.add_argument("action", choices=("show", "arm", "disarm", "restore"))
    parser.add_argument("--toolsfv-sha256", help="arm: required sha256 of the whole toolsfv partition")
    parser.add_argument("--from", dest="restore_from", type=pathlib.Path, help="restore: backup directory")
    parser.add_argument("--dry-run", action="store_true", help="do every check, write nothing")
    parser.add_argument("--backup-dir", type=pathlib.Path,
                        default=pathlib.Path(__file__).resolve().parent / "quest_param_backups")
    parser.add_argument("--logfs-dev", help="testing: logfs block device instead of the GPT label")
    parser.add_argument("--param-dev", help="testing: param block device instead of the GPT label")
    parser.add_argument("--toolsfv-dev", help="testing: toolsfv block device instead of the GPT label")
    args = parser.parse_args()

    if os.geteuid() != 0:
        raise Abort("run as root")
    private_mount_namespace()
    if args.action == "arm" and args.toolsfv_sha256 is None:
        raise Abort("arm needs --toolsfv-sha256 with the full sha256 of the image in toolsfv")
    if args.toolsfv_sha256 is not None and not re.fullmatch(r"[0-9a-fA-F]{64}", args.toolsfv_sha256):
        raise Abort("--toolsfv-sha256 must be a full sha256")
    if (args.action == "restore") != (args.restore_from is not None):
        raise Abort("--from is required for restore and only for restore")

    logfs = partition(LOGFS, args.logfs_dev)
    param = partition(PARAM, args.param_dev)
    toolsfv = partition(TOOLSFV, args.toolsfv_dev)
    log(f"logfs {logfs}, param {param}, toolsfv {toolsfv}")

    unused_and_uncached(logfs)
    fsck_before = fsck(logfs)
    image_before = pread(logfs, 0, LOGFS[1])
    old = read_logfs(logfs)
    block = quest_param_location(image_before)[1]
    if image_before[block:block + SIZE] != old:
        raise Abort(f"raw cluster at {block:#x} does not match quest_param read through the mount")
    param_data = pread(param, PARAM_COPY_OFFSET, SIZE)
    toolsfv_hash = hashlib.sha256(pread(toolsfv, 0, TOOLSFV[1])).hexdigest()
    state = state_name(old)

    log(f"logfs:\\quest_param: {describe(old)}")
    log(f"param copy @{PARAM_COPY_OFFSET:#x}: {describe(param_data)}")
    log(f"copies identical: {old == param_data}")
    log(f"toolsfv sha256: {toolsfv_hash}")
    free = free_bytes(image_before)
    log(f"logfs free: {free} bytes" + ("" if free >= QUEST_LOG_SIZE else
        f"; UefiLog_QUEFI.txt ({QUEST_LOG_SIZE} bytes) won't be saved, use /proc/last_kmsg"))
    log(f"state: {state or 'UNKNOWN'}; next boot: {NEXT_BOOT.get(state, 'unknown, see QuestScheduleNextTest')}")

    if args.toolsfv_sha256 is not None and toolsfv_hash != args.toolsfv_sha256.lower():
        raise Abort(f"toolsfv sha256 {toolsfv_hash} != expected {args.toolsfv_sha256}")
    if args.action == "show":
        return

    if fields(param_data)["Version"] != 1 or fields(param_data)["ParamImportRequest"] != 0:
        raise Abort("param copy must have Version 1 and ParamImportRequest 0, else it overrides logfs")

    if args.action == "arm":
        if state not in ("disarmed", "consumed"):
            raise Abort(f"arm needs the disarmed or consumed state, found {state or describe(old)}")
        if old != param_data:
            raise Abort("logfs and param copies differ; QcomBds keeps them identical, investigate first")
        new = patch(old, ARMED)
    elif args.action == "disarm":
        if state not in STATES:
            raise Abort(f"disarm only handles known states, found {describe(old)}")
        new = patch(old, DISARMED)
    else:
        new = load_backup(args.restore_from)
        if state_name(new) not in ("disarmed", "consumed"):
            raise Abort(f"restore never arms: the backup is {state_name(new) or describe(new)}, "
                        f"only disarmed or consumed can be restored; arm with 'arm'")

    if new == old:
        log("nothing to change")
        return
    target = state_name(new) or "UNKNOWN"
    log(f"{state or 'UNKNOWN'} -> {target}: bytes "
        f"{', '.join(hex(index) for index in range(SIZE) if old[index] != new[index])} change")
    log(f"new: {describe(new)}")
    if args.dry_run:
        log("dry run: nothing written")
        return

    backup_path = backup(args.backup_dir, args.action,
                         {"quest_param.logfs": old, "quest_param.param": param_data, "logfs.img": image_before})
    try:
        write_logfs(logfs, old, new)
        check_changes(image_before, pread(logfs, 0, LOGFS[1]), old, new)
        if fsck(logfs) != fsck_before:
            raise Abort("fsck.fat output changed")
        check = read_logfs(logfs)
        if check != new:
            raise Abort(f"re-read through a fresh mount does not match: {describe(check)}")
        if pread(param, PARAM_COPY_OFFSET, SIZE) != param_data:
            raise Abort("param copy changed, it must not")
    except (Abort, OSError) as error:
        raise Abort(f"{error}\n"
                    f"!!! logfs:\\quest_param WAS WRITTEN (target state: {target}) and may now be ARMED.\n"
                    f"!!! Do not reboot until 'show' reports the state you want.\n"
                    f"!!! Previous content: {backup_path} ('restore --from {backup_path}').") from None
    log(f"verified through a fresh read-only mount: {describe(check)}")
    log(f"state: {target}; next boot: {NEXT_BOOT.get(target, 'unknown, see QuestScheduleNextTest')}")


if __name__ == "__main__":
    try:
        main()
    except Abort as error:
        print(f"ABORT: {error}", file=sys.stderr)
        sys.exit(1)
