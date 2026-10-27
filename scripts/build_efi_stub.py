#!/usr/bin/env python3
import argparse
import pathlib
import shutil
import subprocess
import tempfile

import build_busybox
import build_linuxboot as linuxboot
import build_stage1 as stage1

KERNEL_TREE = stage1.ROOT.parent / "opensource_drops/samsung_kernel"
EFI_ARGUMENTS = "efi=noruntime,novamap"
FAT_CAPACITY = 7795 * 4096
DISPLAY_MODULES = {"msm_drm"}
QSEE_MODULE = "user_qsee"


def kernel_make(tree, out, *targets):
    stage1.run("make", "-s", "-C", tree, f"O={out}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
               "CROSS_COMPILE=aarch64-linux-gnu-", *targets)


def kernel_modules(tree, out, work):
    kernel_make(tree, out, f"INSTALL_MOD_PATH={work}", "INSTALL_MOD_STRIP=1", "modules_install")
    root = work / "lib/modules" / (out / "include/config/kernel.release").read_text().strip()
    files = {linuxboot.MODULE_DIR + name: (root / name).read_bytes() for name in ("modules.dep", "modules.softdep")}
    files.update((linuxboot.MODULE_DIR + module.name, module.read_bytes()) for module in root.rglob("*.ko"))
    builtin = {linuxboot.canonical(name) for name in (root / "modules.builtin").read_text().split()}
    return files, builtin


def qsee_module(tree, out, source, work):
    module = work / QSEE_MODULE
    module.mkdir()
    for name in (f"{QSEE_MODULE}.c", "Makefile"):
        shutil.copy(source / name, module / name)
    kernel_make(tree, out, f"M={module}", "modules")
    return module / f"{QSEE_MODULE}.ko"


def main():
    parser = argparse.ArgumentParser(description="Build the files of the LINUXBOOT partition (the FAT filesystem "
                                                 "on sdd4) that LinuxBoot --efi-stub starts through the kernel's "
                                                 "EFI stub: Image.lzma, dtb, initrd and cmdline")
    parser.add_argument("--kernel-tree", type=pathlib.Path, default=KERNEL_TREE)
    parser.add_argument("--kernel-out", type=pathlib.Path, help="kernel build directory (default: TREE/out/galaxyxr)")
    parser.add_argument("--dtb", type=pathlib.Path, default=linuxboot.LINUX / "abl.dtb",
                        help="device tree captured from /sys/firmware/fdt")
    parser.add_argument("--vendor-ramdisk", type=pathlib.Path, default=linuxboot.LINUX / "vendor_ramdisk.bin",
                        help="the device's vendor_boot ramdisk: the kernel's builds of its modules are loaded")
    parser.add_argument("--recovery-modules", action="store_true",
                        help="load modules.load.recovery as recovery does (USB among them), not modules.load")
    parser.add_argument("--display", action="store_true",
                        help="also load msm_drm and the modules that need it; booted through the stub the panels "
                             "are off, without them they stay off")
    parser.add_argument("--busybox", type=pathlib.Path,
                        help="static aarch64 busybox: /init then starts busybox init with the USB network shell "
                             "and mounts vendor and vendor_dlkm")
    parser.add_argument("--qsee-source", type=pathlib.Path,
                        help=f"directory with {QSEE_MODULE}.c and its Makefile, built against this kernel: the "
                             "shell then unlocks and mounts /data read-only")
    parser.add_argument("--vbmeta", type=pathlib.Path, default=linuxboot.LINUX / "vbmeta.img",
                        help="the device's vbmeta partition, for the KeyMint version and patch levels")
    parser.add_argument("--ubuntu", nargs="?", const=linuxboot.UBUNTU_IMAGE, metavar="IMAGE",
                        help=f"boot this ext4 image on /data with systemd (default {linuxboot.UBUNTU_IMAGE}), "
                             "with this kernel's modules in /usr/lib/modules; /data is then read-write")
    parser.add_argument("--musl-cc", type=pathlib.Path,
                        help="aarch64 musl C compiler for map_super, panels_off and unlock_data (default: Bootlin's "
                             "toolchain, which build_busybox.py downloads into build/toolchain)")
    parser.add_argument("--output", type=pathlib.Path, default=linuxboot.LINUX / "efi_stub")
    parser.add_argument("--append", action="append", default=[], metavar="ARG", help="extra kernel argument")
    args = parser.parse_args()
    out = args.kernel_out or args.kernel_tree / "out/galaxyxr"
    if args.qsee_source and not args.busybox:
        raise SystemExit("--qsee-source needs --busybox")
    if args.ubuntu and not args.qsee_source:
        raise SystemExit("--ubuntu needs --qsee-source")

    _, stock = linuxboot.ramdisk_files(args.vendor_ramdisk)
    blocked = linuxboot.blocked_modules(stock)
    left_out = blocked if args.display else blocked | DISPLAY_MODULES
    load_list = "modules.load.recovery" if args.recovery_modules else "modules.load"
    wanted = stock[linuxboot.MODULE_DIR + load_list].decode().split()
    musl_cc = (args.musl_cc or build_busybox.musl_cc()) if args.busybox else None
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        files, builtin = kernel_modules(args.kernel_tree, out, work)
        known = {linuxboot.canonical(line.partition(":")[0])
                 for line in files[linuxboot.MODULE_DIR + "modules.dep"].decode().splitlines()}
        missing = [name for name in wanted if linuxboot.canonical(name) not in known | builtin]
        for name in {linuxboot.FIRST_STAGE, load_list}:
            files[linuxboot.MODULE_DIR + name] = "\n".join(
                module for module in stock[linuxboot.MODULE_DIR + name].decode().split()
                if linuxboot.canonical(module) in known).encode()
        if args.busybox:
            modules, late = linuxboot.module_stages(files, load_list, left_out)
        else:
            modules, late = linuxboot.module_order(files, load_list, left_out), []
        display = sorted(set(linuxboot.module_order(files, load_list, blocked)) - set(modules) - set(late))
        shell = linuxboot.shell_entries(work, args.busybox, musl_cc, blocked) if args.busybox else []
        if args.qsee_source:
            shell += linuxboot.data_entries(work, musl_cc,
                                            qsee_module(args.kernel_tree, out, args.qsee_source, work),
                                            args.vbmeta, args.ubuntu)
        shipped = modules + late
        if args.ubuntu:
            shipped = sorted(name.removeprefix(linuxboot.MODULE_DIR) for name in files if name.endswith(".ko") and
                             linuxboot.canonical(name) not in left_out)
            shell.append(("toolsfv/kernel_modules", 0o100644, b"", (0, 0)))
        initrd = linuxboot.cpio([*linuxboot.initrd_entries(linuxboot.build_init(work), modules, late), *shell,
                                 ("lib", 0o040755, b"", (0, 0)), ("lib/modules", 0o040755, b"", (0, 0)),
                                 *((linuxboot.MODULE_DIR + name, 0o100644, files[linuxboot.MODULE_DIR + name], (0, 0))
                                   for name in shipped)])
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
    print(f"{len(modules) + len(late)} modules from {load_list} ({len(late)} once /vendor is mounted, "
          f"{len(shipped)} in the initrd), initrd {len(initrd)} -> "
          f"{len(packed_initrd)}, kernel -> {len(kernel)}, {used} of {FAT_CAPACITY} bytes in {args.output}")
    if display:
        print(f"left out without --display: {' '.join(display)}")
    if missing:
        print(f"not built: {' '.join(missing)}")


if __name__ == "__main__":
    main()
