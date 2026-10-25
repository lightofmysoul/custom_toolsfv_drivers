#!/usr/bin/env python3
import contextlib
import hashlib
import io
import os
import pathlib
import struct
import subprocess
import sys
import tempfile

import quest_param as qp

SCRIPT = pathlib.Path(qp.__file__).resolve()


def losetup(image):
    return subprocess.run(["losetup", "-f", "--show", image], capture_output=True, text=True,
                          check=True).stdout.strip()


def cli(devices, *args):
    result = subprocess.run([sys.executable, str(SCRIPT), *args, *devices], capture_output=True, text=True)
    return result.returncode, result.stdout + result.stderr


def quest_state(logfs):
    return qp.state_name(qp.read_logfs(logfs))


def main():
    qp.private_mount_namespace()
    work = pathlib.Path(tempfile.mkdtemp(prefix="quest_param_test.", dir=SCRIPT.parent))
    logfs_image = work / "logfs.img"
    subprocess.run(["dd", f"if={sys.argv[1] if len(sys.argv) > 1 else '/dev/disk/by-partlabel/logfs'}",
                    f"of={logfs_image}", "bs=1M", "status=none"], check=True)
    param_image = bytearray(qp.PARAM[1])
    original = bytearray(qp.pread(str(logfs_image), 0, qp.LOGFS[1]))
    root, _, _ = qp.fat_layout(original)
    entry, block = qp.quest_param_location(original)
    original[block:block + qp.SIZE] = qp.patch(original[block:block + qp.SIZE], qp.DISARMED)
    original = bytes(original)
    logfs_image.write_bytes(original)
    param_image[qp.PARAM_COPY_OFFSET:qp.PARAM_COPY_OFFSET + qp.SIZE] = original[block:block + qp.SIZE]
    (work / "param.img").write_bytes(param_image)
    toolsfv = bytes(range(256)) * (qp.TOOLSFV[1] // 256)
    (work / "toolsfv.img").write_bytes(toolsfv)
    sha = hashlib.sha256(toolsfv).hexdigest()

    loops = [losetup(work / name) for name in ("logfs.img", "param.img", "toolsfv.img")]
    logfs = loops[0]
    devices = ["--logfs-dev", loops[0], "--param-dev", loops[1], "--toolsfv-dev", loops[2],
               "--backup-dir", str(work / "backups")]
    failed = 0

    def expect(name, ok, detail=""):
        nonlocal failed
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}{': ' + detail if detail and not ok else ''}")

    try:
        with qp.mounted(logfs, "ro") as path:
            stat = os.statvfs(path.parent)
        expect("free space from the FAT matches statvfs",
               qp.free_bytes(original) == stat.f_bfree * stat.f_bsize,
               f"{qp.free_bytes(original)} != {stat.f_bfree * stat.f_bsize}")

        code, out = cli(devices, "arm", "--dry-run", "--toolsfv-sha256", sha)
        expect("dry run writes nothing", code == 0 and qp.pread(logfs, 0, qp.LOGFS[1]) == original, out)

        code, out = cli(devices, "arm", "--toolsfv-sha256", "0" * 64)
        expect("wrong toolsfv hash refused", code == 1 and "toolsfv sha256" in out, out)

        code, out = cli(devices, "arm", "--toolsfv-sha256", sha)
        expect("arm", code == 0 and quest_state(logfs) == "armed", out)
        arm_backup = sorted((work / "backups").glob("*-arm"))[-1]
        expect("backup holds the pre-arm bytes",
               (arm_backup / "quest_param.logfs").read_bytes() == original[block:block + qp.SIZE]
               and (arm_backup / "logfs.img").read_bytes() == original)

        code, out = cli(devices, "arm", "--toolsfv-sha256", sha)
        expect("second arm refused", code == 1 and "arm needs" in out, out)

        code, out = cli(devices, "restore", "--from", str(arm_backup))
        expect("restore from backup", code == 0 and quest_state(logfs) == "disarmed", out)

        cli(devices, "arm", "--toolsfv-sha256", sha)
        code, out = cli(devices, "disarm")
        expect("disarm", code == 0 and quest_state(logfs) == "disarmed", out)

        disarm_backup = sorted((work / "backups").glob("*-disarm"))[-1]
        code, out = cli(devices, "restore", "--from", str(disarm_backup))
        expect("restore of an armed backup refused",
               code == 1 and "never arms" in out and quest_state(logfs) == "disarmed", out)

        for action in (["show"], ["disarm"], ["restore", "--from", str(arm_backup)]):
            code, out = cli(devices, *action, "--toolsfv-sha256", "0" * 64)
            expect(f"wrong explicit hash refused by {action[0]}", code == 1 and "toolsfv sha256" in out, out)

        with tempfile.TemporaryDirectory() as mountpoint:
            subprocess.run(["mount", "-o", "ro", logfs, mountpoint], check=True)
            code, out = cli(devices, "arm", "--toolsfv-sha256", sha)
            subprocess.run(["umount", mountpoint], check=True)
        expect("mounted logfs refused", code == 1 and "in use" in out, out)

        before = qp.pread(logfs, 0, qp.LOGFS[1])
        old = before[block:block + qp.SIZE]
        new = qp.patch(old, qp.ARMED)
        after = bytearray(before)
        after[block:block + qp.SIZE] = new
        after[entry + 0x16] ^= 1
        qp.check_changes(before, bytes(after), old, new)
        expect("timestamp change in own entry allowed", True)
        other = next(offset for offset in range(root.start, root.stop, 32)
                     if offset != entry and before[offset] not in (0, 0xE5) and before[offset + 0x0B] == 0x20)
        after[other + 0x0B] |= 0x01
        try:
            qp.check_changes(before, bytes(after), old, new)
            expect("other entry attribute change caught", False)
        except qp.Abort:
            expect("other entry attribute change caught", True)

        calls = {"fsck": 0}
        real_fsck = qp.fsck

        def failing_fsck(device):
            calls["fsck"] += 1
            if calls["fsck"] == 2:
                raise qp.Abort("simulated failure after the write")
            return real_fsck(device)

        qp.fsck = failing_fsck
        sys.argv = ["quest_param.py", "arm", "--toolsfv-sha256", sha, *devices]
        output = io.StringIO()
        try:
            with contextlib.redirect_stdout(output):
                qp.main()
            expect("failure after write is reported", False)
        except qp.Abort as error:
            expect("failure after write is reported",
                   "WAS WRITTEN" in str(error) and "restore --from" in str(error), str(error))
        finally:
            qp.fsck = real_fsck
        expect("state after that failure is armed", quest_state(logfs) == "armed")

        same = [qp.backup(work / "same_second", "arm", {"data": bytes([index])}) for index in range(3)]
        expect("backups in the same second get their own directories",
               len(set(same)) == 3 and all((path / "data").read_bytes() == bytes([index])
                                           for index, path in enumerate(same)), str(same))

        armed = qp.read_logfs(logfs)
        consumed = qp.patch(armed, qp.CONSUMED)
        qp.write_logfs(logfs, armed, consumed)
        param_image[qp.PARAM_COPY_OFFSET:qp.PARAM_COPY_OFFSET + qp.SIZE] = consumed
        with open(loops[1], "r+b") as device:
            device.write(param_image)
            device.flush()
            os.fsync(device.fileno())
        code, out = cli(devices, "arm", "--toolsfv-sha256", sha)
        expect("arm from consumed (both copies)", code == 0 and quest_state(logfs) == "armed"
               and "bytes 0x34 change" in out, out)

        cli(devices, "disarm")
        struct.pack_into("<I", param_image, qp.PARAM_COPY_OFFSET + 0xE8, 1)
        with open(loops[1], "r+b") as device:
            device.write(param_image)
        code, out = cli(devices, "arm", "--toolsfv-sha256", sha)
        expect("param ParamImportRequest refused", code == 1 and "ParamImportRequest" in out, out)
    finally:
        subprocess.run(["losetup", "-d", *loops])
        subprocess.run(["rm", "-rf", str(work)])

    print("all passed" if not failed else f"{failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
