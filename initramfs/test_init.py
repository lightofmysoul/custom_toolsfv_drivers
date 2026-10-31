#!/usr/bin/env python3
import ast
import os
import pathlib
import re
import shutil
import subprocess
import tempfile
import time

import build_xrboot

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
    subprocess.run([build_xrboot.LLVM / "clang", "--target=x86_64-linux-gnu", "-O2", "-static", "-nostdlib",
                    "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-mstackrealign", "-fuse-ld=lld",
                    "-Wl,-e,_start", *extra, "-o", out, source], check=True)
    return out.read_bytes()


def build(work):
    (work / "stub.c").write_text(STUB)
    return (compile_x86(build_xrboot.INIT_SOURCE, work / "init", "-DLOGFS_WAIT_SECONDS=1"),
            compile_x86(work / "stub.c", work / "stub"))


def uevent(name, major, minor, partname=None):
    text = f"MAJOR={major}\nMINOR={minor}\nDEVNAME={name}\nDEVTYPE={'partition' if partname else 'disk'}\n"
    return (text + (f"PARTN={minor}\nPARTNAME={partname}\n" if partname else "")).encode()


def run(init, files, done=DONE, timeout=10, args=(), trace=None):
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
        command = ["unshare", "--user", "--map-root-user", "--mount", "chroot", root, "/init", *args]
        if trace:
            command = ["strace", "-f", "-qq", "-s", "4096", "-e", "trace=finit_module", "-e", "signal=none", "-o", trace,
                       *command]
        process = subprocess.Popen(command, start_new_session=True)
        deadline = time.monotonic() + timeout
        while done not in kmsg.read_text() and process.poll() is None and time.monotonic() < deadline:
            time.sleep(0.05)
        os.killpg(process.pid, 9)
        process.wait()
        lines = [line.removeprefix("<2>toolsfv init: ") for line in kmsg.read_text().splitlines()]
        return [re.sub(r"(at second) \d+$", r"\1 N", line) for line in lines]
    finally:
        shutil.rmtree(root)


def traced_options(init, files, cmdline):
    work = pathlib.Path(tempfile.mkdtemp(prefix="init_trace."))
    try:
        run(init, {**files, "proc/cmdline": cmdline}, "modules failed", args=("/toolsfv/modules",), trace=work / "trace")
        calls = re.findall(r'finit_module\(\d+, ("(?:[^"\\]|\\.)*"), 0\)', (work / "trace").read_text())
        return [ast.literal_eval(call) for call in calls]
    finally:
        shutil.rmtree(work)


def option(init, cmdline, name):
    root = pathlib.Path(tempfile.mkdtemp(prefix="init_option."))
    try:
        for path, data in {"init": init, "dev/kmsg": b"", "proc/cmdline": cmdline}.items():
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_bytes(data)
        (root / "init").chmod(0o755)
        result = subprocess.run(["unshare", "--user", "--map-root-user", "--mount", "chroot", root, "/init",
                                 "--option", name], capture_output=True, timeout=10)
        return result.returncode, result.stdout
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
           ["module options a.ko 2", f"module a.ko {EPERM}", f"module missing.ko {ENOENT}", "module options b-c.ko 2",
            f"module b-c.ko {EPERM}", "modules loaded 0", "modules failed 3", "logfs partitions 1",
            f"logfs mount {EPERM}"], cmdline=len(cmdline))
    for name, cmdline, wanted in (
            ("as the kernel parses them", b'kasan.s=off a.x=1 b_c.y="p q.r=s" a.flag b-c.z=2 .x=1 x=a.b a.=3 aa.x=4 '
             b'"a.q=r s" "b_c.w=1" a."k=1" a.k"=1" "--" a.after=1\n', ["x=1 flag \"q=r s\"", 'y="p q.r=s" z=2 "w=1"']),
            ("up to --", b"a.x=1 -- a.y=2 b_c.z=3\n", ["x=1", ""]),
            ("without a module's --", b'a.x=1 a.-- a.y=2 "b_c.--" b_c.--=v b_c.z=3\n', ["x=1 y=2", "--=v z=3"]),
            ("an unterminated quote at the end", b'a.x=1\tb_c.y=2 "b_c.z=p q\n', ["x=1", 'y=2 "z=p q'])):
        options = traced_options(init, modules, cmdline)
        failed += options != wanted
        print(f"{'ok  ' if options == wanted else 'FAIL'} module options {name}{'' if options == wanted else ': ' + repr(options)}")
    name = "rd.galaxyxr.keymint"
    for cmdline, wanted in (
            (b"a=1 rd.galaxyxr.keymint=1,2,3 b\n", (0, b"1,2,3\n")),
            (b'"rd.galaxyxr.keymint=1,2,3"\n', (0, b"1,2,3\n")),
            (b'rd.galaxyxr.keymint="1,2 3"\n', (0, b"1,2 3\n")),
            (b"rd.galaxyxr.keymint=4,5,6 -- rd.galaxyxr.keymint=1,2,3\n", (0, b"4,5,6\n")),
            (b'rd.galaxyxr.keymint=1 x="rd.galaxyxr.keymint=9" rd.galaxyxr.keymint=2\n', (0, b"2\n")),
            (b'"--" rd.galaxyxr.keymint=1\n', (1, b"")),
            (b"a=1\trd.galaxyxr.keymint=7", (0, b"7\n")),
            (b"rd.galaxyxr.keymint rd.galaxyxr.keymintx=1 rd.galaxyxr.keymin=2\n", (0, b"\n")),
            (b"rd.galaxyxr.keymintx=1 rd.galaxyxr.keymin=2\n", (1, b"")),
            (b'rd.galaxyxr.keymint="\n', (0, b"\n")),
            (b'"rd.galaxyxr.keymint="\n', (0, b"\n")),
            (b'rd.galaxyxr.keymint="a\n', (0, b"a\n"))):
        result = option(init, cmdline, name)
        failed += result != wanted
        print(f"{'ok  ' if result == wanted else 'FAIL'} --option {name} in {cmdline!r}"
              f"{'' if result == wanted else ': ' + repr(result)}")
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
