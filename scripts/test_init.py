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
STUB = r"""
static long
sys3 (long number, long a, long b, long c)
{
  long  result;

  __asm__ volatile ("syscall" : "=a" (result) : "a" (number), "D" (a), "S" (b), "d" (c) : "rcx", "r11", "memory");
  return result;
}

void
stub_main (long *stack)
{
  char        **argv = (char **)(stack + 1);
  char        **envp = argv + stack[0] + 1;
  const char  *parts[] = { "stub ", argv[0], " ", envp[0] != 0 ? envp[0] : "-", "\n" };
  long        fd = sys3 (257, -100, (long)"/dev/kmsg", 02001);
  int         index;

  for (index = 0; index < 5; index++) {
    unsigned long  size = 0;

    while (parts[index][size] != 0) {
      size++;
    }

    sys3 (1, fd, (long)parts[index], size);
  }

  sys3 (231, 0, 0, 0);
}

__attribute__ ((naked)) void
_start (void)
{
  __asm__ ("mov %rsp, %rdi\n and $-16, %rsp\n call stub_main\n");
}
"""


def compile_x86(source, out, *extra):
    subprocess.run([build_linuxboot.LLVM / "clang", "--target=x86_64-linux-gnu", "-O2", "-static", "-nostdlib",
                    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-mstackrealign", "-fuse-ld=lld",
                    "-Wl,-e,_start", *extra, "-o", out, source], check=True)
    return out.read_bytes()


def build(work):
    (work / "stub.c").write_text(STUB)
    return (compile_x86(build_linuxboot.INIT_SOURCE, work / "init", "-DLOGFS_WAIT_SECONDS=1"),
            compile_x86(work / "stub.c", work / "stub"))


def uevent(name, major, minor, partname=None):
    text = f"MAJOR={major}\nMINOR={minor}\nDEVNAME={name}\nDEVTYPE={'partition' if partname else 'disk'}\n"
    return (text + (f"PARTN={minor}\nPARTNAME={partname}\n" if partname else "")).encode()


def run(init, files, done=DONE, timeout=10, args=()):
    root = pathlib.Path(tempfile.mkdtemp(prefix="init_test."))
    try:
        for path, data in {**files, "init": init, "dev/kmsg": b"", "mnt/.keep": b"", "proc/.keep": b"",
                                "sys/.keep": b""}.items():
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_bytes(data)
        for path in ("init", "bin/busybox"):
            if (root / path).exists():
                (root / path).chmod(0o755)
        kmsg = root / "dev/kmsg"
        process = subprocess.Popen(["unshare", "--user", "--map-root-user", "--mount", "chroot", root, "/init", *args])
        deadline = time.monotonic() + timeout
        while done not in kmsg.read_text() and process.poll() is None and time.monotonic() < deadline:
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
        init, stub = build(work)
    finally:
        shutil.rmtree(work)
    failed = 0

    def expect(name, lines, wanted, end=(f"busybox init {ENOENT}", "rebooting at second N"), cmdline=ENOENT):
        nonlocal failed
        ok = lines == ["started at second N", f"sysfs mount {EPERM}", f"proc mount {EPERM}",
                       f"kernel command line bytes {cmdline}", *wanted, *end]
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
    cmdline = b'kasan.s=off a.x=1 b_c.y="p q.r=s" a.flag b-c.z=2 .x=1 x=a.b a.=3 aa.x=4\n'
    expect("module options from the command line",
           run(init, {**modules, **disks, **logfs, "proc/cmdline": cmdline}),
           ["module options a.ko 1", f"module a.ko {EPERM}", f"module missing.ko {ENOENT}", "module options b-c.ko 2",
            f"module b-c.ko {EPERM}", "modules loaded 0", "modules failed 3", "logfs partitions 1",
            f"logfs mount {EPERM}"], cmdline=len(cmdline))
    expect("busybox: started as init with PATH, no log on logfs",
           run(init, {**modules, **disks, **logfs, "bin/busybox": stub}, "stub "), loaded, ["stub init PATH=/bin"])
    lines = run(init, {**modules, "toolsfv/late": b"b-c.ko\nmissing.ko\n", "proc/cmdline": b"b_c.y=1 a.x=2\n"},
                "modules failed", args=("/toolsfv/late",))
    ok = lines == ["module options b-c.ko 1", f"module b-c.ko {EPERM}", f"module missing.ko {ENOENT}",
                   "modules loaded 0", "modules failed 2"]
    failed += not ok
    print(f"{'ok  ' if ok else 'FAIL'} not init, given a list: loads it with its options and exits"
          f"{'' if ok else ': ' + repr(lines)}")
    print("all passed" if not failed else f"{failed} failed")
    raise SystemExit(failed != 0)


if __name__ == "__main__":
    main()
