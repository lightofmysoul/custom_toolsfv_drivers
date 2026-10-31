#!/usr/bin/env python3
import argparse
import hashlib
import os
import pathlib
import re
import shutil
import subprocess
import urllib.request

INIT_DIR = pathlib.Path(__file__).resolve().parent
ROOT = INIT_DIR.parent
DOWNLOADS = ROOT / "build/downloads"
TOOLCHAIN = ROOT / "build/toolchain"
TOOLCHAIN_URL = ("https://toolchains.bootlin.com/downloads/releases/toolchains/aarch64/tarballs/"
                 "aarch64--musl--stable-2026.08-1.tar.xz")
TOOLCHAIN_SHA256 = "b388c480a48e8e9f9b99e3d14e69219c4d61e5a2424a82faecb88a015b781a60"
BUSYBOX_URL = "https://busybox.net/downloads/busybox-1.38.0.tar.bz2"
BUSYBOX_SHA256 = "34f9ea6ff8636f2c9241153b9114eefa9e65674a45318ae1ef95bb5f31c53bb2"
CROSS = f"{TOOLCHAIN}/bin/aarch64-linux-"
CONFIG = INIT_DIR / "busybox.config"
LLVM = pathlib.Path(os.environ.get("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/"))


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def fetch(url, sha256):
    path = DOWNLOADS / url.rsplit("/", 1)[1]
    if not path.exists():
        DOWNLOADS.mkdir(parents=True, exist_ok=True)
        part = path.with_name(f"{path.name}.part")
        with urllib.request.urlopen(url) as response, part.open("wb") as out:
            shutil.copyfileobj(response, out)
        part.rename(path)
    digest = hashlib.sha256()
    with path.open("rb") as data:
        for block in iter(lambda: data.read(1 << 20), b""):
            digest.update(block)
    if digest.hexdigest() != sha256:
        raise SystemExit(f"{path}: SHA-256 {digest.hexdigest()}, expected {sha256}")
    return path


def musl_cc():
    gcc = pathlib.Path(f"{CROSS}gcc")
    if not gcc.exists():
        archive = fetch(TOOLCHAIN_URL, TOOLCHAIN_SHA256)
        shutil.rmtree(TOOLCHAIN, ignore_errors=True)
        TOOLCHAIN.mkdir(parents=True)
        run("tar", "-xf", archive, "-C", TOOLCHAIN, "--strip-components=1")
        subprocess.run([TOOLCHAIN / "relocate-sdk.sh"], check=True, stdout=subprocess.DEVNULL)
    return gcc


def make(src, *args, **kwargs):
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(int((src / "Makefile").stat().st_mtime)))
    subprocess.run(["make", "-C", src, f"HOSTCC={LLVM / 'clang'}", *args], check=True, env=env, **kwargs)


def main():
    parser = argparse.ArgumentParser(description="Build the small static aarch64 busybox of the LinuxBoot initrd from "
                                                 "the busybox release with Bootlin's aarch64 musl toolchain, both "
                                                 "downloaded into build/ once and checked against their SHA-256")
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "build/busybox")
    args = parser.parse_args()

    musl_cc()
    archive = fetch(BUSYBOX_URL, BUSYBOX_SHA256)
    src = args.out / archive.name.removesuffix(".tar.bz2")
    if not src.exists():
        args.out.mkdir(parents=True, exist_ok=True)
        run("tar", "-xf", archive, "-C", args.out)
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
    make(src, f"-j{os.cpu_count()}", f"CROSS_COMPILE={CROSS}", stdout=subprocess.DEVNULL)
    shutil.copyfile(src / "busybox", args.out / "busybox")
    print(f"{args.out / 'busybox'}: {(args.out / 'busybox').stat().st_size} bytes")


if __name__ == "__main__":
    main()
