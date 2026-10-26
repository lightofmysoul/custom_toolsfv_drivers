#!/usr/bin/env python3
import pathlib
import re
import shutil
import subprocess
import tempfile
import time

import build_linuxboot

DONE = "rebooting at second"
EPERM, ENOENT = -1, -2


def build(work):
    out = work / "init"
    subprocess.run([build_linuxboot.LLVM / "clang", "--target=x86_64-linux-gnu", "-O2", "-static",
                    "-nostdlib", "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-mstackrealign",
                    "-fuse-ld=lld", "-Wl,-e,_start", "-DLOGFS_WAIT_SECONDS=1", "-o", out,
                    build_linuxboot.INIT_SOURCE], check=True)
    return out.read_bytes()


def uevent(name, major, minor, partname=None):
    text = f"MAJOR={major}\nMINOR={minor}\nDEVNAME={name}\nDEVTYPE={'partition' if partname else 'disk'}\n"
    return (text + (f"PARTN={minor}\nPARTNAME={partname}\n" if partname else "")).encode()


def run(init, files, timeout=10):
    root = pathlib.Path(tempfile.mkdtemp(prefix="init_test."))
    try:
        for path, data in {**files, "init": init, "dev/kmsg": b"", "mnt/.keep": b"", "sys/.keep": b""}.items():
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_bytes(data)
        (root / "init").chmod(0o755)
        kmsg = root / "dev/kmsg"
        process = subprocess.Popen(["unshare", "--user", "--map-root-user", "--mount", "chroot", root, "/init"])
        deadline = time.monotonic() + timeout
        while DONE not in kmsg.read_text() and process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        process.kill()
        process.wait()
        lines = [line.removeprefix("<2>toolsfv init: ") for line in kmsg.read_text().splitlines()]
        return [re.sub(r"(at second) \d+$", r"\1 N", line) for line in lines]
    finally:
        shutil.rmtree(root)


def main():
    work = pathlib.Path(tempfile.mkdtemp(prefix="init_build."))
    try:
        init = build(work)
    finally:
        shutil.rmtree(work)
    failed = 0

    def expect(name, lines, wanted):
        nonlocal failed
        ok = lines == ["started at second N", f"sysfs mount {EPERM}", *wanted, "rebooting at second N"]
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {name}{'' if ok else ': ' + repr(lines)}")

    modules = {"toolsfv/modules": b"a.ko\nmissing.ko\n\nb-c.ko\n", "lib/modules/a.ko": b"\x7fELF",
               "lib/modules/b-c.ko": b"\x7fELF"}
    disks = {"sys/class/block/sda/uevent": uevent("sda", 8, 0), "sys/class/block/sdb/uevent": uevent("sdb", 8, 16),
             "sys/class/block/sdb3/uevent": uevent("sdb3", 8, 19, "logfsx"),
             "sys/class/block/sda4/uevent": uevent("sda4", 8, 4, "boot")}
    loaded = [f"module a.ko {EPERM}", f"module missing.ko {ENOENT}", f"module b-c.ko {EPERM}", "modules loaded 0",
              "modules failed 3"]
    logfs = {"sys/class/block/sda5/uevent": uevent("sda5", 8, 5, "logfs")}
    second = {"sys/class/block/sdc1/uevent": uevent("sdc1", 259, 300, "logfs")}

    expect("one logfs: modules tried in order, mknod refused", run(init, {**modules, **disks, **logfs}),
           [*loaded, "logfs partitions 1", f"logfs mount {EPERM}"])
    expect("no logfs: waits, does not mount", run(init, {**modules, **disks}), [*loaded, "logfs partitions 0"])
    expect("two logfs: does not mount", run(init, {**modules, **disks, **logfs, **second}),
           [*loaded, "logfs partitions 2"])
    expect("no module list", run(init, {**disks, **logfs}),
           [f"module list {ENOENT}", "logfs partitions 1", f"logfs mount {EPERM}"])
    expect("no sysfs", run(init, modules), [*loaded, f"logfs partitions {ENOENT}"])
    print("all passed" if not failed else f"{failed} failed")
    raise SystemExit(failed != 0)


if __name__ == "__main__":
    main()
