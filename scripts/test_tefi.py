#!/usr/bin/env python3
import contextlib
import io
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

import tefi

SCRIPT = pathlib.Path(tefi.__file__).resolve()
QUEST = slice(tefi.PARAM_COPY_OFFSET, tefi.PARAM_COPY_OFFSET + tefi.QUEST_SIZE)


def losetup(image):
    return subprocess.run(["losetup", "-f", "--show", image], capture_output=True, text=True,
                          check=True).stdout.strip()


def write_device(device, data, offset=0):
    with open(device, "r+b") as file:
        file.seek(offset)
        file.write(data)
        file.flush()
        os.fsync(file.fileno())


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit("usage: test_tefi.py HelloPayload.efi toolsfv_launcher.img [logfs image or device]")
    tefi.private_mount_namespace()
    hello = pathlib.Path(sys.argv[1]).read_bytes()
    launcher = pathlib.Path(sys.argv[2]).read_bytes()
    work = pathlib.Path(tempfile.mkdtemp(prefix="tefi_test.", dir=SCRIPT.parent))
    subprocess.run(["dd", f"if={sys.argv[3] if len(sys.argv) > 3 else '/dev/disk/by-partlabel/logfs'}",
                    f"of={work / 'logfs.img'}", "bs=1M", "status=none"], check=True)
    original = bytearray((work / "logfs.img").read_bytes())
    volume = tefi.Volume(original)
    block = tefi.quest_block(volume, tefi.entries(original, volume))
    original[block:block + tefi.QUEST_SIZE] = tefi.patch(original[block:block + tefi.QUEST_SIZE], tefi.DISARMED)
    original = bytes(original)
    (work / "logfs.img").write_bytes(original)
    param_image = bytearray(tefi.PARAM[1])
    param_image[QUEST] = original[block:block + tefi.QUEST_SIZE]
    (work / "param.img").write_bytes(param_image)
    (work / "toolsfv.img").write_bytes(launcher)
    (work / "empty.img").write_bytes(bytes(tefi.TOOLSFV[1]))
    loops = {name: losetup(work / f"{name}.img") for name in ("logfs", "param", "toolsfv", "empty")}
    backups = work / "backups"
    failed = 0

    def expect(name, ok, detail=""):
        nonlocal failed
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}{': ' + detail if detail and not ok else ''}")

    def arguments(toolsfv="toolsfv"):
        return ["--logfs-dev", loops["logfs"], "--param-dev", loops["param"], "--toolsfv-dev", loops[toolsfv],
                "--backup-dir", str(backups)]

    def cli(*args, toolsfv="toolsfv"):
        result = subprocess.run([sys.executable, str(SCRIPT), *args, *arguments(toolsfv)], capture_output=True,
                                text=True)
        return result.returncode, result.stdout + result.stderr

    def image():
        return tefi.pread(loops["logfs"], 0, tefi.LOGFS[1])

    def files(data):
        return tefi.entries(data, tefi.Volume(data))

    def content(data, name):
        volume = tefi.Volume(data)
        return volume.read(data, tefi.entries(data, volume)[name])

    def quest(data):
        return tefi.state_name(data[block:block + tefi.QUEST_SIZE])

    def install(data, name="candidate.efi", *extra, toolsfv="toolsfv"):
        path = work / name
        path.write_bytes(data)
        return cli("--install", str(path), *extra, toolsfv=toolsfv)

    def set_param(target, **extra):
        param_image[QUEST] = tefi.patch(param_image[QUEST], dict(target, **extra))
        write_device(loops["param"], bytes(param_image))

    def set_logfs_quest(target):
        current = image()[block:block + tefi.QUEST_SIZE]
        write_device(loops["logfs"], tefi.patch(current, target), block)

    def simulate_boot(left, param):
        set_logfs_quest(left)
        set_param(param)

    def patched(*edits):
        data = bytearray(hello)
        for offset, fmt, value in edits:
            struct.pack_into(fmt, data, offset, value)
        return bytes(data)

    try:
        code, out = cli("--status")
        expect("status", code == 0 and "toolsfv: launcher," in out and "quest_param: disarmed" in out, out)

        header = tefi.BOOT_LOG_START + " - Message - Optional Info\n"
        old_run = "toolsfv: payload returned Success\r\n"
        expect("launcher output of older boots ignored",
               tefi.launcher_output(old_run + "<5>[    0.000000] Linux version\n" + header + "UEFI Total\n") == [])
        expect("launcher output of this boot shown",
               tefi.launcher_output(header + old_run + header + "toolsfv: launcher at 0x1\r\n") ==
               ["toolsfv: launcher at 0x1"])
        expect("no firmware log of this boot", tefi.launcher_output(old_run) is None)

        pe = struct.unpack_from("<I", hello, 0x3C)[0]
        optional = pe + 24
        table = optional + struct.unpack_from("<H", hello, pe + 20)[0]
        data_section = next(table + 40 * index for index in range(struct.unpack_from("<H", hello, pe + 6)[0])
                            if struct.unpack_from("<I", hello, table + 40 * index + 36)[0] & 0x80000000)
        reloc_offset = struct.unpack_from("<I", hello, data_section + 20)[0] + 0x100
        reloc_rva = struct.unpack_from("<I", hello, data_section + 12)[0] + 0x100
        debug = struct.unpack_from("<I", hello, optional + 112 + 48)[0]
        image_size = struct.unpack_from("<I", hello, optional + 56)[0]

        def relocation(second):
            return patched((optional + 152, "<I", reloc_rva), (optional + 156, "<I", 12),
                           (reloc_offset, "<I", 0x1000), (reloc_offset + 4, "<I", 12),
                           (reloc_offset + 8, "<H", 0xA008), (reloc_offset + 10, "<H", second))

        for name, data, message in (
                ("not PE", b"\x7fELF" + bytes(200), "MZ"),
                ("x64", patched((pe + 4, "<H", 0x8664)), "AArch64"),
                ("runtime driver", patched((optional + 68, "<H", 12)), "subsystem"),
                ("relocations stripped", patched((pe + 22, "<H", 0x0023)), "relocations stripped"),
                ("truncated optional header", hello[:optional + 0x50], "optional header truncated"),
                ("truncated section data", hello[:len(hello) // 2], "outside the file"),
                ("entry outside the image", patched((optional + 16, "<I", image_size)), "entry point"),
                ("entry in a data section", patched((optional + 16, "<I", reloc_rva)), "entry point"),
                ("17 data directories", patched((optional + 108, "<I", 17)), "data directory count"),
                ("imports", patched((optional + 120, "<I", reloc_rva), (optional + 124, "<I", 0x28)), "imports"),
                ("overlapping sections",
                 patched((data_section + 12, "<I", struct.unpack_from("<I", hello, table + 12)[0])), "overlap"),
                ("relocation type 3", relocation(0x3010), "relocation type 3"),
                ("unterminated CodeView name", patched((debug + 16, "<I", 24)), "CodeView"),
                ("unaligned SizeOfImage", patched((optional + 56, "<I", image_size - 0x100)), "SizeOfImage")):
            code, out = install(data)
            expect(f"{name} refused", code == 1 and message in out and image() == original, out)
        expect("valid DIR64 relocation accepted", tefi.check_payload(relocation(0)) == "UEFI application")

        code, out = install(hello, toolsfv="empty")
        expect("toolsfv without the launcher refused",
               code == 1 and "does not hold the launcher" in out and image() == original, out)
        code, out = cli("--install", str(work / "missing.efi"))
        expect("missing file refused", code == 1 and "cannot read" in out and image() == original, out)
        code, out = install(hello, "hello.efi", "--dry-run")
        expect("dry run writes nothing", code == 0 and image() == original, out)

        code, out = install(hello, "hello.efi")
        installed = image()
        install_backup = sorted(backups.glob("*-install"))[-1]
        expect("install writes payload.efi and arms", code == 0 and content(installed, tefi.PAYLOAD) == hello
               and quest(installed) == "armed", out)
        expect("install backup holds the old partition and quest copies",
               (install_backup / "logfs.img").read_bytes() == original
               and (install_backup / "quest_param.logfs").read_bytes() == original[block:block + tefi.QUEST_SIZE]
               and (install_backup / "quest_param.param").read_bytes() == bytes(param_image[QUEST]))

        bigger = hello + bytes(9000)
        code, out = install(bigger, "bigger.efi")
        expect("install over an armed payload replaces it", code == 0 and content(image(), tefi.PAYLOAD) == bigger
               and quest(image()) == "armed" and "armed, 1 quest boot -> armed, 1 quest boot" in out, out)

        simulate_boot(tefi.armed(tefi.LAUNCHER_BOOTS), tefi.ARMED)
        code, out = cli("--status")
        expect("status after a run: re-armed by the launcher, param copy one boot behind",
               code == 0 and "quest_param: armed, 3 quest boots; param copy armed, 1 quest boot" in out
               and f"the launcher runs {tefi.PAYLOAD}" in out, out)
        simulate_boot(tefi.armed(2), tefi.armed(tefi.LAUNCHER_BOOTS))
        code, out = cli("--status")
        expect("status after a cancelled quest boot",
               code == 0 and "quest_param: armed, 2 quest boots; param copy armed, 3 quest boots" in out, out)
        code, out = install(hello, "hello.efi")
        expect("install over a running payload arms one quest boot",
               code == 0 and content(image(), tefi.PAYLOAD) == hello
               and "armed, 2 quest boots -> armed, 1 quest boot" in out, out)
        simulate_boot(tefi.armed(tefi.LAUNCHER_BOOTS + 1), tefi.ARMED)
        code, out = install(hello, "hello.efi")
        expect("more quest boots than the launcher arms refused",
               code == 1 and "not a known quest state" in out and content(image(), tefi.PAYLOAD) == hello, out)
        simulate_boot(tefi.armed(tefi.LAUNCHER_BOOTS), tefi.ARMED)

        code, out = cli("--uninstall")
        removed = image()
        before = tefi.Volume(original)
        reclaimed = sum(len(before.chain(entry)) for name, entry in files(original).items() if name in tefi.MANAGED)
        expect("uninstall removes the payload and disarms",
               code == 0 and not set(tefi.MANAGED) & set(files(removed)) and quest(removed) == "disarmed"
               and tefi.Volume(removed).free() == before.free() + reclaimed, out)
        code, out = cli("--uninstall")
        expect("uninstall with nothing installed", code == 0 and "nothing to uninstall" in out and image() == removed,
               out)

        free = tefi.Volume(removed).free() * tefi.Volume(removed).cluster_size
        code, out = install(hello + bytes(free - len(hello) - 32768), "huge.efi")
        expect("payload leaving no room for the log refused",
               code == 1 and "would stay free" in out and image() == removed, out)

        with tempfile.TemporaryDirectory() as mountpoint:
            subprocess.run(["mount", "-o", "ro", loops["logfs"], mountpoint], check=True)
            code, out = install(hello, "hello.efi")
            subprocess.run(["umount", mountpoint], check=True)
        expect("mounted logfs refused", code == 1 and "in use" in out and image() == removed, out)

        set_param(tefi.DISARMED, ParamImportRequest=1)
        code, out = install(hello, "hello.efi")
        expect("param ParamImportRequest refused", code == 1 and "ParamImportRequest" in out and image() == removed,
               out)
        set_param(tefi.DISARMED)
        set_logfs_quest(dict(tefi.DISARMED, CurrStep=1))
        code, out = install(hello, "hello.efi")
        expect("unknown logfs quest state refused", code == 1 and "not a known quest state" in out, out)
        set_logfs_quest(tefi.DISARMED)

        tefi.check_changes(original, installed, hello, tefi.patch(original[block:block + tefi.QUEST_SIZE], tefi.ARMED))
        expect("diff of the real install passes", True)
        volume = tefi.Volume(installed)
        entries = files(installed)
        log_cluster = entries["uefilog1.txt"].cluster
        free_cluster = next(cluster for cluster in range(2, volume.last + 1) if volume.entry(cluster) == 0)
        other = next(entry for name, entry in entries.items()
                     if name not in tefi.MANAGED and name != tefi.QUEST_PARAM and entry.attribute == 0x20)
        quest_slot = entries[tefi.QUEST_PARAM].slots[-1]

        def fat_set(data, cluster, value, copies=range(volume.copies)):
            for copy in copies:
                offset = volume.fat + copy * volume.fat_size + cluster + cluster // 2
                word = struct.unpack_from("<H", data, offset)[0]
                word = (word & 0x000F) | (value << 4) if cluster & 1 else (word & 0xF000) | value
                struct.pack_into("<H", data, offset, word)

        tampered = {
            "unrelated data": lambda data: data.__setitem__(volume.offset(log_cluster),
                                                            data[volume.offset(log_cluster)] ^ 1),
            "unrelated FAT entry": lambda data: fat_set(data, free_cluster, 0xFFF),
            "one FAT copy": lambda data: fat_set(data, free_cluster, 0xFFF, copies=[1]),
            "other entry attribute": lambda data: data.__setitem__(other.slots[-1] + 0x0B, 0x21),
            "quest_param entry size": lambda data: data.__setitem__(quest_slot + 0x1C, 0xE9),
            "quest_param bytes": lambda data: data.__setitem__(block + 0x30, 1),
            "boot sector": lambda data: data.__setitem__(0x25, data[0x25] ^ 0x01),
            "space after the filesystem": lambda data: data.__setitem__(volume.end + 100, 1),
            "payload data": lambda data: data.__setitem__(volume.offset(entries["payload.efi"].cluster) + 200, 0x55),
        }
        for name, tamper in tampered.items():
            data = bytearray(installed)
            tamper(data)
            try:
                tefi.check_changes(original, bytes(data), hello,
                                   tefi.patch(original[block:block + tefi.QUEST_SIZE], tefi.ARMED))
                expect(f"diff catches a change in {name}", False)
            except tefi.Abort:
                expect(f"diff catches a change in {name}", True)

        real_verify = tefi.verify

        def failing_verify(*args):
            raise tefi.Abort("simulated failure after the write")

        code, out = install(hello, "hello.efi")
        armed_image = image()
        tefi.verify = failing_verify
        sys.argv = ["tefi.py", "--install", str(work / "hello.efi"), *arguments()]
        suggested = None
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                tefi.main()
            expect("failure after write over an armed payload is reported", False)
        except tefi.Abort as error:
            suggested = re.search(r"--restore (\S+)\)", str(error))
            expect("failure after write over an armed payload is reported",
                   "WAS WRITTEN" in str(error) and suggested is not None and quest(image()) == "armed", str(error))
        finally:
            tefi.verify = real_verify

        if suggested is not None:
            code, out = cli("--restore", suggested[1])
            expected = bytearray(armed_image)
            expected[block:block + tefi.QUEST_SIZE] = tefi.patch(armed_image[block:block + tefi.QUEST_SIZE],
                                                                 tefi.DISARMED)
            expect("the suggested --restore works and disarms",
                   code == 0 and "restoring it disarmed" in out and image() == bytes(expected), out)

        code, out = cli("--restore", str(install_backup))
        expect("restore writes the backup back", code == 0 and image() == original, out)

        armed_dir = work / "armed_backup"
        armed_dir.mkdir()
        armed = bytearray(original)
        armed[block:block + tefi.QUEST_SIZE] = tefi.patch(original[block:block + tefi.QUEST_SIZE], tefi.ARMED)
        (armed_dir / "logfs.img").write_bytes(armed)
        (armed_dir / "SHA256SUMS").write_text(f"{tefi.sha256(bytes(armed))}  logfs.img\n")
        code, out = cli("--restore", str(armed_dir))
        expect("restore of an armed backup disarms it",
               code == 0 and "restoring it disarmed" in out and "already equals" in out and image() == original, out)
        (armed_dir / "SHA256SUMS").write_text(f"{'0' * 64}  logfs.img\n")
        code, out = cli("--restore", str(armed_dir))
        expect("restore of a damaged backup refused", code == 1 and "SHA256SUMS" in out and image() == original, out)

        same = [tefi.backup(work / "same_second", "install", {"data": bytes([index])}) for index in range(3)]
        expect("backups in the same second get their own directories",
               len(set(same)) == 3 and all((path / "data").read_bytes() == bytes([index])
                                           for index, path in enumerate(same)), str(same))
    finally:
        subprocess.run(["losetup", "-d", *loops.values()])
        subprocess.run(["rm", "-rf", str(work)])

    print("all passed" if not failed else f"{failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
