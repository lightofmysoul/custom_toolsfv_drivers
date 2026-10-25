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

import payload
import quest_param as qp

SCRIPT = pathlib.Path(payload.__file__).resolve()


def losetup(image):
    return subprocess.run(["losetup", "-f", "--show", image], capture_output=True, text=True,
                          check=True).stdout.strip()


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit("usage: test_payload.py HelloPayload.efi [logfs image or device]")
    qp.private_mount_namespace()
    hello = pathlib.Path(sys.argv[1]).read_bytes()
    work = pathlib.Path(tempfile.mkdtemp(prefix="payload_test.", dir=SCRIPT.parent))
    logfs_image = work / "logfs.img"
    subprocess.run(["dd", f"if={sys.argv[2] if len(sys.argv) > 2 else '/dev/disk/by-partlabel/logfs'}",
                    f"of={logfs_image}", "bs=1M", "status=none"], check=True)
    original = logfs_image.read_bytes()
    loop = losetup(logfs_image)
    backups = work / "backups"
    failed = 0

    def expect(name, ok, detail=""):
        nonlocal failed
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}{': ' + detail if detail and not ok else ''}")

    def cli(*args):
        result = subprocess.run([sys.executable, str(SCRIPT), *args, "--logfs-dev", loop,
                                 "--backup-dir", str(backups)], capture_output=True, text=True)
        return result.returncode, result.stdout + result.stderr

    def image():
        return qp.pread(loop, 0, qp.LOGFS[1])

    def files(data):
        return payload.entries(data, payload.Volume(data))

    def content(data, name):
        volume = payload.Volume(data)
        return volume.read(data, payload.entries(data, volume)[name])

    def write_file(name, data):
        path = work / name
        path.write_bytes(data)
        return str(path), sha(data)

    def install(data, name="candidate.efi", *extra):
        path, digest = write_file(name, data)
        return cli("install", path, "--sha256", digest, *extra)

    def patched(*edits):
        data = bytearray(hello)
        for offset, fmt, value in edits:
            struct.pack_into(fmt, data, offset, value)
        return bytes(data)

    try:
        pe = struct.unpack_from("<I", hello, 0x3C)[0]
        code, out = cli("show")
        expect("show", code == 0 and "payload.efi: none" in out, out)

        path, _ = write_file("hello.efi", hello)
        code, out = cli("install", path, "--sha256", "0" * 64)
        expect("wrong sha256 refused", code == 1 and "sha256" in out and image() == original, out)

        optional = pe + 24
        table = optional + struct.unpack_from("<H", hello, pe + 20)[0]
        data_section = next(table + 40 * index for index in range(struct.unpack_from("<H", hello, pe + 6)[0])
                            if struct.unpack_from("<I", hello, table + 40 * index + 36)[0] & 0x80000000)
        block = struct.unpack_from("<I", hello, data_section + 20)[0] + 0x100
        block_rva = struct.unpack_from("<I", hello, data_section + 12)[0] + 0x100
        debug = struct.unpack_from("<I", hello, optional + 112 + 48)[0]

        def relocation(second):
            return patched((optional + 112 + 40, "<I", block_rva), (optional + 112 + 44, "<I", 12),
                           (block, "<I", 0x1000), (block + 4, "<I", 12), (block + 8, "<H", 0xA008),
                           (block + 10, "<H", second))

        for name, data, message in (
                ("not PE", b"\x7fELF" + bytes(200), "MZ"),
                ("x64", patched((pe + 4, "<H", 0x8664)), "AArch64"),
                ("runtime driver", patched((optional + 68, "<H", 12)), "subsystem"),
                ("relocations stripped", patched((pe + 22, "<H", 0x0023)), "relocations stripped"),
                ("truncated optional header", hello[:optional + 0x50], "optional header truncated"),
                ("truncated section data", hello[:len(hello) // 2], "outside the file"),
                ("entry outside the image", patched((optional + 16, "<I", struct.unpack_from("<I", hello, optional + 56)[0])),
                 "entry point"),
                ("entry in a data section", patched((optional + 16, "<I", block_rva)), "entry point"),
                ("17 data directories", patched((optional + 108, "<I", 17)), "data directory count"),
                ("imports", patched((optional + 120, "<I", block_rva), (optional + 124, "<I", 0x28)), "imports"),
                ("overlapping sections", patched((data_section + 12, "<I", struct.unpack_from("<I", hello, table + 12)[0])),
                 "overlap"),
                ("relocation type 3", relocation(0x3010), "relocation type 3"),
                ("unterminated CodeView name", patched((debug + 16, "<I", 24)), "CodeView"),
                ("unaligned SizeOfImage", patched((optional + 56, "<I", struct.unpack_from("<I", hello, optional + 56)[0] - 0x100)),
                 "SizeOfImage")):
            code, out = install(data)
            expect(f"{name} refused", code == 1 and message in out and image() == original, out)
        expect("valid DIR64 relocation accepted", payload.check_pe(relocation(0)) == "UEFI application")

        code, out = install(hello, "hello.efi", "--dry-run")
        expect("dry run writes nothing", code == 0 and image() == original, out)

        code, out = install(hello, "hello.efi")
        installed = image()
        backup = sorted(backups.glob("*-install"))[-1]
        expect("install", code == 0 and content(installed, payload.PAYLOAD) == hello
               and payload.CONSUMED not in files(installed), out)
        expect("install backup holds the old partition", (backup / "logfs.img").read_bytes() == original)

        bigger = hello + bytes(9000)
        code, out = install(bigger, "bigger.efi")
        expect("install replaces a pending payload", code == 0 and content(image(), payload.PAYLOAD) == bigger, out)

        with qp.mounted(loop, "rw") as quest_param_path:
            os.rename(quest_param_path.parent / payload.PAYLOAD, quest_param_path.parent / payload.CONSUMED)
        code, out = install(hello, "hello.efi")
        expect("install removes payload.ran", code == 0 and content(image(), payload.PAYLOAD) == hello
               and payload.CONSUMED not in files(image()), out)

        with qp.mounted(loop, "rw") as quest_param_path:
            os.rename(quest_param_path.parent / payload.PAYLOAD, quest_param_path.parent / payload.CONSUMED)
        edk2_style = bytearray(image())
        *lfn_slots, short_slot = files(bytes(edk2_style))[payload.CONSUMED].slots
        for slot in lfn_slots:
            edk2_style[slot] = 0xE5
        edk2_style[short_slot + 0x0C] = 0x18
        with open(loop, "r+b") as device:
            device.write(edk2_style)
            device.flush()
            os.fsync(device.fileno())
        renamed = files(bytes(edk2_style)).get(payload.CONSUMED)
        code, out = install(hello, "hello.efi")
        expect("install removes an EDK2-style payload.ran (8.3, case flags)",
               lfn_slots and renamed is not None and renamed.slots == (short_slot,) and code == 0
               and content(image(), payload.PAYLOAD) == hello and payload.CONSUMED not in files(image()), out)

        code, out = cli("remove")
        removed = image()
        before = payload.Volume(original)
        reclaimed = sum(len(before.chain(entry)) for name, entry in files(original).items() if name in payload.MANAGED)
        expect("remove", code == 0 and not set(payload.MANAGED) & set(files(removed))
               and payload.Volume(removed).free() == before.free() + reclaimed, out)
        code, out = cli("remove")
        expect("remove with nothing installed", code == 0 and "nothing to remove" in out and image() == removed, out)

        free = payload.Volume(removed).free() * payload.Volume(removed).cluster_size
        code, out = install(hello + bytes(free - len(hello) - 32768), "huge.efi")
        expect("payload leaving no room for the log refused",
               code == 1 and "would stay free" in out and image() == removed, out)

        with tempfile.TemporaryDirectory() as mountpoint:
            subprocess.run(["mount", "-o", "ro", loop, mountpoint], check=True)
            code, out = install(hello, "hello.efi")
            subprocess.run(["umount", mountpoint], check=True)
        expect("mounted logfs refused", code == 1 and "in use" in out, out)

        payload.check_changes(original, installed, hello)
        expect("diff of the real install passes", True)
        volume = payload.Volume(installed)
        entries = files(installed)
        log_cluster = entries["uefilog1.txt"].cluster
        free_cluster = next(cluster for cluster in range(2, volume.last + 1) if volume.entry(cluster) == 0)
        other = next(entry for name, entry in entries.items() if name not in payload.MANAGED and entry.attribute == 0x20)

        def fat_set(data, cluster, value, copies=range(volume.copies)):
            for copy in copies:
                offset = volume.fat + copy * volume.fat_size + cluster + cluster // 2
                word = struct.unpack_from("<H", data, offset)[0]
                word = (word & 0x000F) | (value << 4) if cluster & 1 else (word & 0xF000) | value
                struct.pack_into("<H", data, offset, word)

        tampered = {
            "unrelated data": lambda data: data.__setitem__(volume.offset(log_cluster), data[volume.offset(log_cluster)] ^ 1),
            "unrelated FAT entry": lambda data: fat_set(data, free_cluster, 0xFFF),
            "one FAT copy": lambda data: fat_set(data, free_cluster, 0xFFF, copies=[1]),
            "other entry attribute": lambda data: data.__setitem__(other.slots[-1] + 0x0B, 0x21),
            "boot sector": lambda data: data.__setitem__(0x25, data[0x25] ^ 0x01),
            "space after the filesystem": lambda data: data.__setitem__(volume.end + 100, 1),
            "payload data": lambda data: data.__setitem__(volume.offset(entries["payload.efi"].cluster) + 200, 0x55),
        }
        for name, tamper in tampered.items():
            data = bytearray(installed)
            tamper(data)
            try:
                payload.check_changes(original, bytes(data), hello)
                expect(f"diff catches a change in {name}", False)
            except qp.Abort:
                expect(f"diff catches a change in {name}", True)

        real_verify = payload.verify

        def failing_verify(*args):
            raise qp.Abort("simulated failure after the write")

        payload.verify = failing_verify
        path, digest = write_file("hello.efi", hello)
        sys.argv = ["payload.py", "install", path, "--sha256", digest, "--logfs-dev", loop,
                    "--backup-dir", str(backups)]
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                payload.main()
            expect("failure after write is reported", False)
        except qp.Abort as error:
            expect("failure after write is reported",
                   "WAS WRITTEN" in str(error) and "restore --from" in str(error), str(error))
        finally:
            payload.verify = real_verify

        code, out = cli("restore", "--from", str(backup))
        expect("restore writes the backup back", code == 0 and image() == original, out)

        armed_dir = work / "armed_backup"
        armed_dir.mkdir()
        armed = bytearray(original)
        _, block = qp.quest_param_location(original)
        armed[block:block + qp.SIZE] = qp.patch(original[block:block + qp.SIZE], qp.ARMED)
        (armed_dir / "logfs.img").write_bytes(armed)
        (armed_dir / "SHA256SUMS").write_text(f"{sha(bytes(armed))}  logfs.img\n")
        code, out = cli("restore", "--from", str(armed_dir))
        expect("restore of an armed backup refused", code == 1 and "never arms" in out and image() == original, out)

        (armed_dir / "SHA256SUMS").write_text(f"{'0' * 64}  logfs.img\n")
        code, out = cli("restore", "--from", str(armed_dir))
        expect("restore of a damaged backup refused", code == 1 and "SHA256SUMS" in out and image() == original, out)
    finally:
        subprocess.run(["losetup", "-d", loop])
        subprocess.run(["rm", "-rf", str(work)])

    print("all passed" if not failed else f"{failed} failed")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
