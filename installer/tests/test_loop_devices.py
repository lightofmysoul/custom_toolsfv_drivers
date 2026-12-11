#!/usr/bin/env python3
import collections
import contextlib
import fcntl
import hashlib
import os
import pathlib
import pty
import shutil
import subprocess
import sys
import tempfile
import time

STATUS_NAMES = ("firmware version", "toolsfv launcher", "XrBoot bootloader", "XRBOOT partition", "quest")
SIZES = {"logfs": 64 << 20, "param": 10 << 20, "toolsfv": 2 << 20, "uefi": 5 << 20, "pad": 32 << 20,
         "pad2": 32 << 20}
OPTIONS = {"logfs": "--logfs-dev", "param": "--param-dev", "toolsfv": "--toolsfv-dev", "uefi": "--uefi-dev",
           "pad": "--xrboot-dev"}
QUEST_SIZE = 0x1E8
PARAM_COPY = 0x800000
FIELDS = {"Version": 0x00, "CurrStep": 0x28, "Hlos": 0x30, "Quefi": 0x34, "Suefi": 0x38, "Ddrscan": 0x3C,
          "Import": 0xE8}
DISARMED = dict.fromkeys(FIELDS, 0) | {"Version": 1}
CONSUMED = DISARMED | {"CurrStep": 3}
WRITES = ("pwrite64", "fsync", "unlinkat", "mkdirat", "mount", "umount2")
CLUSTER = 4096
FIRST_BLOCK = 4096
BLKFLSBUF = 0x1261
UDEV_RULE = pathlib.Path("/run/udev/rules.d/00-xrboot-test.rules")
TESTED = "I610UEU1AYIA or I610UEU2AZCI"

failed = 0
sanitizer_reports = []


def armed(boots):
    return CONSUMED | {"Quefi": boots}


def patch(block, values):
    data = bytearray(block)
    for name, value in values.items():
        data[FIELDS[name]:FIELDS[name] + 4] = value.to_bytes(4, "little")
    return bytes(data)


def fields(block):
    return {name: int.from_bytes(block[offset:offset + 4], "little") for name, offset in FIELDS.items()}


def changes(out):
    return [line.removeprefix("change: ") for line in out.splitlines() if line.startswith("change: ")]


def status(out):
    found = {}
    for line in out.splitlines():
        name, separator, value = line.partition(":  ")
        if separator and name.rstrip() in STATUS_NAMES and name == name.rstrip().ljust(19):
            found[name.rstrip()] = value
    return found


def ok_status(xrboot, version):
    return {"firmware version": "OK", "toolsfv launcher": "OK", "XrBoot bootloader": f"OK ({version})",
            "XRBOOT partition": f"OK ({xrboot})", "quest": "OK"}


def version_offset(image):
    return int.from_bytes(image[0x3C:0x40], "little") + 68


def image_version(image):
    offset = version_offset(image)
    return ".".join(str(int.from_bytes(image[at:at + 2], "little")) for at in (offset, offset + 2))


def with_version(image, major, minor):
    offset = version_offset(image)
    return image[:offset] + major.to_bytes(2, "little") + minor.to_bytes(2, "little") + image[offset + 4:]


def bad_checksum(current, expected):
    return f"BAD CHECKSUM (current {sha256(current)[:16]}, expected {sha256(expected)[:16]})"


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_device(path, size, offset=0):
    with open(path, "rb") as file:
        if path.startswith("/dev/loop"):
            fcntl.ioctl(file.fileno(), BLKFLSBUF)
        file.seek(offset)
        return file.read(size)


def write_device(path, data, offset=0):
    with open(path, "r+b") as file:
        file.seek(offset)
        file.write(data)
        file.flush()
        os.fsync(file.fileno())


def checked(output):
    if any(marker in output for marker in ("AddressSanitizer", "LeakSanitizer", "runtime error:", "detected ***")):
        sanitizer_reports.append(output)
    return output


def expect(name, ok, detail=""):
    global failed
    failed += not ok
    print(f"{'ok  ' if ok else 'FAIL'} {name}{': ' + str(detail).strip() if detail and not ok else ''}", flush=True)


class Rig:
    def __init__(self, work, launcher, payload):
        self.work = work
        self.binary = work / "xrboot"
        self.launcher = launcher
        self.payload = payload
        self.tmpdir = work / "tmp"
        self.tmpdir.mkdir()
        self.loops = {}
        self.holders = []

    def attach(self, name, data, sector=4096, partitions=None):
        path = self.work / f"{name}.img"
        path.write_bytes(data)
        self.loops[name] = subprocess.run(["losetup", "--find", "--show", "--sector-size", str(sector),
                                           *(["--partscan"] if partitions else []), str(path)],
                                          capture_output=True, text=True, check=True).stdout.strip()
        if partitions:
            subprocess.run(["sfdisk", "--quiet", self.loops[name]], input=partitions, text=True, check=True)
        self.holders.append(os.open(self.loops[name], os.O_RDONLY))

    def detach(self):
        for holder in self.holders:
            os.close(holder)
        subprocess.run(["losetup", "-d", *self.loops.values()])

    def options(self, **devices):
        loops = self.loops | devices
        options = [argument for name, option in OPTIONS.items() if loops[name] is not None
                   for argument in (option, loops[name])]
        return options + (["--xrboot-dev", loops["pad2"]] if loops["pad"] is not None else [])

    def run(self, *args, stdin=subprocess.DEVNULL, binary=None, prefix=(), user=None, settle=True, **devices):
        result = subprocess.run([*prefix, str(binary or self.binary), *args, *self.options(**devices)], stdin=stdin,
                                capture_output=True, text=True, user=user,
                                env=os.environ | {"TMPDIR": str(self.tmpdir)})
        if settle:
            self.settle()
        return result.returncode, checked(result.stdout + result.stderr)

    def start(self, *args, **devices):
        master, slave = pty.openpty()
        process = subprocess.Popen([str(self.binary), *args, *self.options(**devices)], stdin=slave,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                                   env=os.environ | {"TMPDIR": str(self.tmpdir)})
        os.close(slave)
        output = ""
        while not output.endswith("[y/N] ") and (character := process.stdout.read(1)):
            output += character
        return process, master, output

    def finish(self, started, answer):
        process, master, output = started
        os.write(master, answer.encode())
        output += process.communicate()[0]
        os.close(master)
        self.settle()
        return process.returncode, checked(output)

    def settle(self):
        for loop in self.loops.values():
            for _ in range(200):
                try:
                    os.close(os.open(loop, os.O_RDONLY | os.O_EXCL))
                    break
                except OSError:
                    time.sleep(0.05)
            else:
                device = pathlib.Path(f"/sys/class/block/{pathlib.Path(loop).name}/dev").read_text().strip()
                host = [line for line in pathlib.Path("/proc/1/mountinfo").read_text().splitlines()
                        if line.split()[2] == device]
                raise RuntimeError(f"{loop} stays in use, mounted by init: {host}")
        for leftover in self.tmpdir.iterdir():
            leftover.rmdir() if leftover.is_dir() else leftover.unlink()

    def answer(self, text, *args):
        master, slave = pty.openpty()
        try:
            os.write(master, text.encode())
            return self.run(*args, stdin=slave)
        finally:
            os.close(master)
            os.close(slave)

    def strace(self, options, *args):
        return self.run(*args, prefix=("strace", "-qq", *options))

    def image(self, name):
        return read_device(self.loops[name], SIZES[name])

    def snapshot(self):
        return {name: self.image(name) for name in SIZES}

    def restore(self, snapshot):
        for name, data in snapshot.items():
            write_device(self.loops[name], data)

    def changed(self, snapshot):
        return [name for name, data in snapshot.items() if self.image(name) != data]

    @contextlib.contextmanager
    def mounted(self, name, writable=False):
        directory = pathlib.Path(tempfile.mkdtemp(dir=self.work))
        subprocess.run(["mount", "-t", "vfat", "-o", "rw" if writable else "ro", self.loops[name], str(directory)],
                       check=True)
        try:
            yield directory
        finally:
            subprocess.run(["umount", str(directory)], check=True)
            directory.rmdir()

    def files(self, name):
        with self.mounted(name) as root:
            return {str(path.relative_to(root)).lower(): path.read_bytes() if path.is_file() else None
                    for path in root.rglob("*")}

    def quest(self):
        with self.mounted("logfs") as root:
            return (root / "quest_param").read_bytes()

    def set_quest(self, values):
        with self.mounted("logfs", writable=True) as root, open(root / "quest_param", "r+b") as file:
            data = file.read()
            file.seek(0)
            file.write(patch(data, values))

    def param(self):
        return read_device(self.loops["param"], QUEST_SIZE, PARAM_COPY)

    def set_param(self, values):
        write_device(self.loops["param"], patch(self.param(), values), PARAM_COPY)

    def mkfs(self, *options, name="pad"):
        subprocess.run(["mkfs.fat", *options, self.loops[name]], capture_output=True, check=True)

    def fsck(self, name):
        return subprocess.run(["fsck.fat", "-n", self.loops[name]], capture_output=True, text=True)


def main():
    if len(sys.argv) != 7:
        raise SystemExit("usage: test_loop_devices.py xrboot toolsfv_launcher.img XrBootPayload.efi original_toolsfv.img "
                         "original_logfs.img other_uefi.elf")
    binary, launcher, payload, stock_toolsfv, stock_logfs, other_uefi = (pathlib.Path(arg).read_bytes()
                                                                          for arg in sys.argv[1:])
    version = image_version(payload)
    if version == "0.0":
        raise SystemExit(f"{sys.argv[3]} has no version")
    os.unshare(os.CLONE_NEWNS)
    subprocess.run(["mount", "--make-rprivate", "/"], check=True)
    for line in reversed(pathlib.Path("/proc/self/mountinfo").read_text().splitlines()):
        if line.split(" - ")[1].startswith("vfat "):
            subprocess.run(["umount", line.split()[4]], check=True)
    work = pathlib.Path(tempfile.mkdtemp(prefix="xrboot_test.", dir="/tmp"))
    work.chmod(0o755)
    UDEV_RULE.parent.mkdir(parents=True, exist_ok=True)
    UDEV_RULE.write_text(f'SUBSYSTEM=="block", KERNEL=="loop*", ATTRS{{loop/backing_file}}=="{work}/*", '
                         'ENV{UDEV_DISABLE_PERSISTENT_STORAGE_RULES_FLAG}="1"\n')
    subprocess.run(["udevadm", "control", "--reload"], check=True)
    rig = Rig(work, launcher, payload)
    rig.binary.write_bytes(binary)
    rig.binary.chmod(0o755)
    param = bytearray(read_device("/dev/disk/by-partlabel/param", SIZES["param"]))
    param[PARAM_COPY:PARAM_COPY + QUEST_SIZE] = patch(param[PARAM_COPY:PARAM_COPY + QUEST_SIZE], DISARMED)
    zeros = bytes(SIZES["toolsfv"])

    try:
        rig.attach("logfs", stock_logfs)
        rig.attach("param", bytes(param))
        rig.attach("toolsfv", stock_toolsfv)
        rig.attach("uefi", read_device("/dev/disk/by-partlabel/uefi", SIZES["uefi"]))
        rig.attach("pad", bytes(SIZES["pad"]))
        rig.attach("pad2", bytes(SIZES["pad2"]))
        rig.attach("azj2", other_uefi + bytes(SIZES["uefi"] - len(other_uefi)))
        rig.attach("pad512", bytes(40 << 20), sector=512)
        factory = rig.snapshot()
        factory_files = rig.files("logfs")
        stock_quest = rig.quest()
        expect("stock logfs is disarmed", fields(stock_quest) == DISARMED, fields(stock_quest))

        def check_installed(name, quest=None):
            files = rig.files("logfs")
            others = {path: data for path, data in files.items() if path not in ("payload.efi", "quest_param")}
            expect(f"{name}: toolsfv holds the launcher", rig.image("toolsfv") == launcher)
            expect(f"{name}: payload.efi is XrBoot", files.get("payload.efi") == payload)
            expect(f"{name}: quest_param armed for 1 quest boot",
                   files.get("quest_param") == (quest or patch(stock_quest, armed(1))), fields(files["quest_param"]))
            expect(f"{name}: other logfs files untouched",
                   others == {path: data for path, data in factory_files.items() if path != "quest_param"})
            check_xrboot(name)

        def check_xrboot(name, files=None):
            boot = read_device(rig.loops["pad"], 512)
            fsck = rig.fsck("pad")
            expect(f"{name}: XRBOOT is FAT16 with 4 KiB sectors and clusters, labelled XRBOOT",
                   boot[0x36:0x3E] == b"FAT16   " and boot[0x0B:0x0D] == b"\x00\x10" and boot[0x0D] == 1
                   and boot[0x2B:0x36] == b"XRBOOT     ")
            expect(f"{name}: XRBOOT holds only loader/loader.conf",
                   rig.files("pad") == (files or {"loader": None, "loader/loader.conf": b""}))
            expect(f"{name}: XRBOOT is clean", fsck.returncode == 0, fsck.stdout)

        def check_uninstalled(name, quest, toolsfv=zeros):
            files = rig.files("logfs")
            expect(f"{name}: toolsfv", rig.image("toolsfv") == toolsfv)
            expect(f"{name}: payload.efi removed", "payload.efi" not in files)
            expect(f"{name}: quest_param disarmed", files["quest_param"] == patch(quest, DISARMED))

        code, out = rig.run()
        expect("no action: usage", code == 2 and "usage: xrboot" in out, out)
        code, out = rig.run("--install", "--arm")
        expect("two actions refused", code == 2 and "one action at a time" in out, out)
        code, out = rig.run("--status", "extra")
        expect("extra argument refused", code == 2 and "usage: xrboot" in out, out)
        code, out = rig.run("--bogus")
        expect("unknown option refused", code == 2 and "usage: xrboot" in out, out)
        code, out = rig.run("--version")
        release = out.removeprefix("xrboot ").rstrip("\n")
        expect("version on one line", code == 0 and out == f"xrboot {release}\n" and release and " " not in release, out)
        code, out = rig.run("--help")
        expect("help shows the versions and the embedded checksums", code == 0 and f"xrboot             {release}" in out
               and f"tested firmware    {TESTED}" in out and f"toolsfv launcher   sha256 {sha256(launcher)}" in out
               and f"XrBoot bootloader  {version}, sha256 {sha256(payload)}" in out, out)
        damaged = bytearray(binary)
        damaged[len(damaged) // 2] ^= 1
        for name, data, message in (("damaged", bytes(damaged), "xrboot is damaged"),
                                    ("without its checksum", binary[:-72], "no checksum")):
            path = work / name.replace(" ", "_")
            path.write_bytes(data)
            path.chmod(0o755)
            code, out = rig.run("--status", binary=path)
            expect(f"xrboot {name} refused", code == 1 and message in out, out)
        code, out = rig.run("--status", user=65534)
        expect("non-root refused", code == 1 and "run as root" in out, out)
        for name, device in (("logfs", "/dev/null"), ("toolsfv", "/dev/disk/by-partlabel/toolsfv"),
                             ("pad", str(work / "pad.img"))):
            code, out = rig.run("--status", **{name: device})
            expect(f"{device} as a test device refused", code == 1 and "not a loop device" in out, out)

        code, out = rig.run("--status")
        expect("factory status", code == 0 and out.splitlines() == [
            "firmware version   :  OK", "toolsfv launcher   :  NOT INSTALLED", "XrBoot bootloader  :  NOT INSTALLED",
            f"XRBOOT partition   :  NOT FORMATTED ({rig.loops['pad']} is blank)", "quest              :  NOT ARMED"]
               and not rig.changed(factory), out)
        code, out = rig.run("--check")
        expect("check lists the install", code == 0 and all(line in out for line in (
            "blank -> FAT16 labelled XRBOOT", f"XRBOOT {rig.loops['pad']}: loader/loader.conf created",
            "toolsfv: no firmware volume, QcomBds mounts nothing -> the launcher of this xrboot",
            f"payload.efi: none -> XrBoot {version} of this xrboot", "quest_param: disarmed -> armed, 1 quest boot",
            "check passed")) and not rig.changed(factory), out)
        code, out = rig.run("--install")
        expect("install without a terminal writes nothing",
               code == 1 and "no terminal" in out and not rig.changed(factory), out)
        for answer in ("n\n", "\n", "yes please\n", "\x04"):
            code, out = rig.answer(answer, "--install")
            expect(f"install answered {answer!r} writes nothing",
                   code == 1 and "nothing written" in out and not rig.changed(factory), out)
        for action in ("--install", "--make-xrboot", "--toolsfv", "--payload"):
            code, out = rig.run(action, "--dry-run")
            expect(f"{action} --dry-run writes nothing",
                   code == 0 and "dry run: nothing written" in out and not rig.changed(factory), out)
        code, out = rig.run("--arm", "-y")
        expect("arm without the launcher refused",
               code == 1 and "toolsfv is not the launcher" in out and not rig.changed(factory), out)
        code, out = rig.run("--disarm", "-y")
        expect("--disarm on the factory state: nothing to do",
               code == 0 and "nothing to do" in out and not rig.changed(factory), out)
        code, out = rig.run("--uninstall", "--dry-run")
        expect("--uninstall on the factory state only zeroes toolsfv", code == 0 and changes(out) == [
            "toolsfv: no firmware volume, QcomBds mounts nothing -> zeros"] and not rig.changed(factory), out)

        code, out = rig.answer("y\n", "--install")
        expect("install answered y",
               code == 0 and status(out.split("now:")[-1]) == ok_status(rig.loops["pad"], version), out)
        check_installed("install from the factory state")
        expect("install leaves param and uefi alone", not {"param", "uefi"} & set(rig.changed(factory)))
        installed = rig.snapshot()
        for action in ("--install", "--check", "--make-xrboot", "--toolsfv", "--payload", "--arm"):
            code, out = rig.run(action, "-y")
            expect(f"{action} after install: nothing to do",
                   code == 0 and "nothing to do" in out and not rig.changed(installed), out)
        code, out = rig.run("--status")
        expect("status after install", code == 0 and status(out) == ok_status(rig.loops["pad"], version), out)

        for quest, copy in ((armed(3), armed(3)), (armed(2), armed(3)), (armed(1), DISARMED), (armed(3), CONSUMED)):
            rig.set_quest(quest)
            rig.set_param(copy)
            before = rig.snapshot()
            code, out = rig.run("--install", "-y")
            expect(f"install with Quefi {quest['Quefi']}, param copy {copy}: nothing to do",
                   code == 0 and "nothing to do" in out and not rig.changed(before), out)
        rig.set_quest(CONSUMED)
        code, out = rig.run("--install", "-y")
        expect("install after the quest boots ran out: only arms",
               code == 0 and changes(out) == ["logfs:\\quest_param: consumed -> armed, 1 quest boot"], out)
        check_installed("re-armed")

        for name, quest, copy, message in (
                ("more quest boots than the launcher arms", armed(4), DISARMED, "is not a known quest state"),
                ("an HLOS quest", DISARMED | {"Hlos": 1}, DISARMED, "is not a known quest state"),
                ("an SUEFI quest", CONSUMED | {"Suefi": 1}, DISARMED, "is not a known quest state"),
                ("a DDR scan", CONSUMED | {"Ddrscan": 1}, DISARMED, "is not a known quest state"),
                ("another step", DISARMED | {"CurrStep": 1}, DISARMED, "is not a known quest state"),
                ("version 2", DISARMED | {"Version": 2}, DISARMED, "is not a known quest state"),
                ("ParamImportRequest", DISARMED | {"Import": 1}, DISARMED, "is not a known quest state"),
                ("ParamImportRequest in the param copy", DISARMED, DISARMED | {"Import": 1}, "param copy"),
                ("an unknown param copy", DISARMED, armed(4), "param copy")):
            rig.set_quest(quest)
            rig.set_param(copy)
            before = rig.snapshot()
            code, out = rig.run("--status")
            shown = "UNKNOWN (param copy: " if message == "param copy" else "UNKNOWN (Version "
            expect(f"status shows {name}",
                   code == 0 and status(out)["quest"].startswith(shown) and not rig.changed(before), out)
            for action in ("--install", "--payload", "--arm", "--disarm", "--uninstall"):
                code, out = rig.run(action, "-y")
                expect(f"{name}: {action} refused", code == 1 and message in out and not rig.changed(before), out)
        rig.set_quest(armed(3))
        rig.set_param(armed(3))
        for name, size in (("short", QUEST_SIZE - 1), ("long", QUEST_SIZE + 1)):
            with rig.mounted("logfs", writable=True) as root:
                quest = (root / "quest_param").read_bytes()
                (root / "quest_param").write_bytes((quest + bytes(1))[:size])
            code, out = rig.run("--install", "-y")
            expect(f"{name} quest_param refused", code == 1 and "is missing or not 0x1e8 bytes" in out, out)
            with rig.mounted("logfs", writable=True) as root:
                (root / "quest_param").write_bytes(quest)

        code, out = rig.answer("yes\n", "--disarm")
        expect("disarm answered yes", code == 0
               and changes(out) == ["logfs:\\quest_param: armed, 3 quest boots -> disarmed"]
               and rig.quest() == patch(stock_quest, DISARMED) and rig.files("logfs").get("payload.efi") == payload,
               out)
        code, out = rig.run("--disarm", "-y")
        expect("disarm again: nothing to do", code == 0 and "nothing to do" in out, out)
        code, out = rig.answer("Y\n", "--arm")
        expect("arm answered Y", code == 0 and changes(out) == ["logfs:\\quest_param: disarmed -> armed, 1 quest boot"],
               out)
        check_installed("armed again")

        other_fv = launcher[:-1] + bytes([launcher[-1] ^ 0xFF])
        write_device(rig.loops["toolsfv"], other_fv)
        code, out = rig.run("--status")
        expect("status of another firmware volume",
               code == 0 and status(out)["toolsfv launcher"] == bad_checksum(other_fv, launcher), out)
        for action in ("--arm", "--install"):
            rig.set_quest(DISARMED)
            before = rig.snapshot()
            code, out = rig.run(action, "-y")
            expect(f"{action} over another firmware volume",
                   (code == 1 and "toolsfv is not the launcher" in out and not rig.changed(before))
                   if action == "--arm" else (code == 0 and rig.image("toolsfv") == launcher), out)
            write_device(rig.loops["toolsfv"], other_fv)
        for start, name in ((other_fv, "another firmware volume"), (stock_toolsfv, "the stock toolsfv"),
                            (zeros, "zeros")):
            write_device(rig.loops["toolsfv"], start)
            code, out = rig.run("--toolsfv", "-y")
            expect(f"--toolsfv over {name}", code == 0 and rig.image("toolsfv") == launcher, out)
        code, out = rig.run("--toolsfv", "-y")
        expect("--toolsfv again: nothing to do", code == 0 and "nothing to do" in out, out)

        old = os.urandom(150000)
        other_version = f"OTHER VERSION (current 0.9, expected {version})"
        other_bytes = payload[:-1] + bytes([payload[-1] ^ 0xFF])
        rig.set_quest(armed(3))
        for name, data, shown, text in (
                ("XrBoot of another version", with_version(payload, 0, 9), other_version, "version 0.9, "),
                ("XrBoot with other bytes", other_bytes, bad_checksum(other_bytes, payload), f"version {version}, "),
                ("another payload", old, bad_checksum(old, payload), "")):
            with rig.mounted("logfs", writable=True) as root:
                (root / "payload.efi").write_bytes(data)
            code, out = rig.run("--status")
            expect(f"status of {name}", code == 0 and status(out)["XrBoot bootloader"] == shown, out)
            code, out = rig.run("--check")
            expect(f"check over {name}", code == 0
                   and f"payload.efi: {text}{len(data)} bytes, sha256 {sha256(data)}" in out
                   and f"-> XrBoot {version} of this xrboot, {len(payload)} bytes, sha256 {sha256(payload)}" in out,
                   out)
        code, out = rig.run("--install", "-y")
        expect("install over another armed payload replaces it", code == 0
               and f"-> XrBoot {version} of this xrboot" in out
               and "armed, 3 quest boots -> armed, 1 quest boot" in out, out)
        check_installed("payload replaced")

        rig.set_quest(DISARMED)
        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").unlink()
        before = rig.snapshot()
        code, out = rig.run("--arm", "-y")
        expect("arm without payload.efi refused", code == 1 and
               "payload.efi is missing: run --payload or --install first" in out and not rig.changed(before), out)
        code, out = rig.run("--payload", "-y")
        expect("--payload writes only payload.efi", code == 0 and [line.split(",")[0] for line in changes(out)] ==
               [f"logfs:\\payload.efi: none -> XrBoot {version} of this xrboot"]
               and rig.changed(before) == ["logfs"] and rig.files("logfs").get("payload.efi") == payload
               and fields(rig.quest()) == DISARMED and status(out)["XrBoot bootloader"] == f"OK ({version})"
               and status(out)["quest"] == "NOT ARMED", out)
        code, out = rig.run("--payload", "-y")
        expect("--payload again: nothing to do", code == 0 and "nothing to do" in out, out)
        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").write_bytes(old)
        code, out = rig.run("--arm", "-y")
        expect("--arm arms another payload.efi and leaves it as it is",
               code == 0 and changes(out) == ["logfs:\\quest_param: disarmed -> armed, 1 quest boot"]
               and rig.files("logfs").get("payload.efi") == old, out)
        before = rig.snapshot()
        code, out = rig.run("--payload", "-y")
        expect("--payload while armed refused", code == 1 and "logfs:\\quest_param is armed, payload.efi can't change "
               "under it: run --disarm first" in out and not rig.changed(before), out)
        outs = [rig.run(action, "-y") for action in ("--disarm", "--payload", "--arm")]
        expect("--disarm, --payload and --arm replace another payload one step at a time",
               [code for code, _ in outs] == [0, 0, 0] and [len(changes(out)) for _, out in outs] == [1, 1, 1],
               "".join(out for _, out in outs))
        check_installed("payload replaced one step at a time")

        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").unlink()
            info = os.statvfs(root)
            room = info.f_bavail * info.f_frsize - -(-len(payload) // CLUSTER) * CLUSTER
            (root / "filler.bin").write_bytes(bytes(room - 65536 + CLUSTER))
        before = rig.snapshot()
        code, out = rig.run("--install", "-y")
        expect("payload leaving under 64 KiB free refused",
               code == 1 and "would stay free" in out and not rig.changed(before), out)
        code, out = rig.run("--payload", "-y")
        expect("--payload leaving under 64 KiB free refused",
               code == 1 and "would stay free" in out and not rig.changed(before), out)
        with rig.mounted("logfs", writable=True) as root:
            (root / "filler.bin").write_bytes(bytes(room - 65536))
        code, out = rig.run("--install", "-y")
        expect("payload leaving exactly 64 KiB free accepted", code == 0, out)
        with rig.mounted("logfs", writable=True) as root:
            (root / "filler.bin").unlink()
        check_installed("after the free space checks")

        with rig.mounted("logfs"):
            code, out = rig.run("--status", settle=False)
        expect("mounted logfs refused", code == 1 and "in use" in out, out)
        write_device(rig.loops["toolsfv"], stock_toolsfv)
        before = rig.snapshot()
        holder = os.open(rig.loops["toolsfv"], os.O_RDONLY | os.O_EXCL)
        try:
            code, out = rig.run("--toolsfv", "-y", settle=False)
        finally:
            os.close(holder)
        expect("toolsfv in use refused", code == 1 and "can't be opened for writing, nothing written" in out
               and "WAS WRITTEN" not in out and not rig.changed(before), out)
        write_device(rig.loops["toolsfv"], launcher)
        installed = rig.snapshot()

        rig.restore(factory)
        holder = os.open(rig.loops["toolsfv"], os.O_RDONLY | os.O_EXCL)
        try:
            checked, check_out = rig.run("--check", settle=False)
            code, out = rig.run("--install", "-y", settle=False)
        finally:
            os.close(holder)
        expect("check finds toolsfv in use", checked == 1 and "can't be opened for writing, nothing written" in check_out,
               check_out)
        expect("install with toolsfv in use stops before formatting XRBOOT",
               code == 1 and "can't be opened for writing, nothing written" in out and not rig.changed(factory), out)
        opens = work / "opens"
        rig.strace(("-o", str(opens), "-P", rig.loops["toolsfv"], "-e", "trace=openat"), "--install", "--dry-run")
        calls = [line for line in opens.read_text().splitlines() if line.startswith("openat(")]
        writable = next(number for number, line in enumerate(calls, 1) if "O_RDWR" in line)
        code, out = rig.strace(("-o", "/dev/null", "-P", rig.loops["toolsfv"], "-e", "trace=openat", "-e",
                                f"inject=openat:error=EACCES:when={writable}"), "--install", "-y")
        expect("install with toolsfv not writable by policy stops before formatting XRBOOT",
               code == 1 and f"{rig.loops['toolsfv']} can't be opened for writing, nothing written: Permission denied"
               in out and not rig.changed(factory), out)
        rig.restore(installed)
        subprocess.run(["blockdev", "--setro", rig.loops["logfs"]], check=True)
        try:
            code, out = rig.run("--disarm", "-y")
        finally:
            subprocess.run(["blockdev", "--setrw", rig.loops["logfs"]], check=True)
        expect("read-only logfs refused", code == 1 and "read-only, nothing written" in out
               and not rig.changed(installed), out)

        rig.restore(factory)
        started = rig.start("--install")
        code, out = rig.run("--status", settle=False)
        expect("a second xrboot is refused while one runs", code == 1 and "another xrboot is running" in out, out)
        code, out = rig.finish(started, "n\n")
        expect("the first one goes on", code == 1 and "nothing written" in out and not rig.changed(factory), out)
        started = rig.start("--install")
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT")
        with rig.mounted("pad", writable=True) as root:
            (root / "kernel").write_text("kernel")
        populated = rig.image("pad")
        code, out = rig.finish(started, "y\n")
        expect("an XRBOOT made while xrboot waited for its answer is not formatted",
               code == 1 and f"{rig.loops['pad']} changed since it was read, nothing written" in out
               and rig.image("pad") == populated and not {"logfs", "toolsfv"} & set(rig.changed(factory)), out)

        gpt = "label: gpt\nsize=2MiB, name=toolsfv\nsize=32MiB, name=data\nsize=32MiB, name={}\n"
        rig.attach("gpt", bytes(72 << 20), partitions=gpt.format("pad"))
        rig.attach("renamed", bytes(72 << 20), partitions=gpt.format("XRBOOT"))
        rig.restore(installed)
        for disk in ("gpt", "renamed"):
            write_device(f"{rig.loops[disk]}p1", launcher)
        discovered = {"pad": None, "toolsfv": f"{rig.loops['gpt']}p1"}
        code, out = rig.run("--status", **discovered)
        expect("discovery takes the last GPT partition named pad",
               code == 0 and status(out)["XRBOOT partition"] == f"NOT FORMATTED ({rig.loops['gpt']}p3 is blank)", out)
        code, out = rig.run("--make-xrboot", "-y", **discovered)
        expect("discovery formats it", code == 0 and f"XRBOOT {rig.loops['gpt']}p3: formatted" in out
               and status(out)["XRBOOT partition"] == f"OK ({rig.loops['gpt']}p3)", out)
        renamed = {"pad": None, "toolsfv": f"{rig.loops['renamed']}p1"}
        name = pathlib.Path(rig.loops["renamed"]).name
        code, out = rig.run("--status", **renamed)
        expect("status without a pad partition", code == 0 and status(out)["XRBOOT partition"] ==
               f'NOT FOUND (no partition is labelled XRBOOT, and the last partition of {name} is named "XRBOOT", '
               'not pad)', out)
        outs = [rig.run(action, "-y", **renamed) for action in ("--disarm", "--arm", "--install")]
        expect("disarm and arm without a pad partition", outs[0][0] == 0 and outs[1][0] == 0, outs[0][1] + outs[1][1])
        expect("install without a pad partition refused",
               outs[2][0] == 1 and "ABORT: XRBOOT partition: NOT FOUND (" in outs[2][1], outs[2][1])
        subprocess.run(["mkfs.fat", "-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT", f"{rig.loops['renamed']}p3"],
                       capture_output=True, check=True)
        code, out = rig.run("--make-xrboot", "-y", **renamed)
        expect("an XRBOOT on a renamed last partition is found by its label",
               code == 0 and f"XRBOOT {rig.loops['renamed']}p3: loader/loader.conf created" in out, out)
        expect("the test's XRBOOT volumes stay out of /dev/disk/by-label",
               not os.path.realpath("/dev/disk/by-label/XRBOOT").startswith("/dev/loop"))

        rig.restore(installed)
        holder = os.open(rig.loops["pad"], os.O_RDONLY | os.O_EXCL)
        try:
            outs = [rig.run(action, "-y", settle=False) for action in ("--status", "--disarm", "--arm", "--install")]
        finally:
            os.close(holder)
        expect("status with XRBOOT busy", outs[0][0] == 0 and status(outs[0][1])["XRBOOT partition"].startswith(
            f"UNREADABLE ({rig.loops['pad']} can't be checked: {rig.loops['pad']} is in use"), outs[0][1])
        expect("disarm and arm with XRBOOT busy", outs[1][0] == 0 and outs[2][0] == 0 and
               fields(rig.quest()) == armed(1), outs[1][1] + outs[2][1])
        expect("install with XRBOOT busy refused",
               outs[3][0] == 1 and "ABORT: XRBOOT partition: UNREADABLE (" in outs[3][1], outs[3][1])
        write_device(rig.loops["pad"], (513).to_bytes(2, "little"), 0x11)
        code, out = rig.run("--status")
        expect("status with an XRBOOT Linux can't mount", code == 0 and status(out)["XRBOOT partition"].startswith(
            f"UNREADABLE ({rig.loops['pad']} can't be checked: mount -o ro"), out)
        code, out = rig.run("--uninstall", "-y")
        expect("uninstall with an XRBOOT Linux can't mount", code == 0, out)
        check_uninstalled("uninstall with an XRBOOT Linux can't mount", patch(stock_quest, armed(1)))
        rig.restore(installed)

        code, out = rig.run("--status", uefi=rig.loops["azj2"])
        expect("status on other firmware", code == 0 and
               status(out)["firmware version"] == f"UNTESTED (expected {TESTED}, current I610UES3AZJ2)", out)
        changed_uefi = bytearray(factory["uefi"])
        changed_uefi[0x1000] ^= 0xFF
        write_device(rig.loops["azj2"], bytes(changed_uefi))
        code, out = rig.run("--status", uefi=rig.loops["azj2"])
        expect("status of an I610UEU2AZCI uefi with other bytes", code == 0 and status(out)["firmware version"] ==
               bad_checksum(bytes(changed_uefi[:2933048]), factory["uefi"][:2933048]), out)
        write_device(rig.loops["azj2"], bytes(SIZES["uefi"]))
        code, out = rig.run("--status", uefi=rig.loops["azj2"])
        expect("status of a uefi without a version", code == 0 and status(out)["firmware version"] ==
               f"UNTESTED (expected {TESTED}, current unknown)", out)
        write_device(rig.loops["azj2"], other_uefi + bytes(SIZES["uefi"] - len(other_uefi)))
        warning = f"WARNING: firmware version: UNTESTED (expected {TESTED}, current I610UES3AZJ2)"
        rig.set_quest(DISARMED)
        write_device(rig.loops["toolsfv"], stock_toolsfv)
        rig.restore({"pad": factory["pad"]})
        before = rig.snapshot()
        code, out = rig.run("--check", uefi=rig.loops["azj2"])
        expect("--check on other firmware warns and passes",
               code == 0 and warning in out and "check passed" in out and not rig.changed(before), out)
        code, out = rig.run("--make-xrboot", "-y", uefi=rig.loops["azj2"])
        expect("--make-xrboot on other firmware", code == 0 and warning not in out, out)
        check_xrboot("--make-xrboot")
        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").unlink()
        code, out = rig.run("--payload", "-y", uefi=rig.loops["azj2"])
        expect("--payload on other firmware",
               code == 0 and warning not in out and rig.files("logfs").get("payload.efi") == payload, out)
        for action in ("--toolsfv", "--arm"):
            code, out = rig.run(action, "-y", uefi=rig.loops["azj2"])
            expect(f"{action} on other firmware warns and writes", code == 0 and warning in out, out)
        check_installed("installed step by step on other firmware")
        code, out = rig.run("--install", "-y", uefi=rig.loops["azj2"])
        expect("--install on other firmware warns", code == 0 and warning in out and "nothing to do" in out, out)
        rig.restore(installed)
        for action in ("--disarm", "--uninstall"):
            code, out = rig.run(action, "-y", uefi=rig.loops["azj2"])
            expect(f"{action} on other firmware", code == 0 and warning not in out, out)
        check_uninstalled("uninstall on other firmware", patch(stock_quest, armed(1)))

        rig.restore(installed)
        rig.set_quest(armed(3))
        rig.set_param(armed(3))
        before = rig.snapshot()
        code, out = rig.run("--uninstall", "-y")
        expect("uninstall", code == 0 and all(line in out for line in (
            f"payload.efi: XrBoot {version} of this xrboot", "-> removed", "armed, 3 quest boots -> disarmed",
            "toolsfv: the launcher of this xrboot -> zeros")) and status(out.split("now:")[-1]) == {
            "firmware version": "OK", "toolsfv launcher": "NOT INSTALLED", "XrBoot bootloader": "NOT INSTALLED",
            "XRBOOT partition": f"OK ({rig.loops['pad']})", "quest": "NOT ARMED"}, out)
        check_uninstalled("uninstall", patch(stock_quest, armed(3)))
        expect("uninstall leaves XRBOOT, param and uefi alone",
               not {"pad", "param", "uefi"} & set(rig.changed(before)), rig.changed(before))
        code, out = rig.run("--uninstall", "-y")
        expect("uninstall again: nothing to do", code == 0 and "nothing to do" in out, out)
        rig.restore(installed)
        write_device(rig.loops["toolsfv"], stock_toolsfv)
        code, out = rig.run("--uninstall", "-y")
        expect("uninstall zeroes a stock toolsfv", code == 0 and "no firmware volume, QcomBds mounts nothing -> zeros"
               in out, out)
        check_uninstalled("uninstall over the stock toolsfv", patch(stock_quest, armed(1)))

        rig.restore(factory)
        write_device(rig.loops["pad"], b"\x01", 20 << 20)
        not_empty = f"NOT EMPTY ({rig.loops['pad']} holds data: no FAT the firmware can mount)"
        erased = [f"{rig.loops['pad']}: not empty, its data is erased -> FAT16 labelled XRBOOT",
                  f"XRBOOT {rig.loops['pad']}: loader/loader.conf created"]
        code, out = rig.run("--status")
        expect("status of a pad holding something", code == 0 and status(out)["XRBOOT partition"] == not_empty, out)
        before = rig.snapshot()
        for action in ("--install", "--check"):
            code, out = rig.run(action, "-y")
            expect(f"{action} over a pad holding something refused, --make-xrboot named",
                   code == 1 and f"ABORT: XRBOOT partition: {not_empty}: run --make-xrboot first" in out
                   and not rig.changed(before), out)
        code, out = rig.run("--make-xrboot", "--dry-run")
        expect("make-xrboot --dry-run over a pad holding something writes nothing",
               code == 0 and changes(out) == erased and not rig.changed(before), out)
        code, out = rig.run("--make-xrboot")
        expect("make-xrboot over a pad holding something without a terminal writes nothing",
               code == 1 and "no terminal" in out and not rig.changed(before), out)
        code, out = rig.answer("n\n", "--make-xrboot")
        expect("make-xrboot over a pad holding something answered n writes nothing",
               code == 1 and "nothing written" in out and not rig.changed(before), out)
        started = rig.start("--make-xrboot")
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT")
        with rig.mounted("pad", writable=True) as root:
            (root / "kernel").write_text("kernel")
        populated = rig.image("pad")
        code, out = rig.finish(started, "y\n")
        expect("an XRBOOT made while xrboot waited to erase the pad is kept",
               code == 1 and f"{rig.loops['pad']} changed since it was read, nothing written" in out
               and rig.image("pad") == populated, out)
        rig.restore(before)
        code, out = rig.answer("y\n", "--make-xrboot")
        expect("make-xrboot answered y erases and formats a pad holding something",
               code == 0 and changes(out) == erased and "formatted" in out
               and status(out.split("now:")[-1])["XRBOOT partition"] == f"OK ({rig.loops['pad']})"
               and rig.changed(before) == ["pad"] and not any(rig.image("pad")[1 << 20:]), out)
        check_xrboot("make-xrboot over a pad holding something")
        for name, options, reason, formats in (
                ("FAT16 labelled OTHER", ("-F", "16", "-s", "1", "-n", "OTHER"), "holds data: a FAT labelled OTHER",
                 True),
                ("FAT16 without a label", ("-F", "16", "-s", "1"), "holds data: a FAT without a volume label", True),
                ("FAT32 the firmware can't mount", ("-F", "32", "-n", "XRBOOT"), "the firmware needs at least 65525",
                 False)):
            rig.mkfs(*options)
            with rig.mounted("pad", writable=True) as root:
                (root / "data.bin").write_bytes(b"\xff" * (2 << 20))
            before = rig.snapshot()
            code, out = rig.run("--install", "-y")
            expect(f"install over {name} refused",
                   code == 1 and reason in out and "ABORT: XRBOOT partition: " in out and not rig.changed(before), out)
            code, out = rig.run("--make-xrboot", "-y")
            if formats:
                expect(f"make-xrboot erases and formats {name}", code == 0 and reason in out and "formatted" in out
                       and rig.changed(before) == ["pad"] and not any(rig.image("pad")[1 << 20:]), out)
                check_xrboot(f"make-xrboot over {name}")
            else:
                expect(f"make-xrboot over {name} refused", code == 1 and reason in out
                       and "ABORT: XRBOOT partition: FAT ERROR (" in out and not rig.changed(before), out)
        rig.restore({"pad": factory["pad"]})
        code, out = rig.run("--make-xrboot", "-y")
        expect("make-xrboot on a blank pad", code == 0 and "formatted" in out and changes(out) == [
            f"{rig.loops['pad']}: blank -> FAT16 labelled XRBOOT",
            f"XRBOOT {rig.loops['pad']}: loader/loader.conf created"], out)
        check_xrboot("make-xrboot")
        formatted = rig.image("pad")
        write_device(rig.loops["pad"], bytes(FIRST_BLOCK))
        before = rig.snapshot()
        code, out = rig.run("--install", "-y")
        expect("install leaves data past a blank first block without the marker alone",
               code == 1 and "ABORT: XRBOOT partition: NOT EMPTY (" in out and not rig.changed(before), out)
        rig.restore({"pad": factory["pad"]})
        rig.strace(("-o", "/dev/null", "-e", "trace=pwrite64", "-e", "inject=pwrite64:signal=KILL:when=3"),
                   "--make-xrboot", "-y")
        code, out = rig.run("--status")
        expect("a format killed before its boot sector is unfinished", code == 0 and status(out)["XRBOOT partition"] ==
               f"NOT FORMATTED ({rig.loops['pad']} holds an unfinished format)", out)
        code, out = rig.run("--make-xrboot", "-y")
        expect("make-xrboot finishes an unfinished format",
               code == 0 and "unfinished format -> FAT16 labelled XRBOOT" in out and "formatted" in out, out)
        check_xrboot("format finished")
        rig.restore({"pad": factory["pad"]})
        write_device(rig.loops["pad"], formatted[:FIRST_BLOCK])
        before = rig.snapshot()
        code, out = rig.run("--install", "-y")
        expect("install over a lone boot sector refused",
               code == 1 and "holds data: a FAT without a volume label" in out and not rig.changed(before), out)
        rig.attach("tiny", bytes(1 << 20))
        code, out = rig.run("--status", pad=rig.loops["tiny"])
        expect("status of a pad too small to format", code == 0 and status(out)["XRBOOT partition"] ==
               f"NOT FOUND (no partition is labelled XRBOOT, and {rig.loops['tiny']} is too small to format)", out)
        code, out = rig.run("--make-xrboot", "-y", pad=rig.loops["tiny"])
        expect("make-xrboot on a pad too small to format refused", code == 1 and "is too small to format" in out
               and not rig.changed(before) and not any(read_device(rig.loops["tiny"], 1 << 20)), out)

        rig.mkfs("-F", "32", "-S", "512", "-s", "1", "-n", "XRBOOT", name="pad512")
        with rig.mounted("pad512", writable=True) as root:
            (root / "keep.txt").write_text("keep")
        code, out = rig.run("--status", pad=rig.loops["pad512"])
        expect("status of a FAT32 XRBOOT the firmware mounts", code == 0 and status(out)["XRBOOT partition"] ==
               f"INCOMPLETE ({rig.loops['pad512']} has no loader/loader.conf)", out)
        code, out = rig.run("--make-xrboot", "-y", pad=rig.loops["pad512"])
        expect("make-xrboot adds loader.conf to a FAT32 XRBOOT", code == 0 and "loader/loader.conf created" in out
               and rig.files("pad512") == {"keep.txt": b"keep", "loader": None, "loader/loader.conf": b""}, out)

        rig.mkfs("-F", "32", "-S", "512", "-s", "1", name="pad512")
        with rig.mounted("pad512", writable=True) as root:
            for index in range(20):
                (root / f"F{index}.TXT").write_text("x")
        subprocess.run(["fatlabel", rig.loops["pad512"], "XRBOOT"], capture_output=True, check=True)
        boot = read_device(rig.loops["pad512"], 512)
        first = (int.from_bytes(boot[0x0E:0x10], "little") + boot[0x10] * int.from_bytes(boot[0x24:0x28], "little")) * 512
        code, out = rig.run("--status", pad=rig.loops["pad512"])
        expect("FAT32 label in the second root cluster found",
               b"XRBOOT" not in read_device(rig.loops["pad512"], 512, first) and code == 0
               and status(out)["XRBOOT partition"] == f"INCOMPLETE ({rig.loops['pad512']} has no loader/loader.conf)",
               out)

        rig.restore(factory)
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT", name="pad2")
        before = rig.snapshot()
        code, out = rig.strace(("-o", "/dev/null", "-P", rig.loops["pad2"], "-e", "trace=openat", "-e",
                                "inject=openat:error=EIO"), "--install", "-y")
        expect("an unreadable partition stops the format", code == 1 and
               f"ABORT: XRBOOT partition: UNREADABLE ({rig.loops['pad2']} can't be read: " in out
               and not rig.changed(before), out)
        code, out = rig.run("--status")
        expect("XRBOOT found by its label on another partition",
               code == 0 and status(out)["XRBOOT partition"] ==
               f"INCOMPLETE ({rig.loops['pad2']} has no loader/loader.conf)", out)
        code, out = rig.run("--install", "-y")
        expect("install uses the XRBOOT it found and leaves the blank pad alone", code == 0
               and rig.files("pad2") == {"loader": None, "loader/loader.conf": b""} and rig.image("pad") == factory["pad"]
               and "formatted" not in out and status(out)["XRBOOT partition"] == f"OK ({rig.loops['pad2']})", out)
        write_device(rig.loops["pad"], b"\x01", 20 << 20)
        before = rig.snapshot()
        code, out = rig.run("--make-xrboot", "-y")
        expect("make-xrboot after that: nothing to do, a pad holding something is left alone",
               code == 0 and "nothing to do" in out and not rig.changed(before), out)
        code, out = rig.run("--make-xrboot", "-y", pad=rig.loops["pad512"])
        expect("make-xrboot with XRBOOT on two partitions refused", code == 1 and
               f"ABORT: XRBOOT partition: SEVERAL ({rig.loops['pad512']} and {rig.loops['pad2']}, XrBoot takes "
               "whichever it finds first)" in out, out)
        rig.restore(factory)
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT", name="pad2")
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT")
        before = rig.snapshot()
        code, out = rig.strace(("-o", "/dev/null", "-P", rig.loops["pad2"], "-e", "trace=openat", "-e",
                                "inject=openat:error=EIO"), "--install", "-y")
        expect("one XRBOOT found and an unreadable partition: install refused", code == 1 and
               f"ABORT: XRBOOT partition: UNREADABLE ({rig.loops['pad']} is labelled XRBOOT, but {rig.loops['pad2']} "
               "can't be read: " in out
               and not rig.changed(before), out)
        for action in ("--status", "--install", "--make-xrboot"):
            code, out = rig.run(action, "-y")
            expect(f"{action} with two XRBOOT", code == (0 if action == "--status" else 1) and
                   status(out)["XRBOOT partition"].startswith("SEVERAL (") and (action == "--status" or
                   "ABORT: XRBOOT partition: SEVERAL (" in out) and not rig.changed(before),
                   out)
        rig.restore(factory)
        rig.mkfs("-F", "32", "-n", "XRBOOT", name="pad2")
        before = rig.snapshot()
        code, out = rig.run("--install", "-y")
        expect("install with an XRBOOT the firmware can't mount elsewhere refused, the blank pad left alone",
               code == 1 and f"ABORT: XRBOOT partition: FAT ERROR ({rig.loops['pad2']}: FAT32 with" in out
               and not rig.changed(before), out)
        rig.restore(factory)
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "OTHER", name="pad2")
        other = rig.image("pad2")
        code, out = rig.run("--install", "-y")
        expect("a FAT labelled OTHER elsewhere is ignored and kept", code == 0 and "formatted" in out
               and rig.image("pad2") == other, out)
        check_installed("install next to a FAT labelled OTHER")
        rig.restore({"pad2": factory["pad2"]})
        rig.mkfs("-F", "16", "-S", "4096", "-s", "1", "-n", "XRBOOT")
        with rig.mounted("pad", writable=True) as root:
            (root / "loader" / "entries").mkdir(parents=True)
            (root / "loader" / "entries" / "linux.conf").write_text("title Linux\n")
            (root / "loader" / "loader.conf").write_text("default linux\n")
        populated = rig.files("pad")
        before = rig.snapshot()
        code, out = rig.run("--make-xrboot", "-y")
        expect("make-xrboot on a ready XRBOOT: nothing to do", code == 0 and "nothing to do" in out, out)
        code, out = rig.run("--install", "-y")
        expect("install keeps a ready XRBOOT", code == 0 and rig.image("pad") == before["pad"], out)
        with rig.mounted("pad", writable=True) as root:
            (root / "loader" / "loader.conf").unlink()
        with rig.mounted("pad", writable=True) as root:
            code, out = rig.run("--make-xrboot", "-y", settle=False)
            present = (root / "loader" / "loader.conf").exists()
        expect("make-xrboot through an existing mount", code == 0 and present, out)
        populated["loader/loader.conf"] = b""
        check_xrboot("XRBOOT kept", populated)
        with rig.mounted("pad", writable=True) as root:
            (root / "loader" / "loader.conf").unlink()
        before = rig.snapshot()
        with rig.mounted("pad"):
            outs = [rig.run(*action, settle=False) for action in (("--check",), ("--make-xrboot", "--dry-run"),
                                                                   ("--make-xrboot", "-y"))]
        expect("check and dry run refuse a read-only XRBOOT mount", all(
            code == 1 and "is mounted read-only at" in out and "WAS WRITTEN" not in out for code, out in outs)
               and not rig.changed(before), "".join(out for _, out in outs))

        rig.restore(factory)
        code, out = rig.strace(("-f", "-o", "/dev/null", "-e", "trace=fsync", "-e", "inject=fsync:error=EIO:when=1"),
                               "--install", "-y")
        expect("failed mkfs writes nothing", code == 1 and "mkfs.fat" in out and "WAS WRITTEN" not in out
               and not rig.changed(factory), out)
        code, out = rig.run("--install", "-y")
        expect("install after a failed mkfs", code == 0, out)
        check_installed("after a failed mkfs")

        rig.restore(installed)
        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").write_bytes(old)
        rig.set_quest(armed(3))
        replace = rig.snapshot()
        rig.restore(installed)
        rig.set_quest(armed(3))
        uninstall = rig.snapshot()
        rig.restore(installed)
        with rig.mounted("logfs", writable=True) as root:
            (root / "payload.efi").write_bytes(old)
        rig.set_quest(DISARMED)
        payload_only = rig.snapshot()
        rig.restore(factory)
        for offset in (0, 20 << 20, SIZES["pad"] - 1):
            write_device(rig.loops["pad"], b"\x01", offset)
        leftovers = rig.snapshot()

        def installed_state():
            files = rig.files("logfs")
            if rig.image("toolsfv") != launcher or files.get("payload.efi") != payload:
                return "toolsfv or payload.efi differ"
            if fields(files["quest_param"]) != armed(1) or "loader/loader.conf" not in rig.files("pad"):
                return f"quest_param {fields(files['quest_param'])} or no loader/loader.conf"
            return None

        def payload_state():
            files = rig.files("logfs")
            if files.get("payload.efi") != payload or fields(files["quest_param"]) != DISARMED:
                return f"payload.efi or quest_param {fields(files['quest_param'])}"
            return None

        def formatted_state():
            pad = rig.image("pad")
            if pad[0x36:0x3E] != b"FAT16   " or any(pad[1 << 20:]):
                return "the pad is not a FAT16 or holds data past its first MiB"
            if rig.files("pad") != {"loader": None, "loader/loader.conf": b""}:
                return "XRBOOT holds other files"
            return None

        def uninstalled_state():
            files = rig.files("logfs")
            if rig.image("toolsfv") != zeros or "payload.efi" in files or fields(files["quest_param"]) != DISARMED:
                return f"toolsfv, payload.efi or quest_param {fields(files['quest_param'])}"
            return None

        def unsafe(start):
            toolsfv = rig.image("toolsfv")
            if toolsfv[0x28:0x2C] == b"_FVH" and toolsfv not in (launcher, start["toolsfv"]):
                return "toolsfv holds a firmware volume that is neither the old one nor the launcher"
            quest = fields(rig.quest())
            if quest["CurrStep"] == 3 and quest["Quefi"] != 0:
                if toolsfv != launcher:
                    return f"armed with toolsfv {sha256(toolsfv)}"
                if rig.files("logfs").get("payload.efi") not in (payload, old):
                    return "armed with an incomplete payload.efi"
            return None

        for name, start, action, finished in (
                ("install from the factory state", factory, "--install", installed_state),
                ("install over another armed payload", replace, "--install", installed_state),
                ("--payload over another disarmed payload", payload_only, "--payload", payload_state),
                ("make-xrboot over a pad holding something", leftovers, "--make-xrboot", formatted_state),
                ("uninstall", uninstall, "--uninstall", uninstalled_state)):
            trace = work / "trace"
            rig.restore(start)
            code, out = rig.strace(("-f", "-o", str(trace), "-e", "trace=" + ",".join(WRITES + ("write",))),
                                   action, "-y")
            expect(f"{name} under strace", code == 0, out)
            lines = [line.split(None, 1) for line in trace.read_text().splitlines()]
            parent = next((pid for pid, call in lines if call.startswith("--- SIGCHLD")), lines[0][0])
            calls = collections.Counter((pid, call.split("(")[0]) for pid, call in lines
                                        if (call.split("(")[0] in WRITES) or
                                        (call.startswith("write(") and int(call[6:].split(",")[0]) > 2))
            points = sorted({(pid != parent, syscall, when) for (pid, syscall), count in calls.items()
                             if (pid != parent) or (syscall != "write") for when in range(1, count + 1)})
            problems = []
            for child, syscall, when in points:
                for fault in ("signal=KILL", "error=EIO"):
                    if fault == "error=EIO" and syscall not in ("pwrite64", "fsync", "write"):
                        continue
                    rig.restore(start)
                    code, out = rig.strace((*(("-f",) if child else ()), "-o", "/dev/null", "-e", f"trace={syscall}",
                                            *(("-e", "trace-fds=!0,1,2") if syscall == "write" else ()),
                                            "-e", f"inject={syscall}:{fault}:when={when}"), action, "-y")
                    point = f"{fault} at {'a child' if child else 'xrboot'}'s {syscall} #{when}"
                    if child and (code != 1 or rig.changed(start)):
                        problems.append(f"{point}: did not stop before writing: {out}")
                    if not child and fault == "error=EIO" and (code != 1 or "WAS WRITTEN" not in out):
                        problems.append(f"{point}: not reported: {out}")
                    problem = unsafe(start)
                    if problem is not None:
                        problems.append(f"{point}: {problem}")
                    code, out = rig.run(action, "-y")
                    problem = finished()
                    if code != 0 or problem is not None:
                        problems.append(f"{point}: {action} again: {problem}: {out}")
            expect(f"{name}: every kill and I/O error leaves a safe state and {action} again finishes it "
                   f"({len(points)} points: {dict(collections.Counter(syscall for _, syscall, _ in points))})",
                   not problems, "\n".join(problems))
    finally:
        rig.detach()
        shutil.rmtree(work)
        UDEV_RULE.unlink()
        subprocess.run(["udevadm", "control", "--reload"])

    expect("no sanitizer reports", not sanitizer_reports, "\n".join(sanitizer_reports[:3]))
    print("all passed" if not failed else f"{failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
