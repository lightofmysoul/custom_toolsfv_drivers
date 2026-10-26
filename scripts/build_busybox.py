#!/usr/bin/env python3
import argparse
import os
import pathlib
import re
import shutil
import subprocess

import build_stage1 as stage1

ROOT = stage1.ROOT
KEXEC = pathlib.Path("/mnt/more_data/sm-i610/kernel_kexec_project/busybox_and_stuff")
CONFIG = ROOT / "ToolsFvPkg/Payloads/LinuxBoot/Init/busybox.config"
LLVM = pathlib.Path(os.environ.get("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/"))


def make(src, *args, **kwargs):
    subprocess.run(["make", "-C", src, f"HOSTCC={LLVM / 'clang'}", *args], check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description="Build the small static aarch64 busybox of the LinuxBoot initrd")
    parser.add_argument("--source", type=pathlib.Path, default=KEXEC / "busybox", help="busybox git checkout")
    parser.add_argument("--cc", type=pathlib.Path, default=KEXEC / "aarch64-musl-clang",
                        help="aarch64 musl compiler wrapper")
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "build/busybox")
    args = parser.parse_args()

    src = args.out / "src"
    if not src.exists():
        stage1.run("git", "clone", "--quiet", "--shared", args.source, src)
    make(src, "allnoconfig", stdout=subprocess.DEVNULL)
    wanted = CONFIG.read_text().split()
    config = src / ".config"
    text = config.read_text()
    for line in wanted:
        name = line.split("=", 1)[0]
        text = re.sub(rf"^(# {name} is not set|{name}=.*)$", line, text, flags=re.M)
    config.write_text(text)
    make(src, "oldconfig", input=b"\n" * 4096, stdout=subprocess.DEVNULL)
    have = set(config.read_text().splitlines())
    missing = [line for line in wanted if line not in have]
    if missing:
        raise SystemExit(f"busybox oldconfig dropped {', '.join(missing)}")
    make(src, f"-j{os.cpu_count()}", f"CC={args.cc}", f"LD={LLVM / 'ld.lld'}", f"AR={LLVM / 'llvm-ar'}",
         f"STRIP={LLVM / 'llvm-strip'}", f"OBJCOPY={LLVM / 'llvm-objcopy'}", f"NM={LLVM / 'llvm-nm'}",
         stdout=subprocess.DEVNULL)
    shutil.copyfile(src / "busybox", args.out / "busybox")
    print(f"{args.out / 'busybox'}: {(args.out / 'busybox').stat().st_size} bytes")


if __name__ == "__main__":
    main()
