#!/usr/bin/env python3
import argparse
import pathlib
import subprocess
import tempfile

import build_linuxboot as linuxboot
import build_stage1 as stage1

KERNEL_TREE = stage1.ROOT.parent / "opensource_drops/samsung_kernel"
EFI_ARGUMENTS = "efi=noruntime,novamap"
FAT_CAPACITY = 7795 * 4096


def kernel_modules(tree, out, work):
    stage1.run("make", "-s", "-C", tree, f"O={out}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
               "CROSS_COMPILE=aarch64-linux-gnu-", f"INSTALL_MOD_PATH={work}", "INSTALL_MOD_STRIP=1",
               "modules_install")
    root = work / "lib/modules" / (out / "include/config/kernel.release").read_text().strip()
    files = {linuxboot.MODULE_DIR + name: (root / name).read_bytes() for name in ("modules.dep", "modules.softdep")}
    files.update((linuxboot.MODULE_DIR + module.name, module.read_bytes()) for module in root.rglob("*.ko"))
    builtin = {linuxboot.canonical(name) for name in (root / "modules.builtin").read_text().split()}
    return files, builtin


def main():
    parser = argparse.ArgumentParser(description="Build the files of the LINUXBOOT partition (the FAT filesystem "
                                                 "on sdd4) that LinuxBoot --efi-stub starts through the kernel's "
                                                 "EFI stub: Image.lzma, dtb, initrd and cmdline")
    parser.add_argument("--kernel-tree", type=pathlib.Path, default=KERNEL_TREE)
    parser.add_argument("--kernel-out", type=pathlib.Path, help="kernel build directory (default: TREE/out/galaxyxr)")
    parser.add_argument("--dtb", type=pathlib.Path, default=linuxboot.LINUX / "abl.dtb",
                        help="device tree captured from /sys/firmware/fdt")
    parser.add_argument("--vendor-ramdisk", type=pathlib.Path, default=linuxboot.LINUX / "vendor_ramdisk.bin",
                        help="the device's vendor_boot ramdisk: its first stage module list is loaded")
    parser.add_argument("--output", type=pathlib.Path, default=linuxboot.LINUX / "efi_stub")
    parser.add_argument("--append", action="append", default=[], metavar="ARG", help="extra kernel argument")
    args = parser.parse_args()
    out = args.kernel_out or args.kernel_tree / "out/galaxyxr"

    _, stock = linuxboot.ramdisk_files(args.vendor_ramdisk)
    blocked = linuxboot.blocked_modules(stock)
    wanted = stock[linuxboot.MODULE_DIR + "modules.load"].decode().split()
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        files, builtin = kernel_modules(args.kernel_tree, out, work)
        known = {linuxboot.canonical(line.partition(":")[0])
                 for line in files[linuxboot.MODULE_DIR + "modules.dep"].decode().splitlines()}
        missing = [name for name in wanted if linuxboot.canonical(name) not in known | builtin]
        files[linuxboot.MODULE_DIR + "modules.load"] = "\n".join(
            name for name in wanted if linuxboot.canonical(name) in known).encode()
        modules = linuxboot.module_order(files, "modules.load", blocked)
        initrd = linuxboot.cpio([*linuxboot.initrd_entries(linuxboot.build_init(work), modules),
                                 ("lib", 0o040755, b"", (0, 0)), ("lib/modules", 0o040755, b"", (0, 0)),
                                 *((linuxboot.MODULE_DIR + name, 0o100644, files[linuxboot.MODULE_DIR + name], (0, 0))
                                   for name in modules)])
        packed_initrd = subprocess.run(["zstd", "-19", "-q", "-c"], input=initrd, capture_output=True,
                                       check=True).stdout
        kernel = linuxboot.compress(work, (out / "arch/arm64/boot/Image").read_bytes())
        dtb = work / "dtb"
        dtb.write_bytes(args.dtb.read_bytes())
        for name in linuxboot.INITRD_PROPERTIES:
            stage1.run("fdtput", "-d", dtb, "/chosen", name)
        cmdline = linuxboot.kernel_arguments(dtb, [EFI_ARGUMENTS, *args.append])
        files = {"Image.lzma": kernel, "dtb": dtb.read_bytes(), "initrd": packed_initrd,
                 "cmdline": f"{cmdline}\n".encode()}

    used = sum(linuxboot.align(len(data), 4096) for data in files.values())
    if used > FAT_CAPACITY:
        raise SystemExit(f"{used} bytes do not fit the {FAT_CAPACITY} bytes of LINUXBOOT")
    args.output.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (args.output / name).write_bytes(data)
    print(f"{len(modules)} modules, initrd {len(initrd)} -> {len(packed_initrd)}, kernel -> {len(kernel)}, "
          f"{used} of {FAT_CAPACITY} bytes in {args.output}")
    if missing:
        print(f"not built: {' '.join(missing)}")


if __name__ == "__main__":
    main()
