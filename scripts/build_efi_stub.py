#!/usr/bin/env python3
import argparse
import lzma
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile

import build_busybox
import build_stage1 as stage1

ROOT = stage1.ROOT
LINUX = ROOT / "build/linux"
INIT_DIR = ROOT / "ToolsFvPkg/Payloads/LinuxBoot/Init"
INIT_SOURCE = INIT_DIR / "init.c"
LLVM = pathlib.Path(os.environ.get("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/"))
KERNEL_TREE = ROOT.parent / "opensource_drops/samsung_kernel"
EFI_ARGUMENTS = "efi=noruntime,novamap"
FAT_CAPACITY = 57035 * 4096
QSEE_MODULE = "user_qsee"
AVB_HEADER_SIZE = 256
AVB_PROPERTY_TAG = 0
OS_VERSION = "com.android.build.system.os_version"
SYSTEM_PATCH = "com.android.build.system.security_patch"
VENDOR_PATCH = "com.android.build.vendor.security_patch"
INITRD_PROPERTIES = ("linux,initrd-start", "linux,initrd-end")
LOG_BUF_LEN = "log_buf_len=4M"
MAX_COMMAND_LINE = 2048
MAX_ID = 64
MODULE_DIR = "lib/modules/"
MODULE_LIST = "toolsfv/modules"
LATE_MODULE_LIST = "toolsfv/modules.late"
FIRST_STAGE = "modules.load"
UBUNTU_IMAGE = "/data/local/tmp/new-world/default.ext4"


def align(value, alignment):
    return -(-value // alignment) * alignment


def build_init(work):
    out = work / "init"
    stage1.run(LLVM / "clang", "--target=aarch64-linux-gnu", "-O2", "-static", "-no-pie", "-nostdlib",
               "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fuse-ld=lld", "-Wl,-e,_start",
               "-Wl,--build-id=none", "-o", out, INIT_SOURCE)
    stage1.run(LLVM / "llvm-strip", out)
    return out.read_bytes()


def cpio(entries):
    out = bytearray()
    for number, (name, mode, data, rdev) in enumerate([*entries, ("TRAILER!!!", 0, b"", (0, 0))], 1):
        encoded = name.encode() + b"\0"
        fields = (number, mode, 0, 0, 1, 0, len(data), 0, 0, *rdev, len(encoded), 0)
        out += b"070701" + b"".join(b"%08X" % field for field in fields) + encoded
        out += bytes(-len(out) % 4) + data
        out += bytes(-len(out) % 4)
    return bytes(out)


def cpio_files(data):
    files, offset = {}, 0
    while offset < len(data):
        if data[offset] == 0:
            offset += 1
            continue
        if data[offset:offset + 6] != b"070701":
            raise SystemExit(f"vendor ramdisk: bad cpio header at {offset:#x}")
        fields = [int(data[offset + 6 + 8 * index:offset + 14 + 8 * index], 16) for index in range(13)]
        size, name_size = fields[6], fields[11]
        name = data[offset + 110:offset + 109 + name_size].decode()
        start = align(offset + 110 + name_size, 4)
        if name != "TRAILER!!!":
            files[name] = data[start:start + size]
        offset = align(start + size, 4)
    return files


def canonical(name):
    name = name.rsplit("/", 1)[-1]
    return (name[:-3] if name.endswith(".ko") else name).replace("-", "_")


def blocked_modules(files):
    lines = files.get(MODULE_DIR + "modules.blocklist", b"").decode().splitlines()
    return {canonical(words[1]) for words in map(str.split, lines) if words[:1] == ["blocklist"] and len(words) > 1}


def module_order(files, load_list, blocked):
    paths, deps, softdeps = {}, {}, {}
    for line in files[MODULE_DIR + "modules.dep"].decode().splitlines():
        module, _, rest = line.partition(":")
        if module:
            paths[canonical(module)] = module.rsplit("/", 1)[-1]
            deps[canonical(module)] = [canonical(dep) for dep in rest.split()]
    for line in files.get(MODULE_DIR + "modules.softdep", b"").decode().splitlines():
        words, mode = line.split(), None
        for word in words[2:] if words[:1] == ["softdep"] else []:
            if word in ("pre:", "post:"):
                mode = word
            elif mode:
                softdeps.setdefault((canonical(words[1]), mode), []).append(canonical(word))

    order = []

    def load(name, strict):
        if name in blocked:
            return False
        if name not in paths:
            if strict:
                raise SystemExit(f"vendor ramdisk: {name} is not in modules.dep")
            return False
        if paths[name] in order:
            return True
        if not all([load(dep, True) for dep in reversed(deps[name])]):
            return False
        for dep in softdeps.get((name, "pre:"), []):
            load(dep, False)
        order.append(paths[name])
        for dep in softdeps.get((name, "post:"), []):
            load(dep, False)
        return True

    for name in files[MODULE_DIR + load_list].decode().split():
        load(canonical(name), True)
    missing = [name for name in order if MODULE_DIR + name not in files]
    if missing:
        raise SystemExit(f"vendor ramdisk: missing {', '.join(missing)}")
    return order


def module_stages(files, load_list, blocked):
    order = module_order(files, load_list, blocked)
    first = set(module_order(files, FIRST_STAGE, blocked))
    return [name for name in order if name in first], [name for name in order if name not in first]


def ramdisk_files(path):
    data = path.read_bytes()
    if data[:8] == b"VNDRBOOT":
        page_size, size = struct.unpack_from("<I", data, 12)[0], struct.unpack_from("<I", data, 24)[0]
        start = align(struct.unpack_from("<I", data, 2096)[0], page_size)
        if start + size > len(data):
            raise SystemExit(f"{path}: the vendor ramdisk ends past the end of the file")
        data = data[start:start + size]
    return data, cpio_files(subprocess.run(["lz4", "-dc"], input=data, capture_output=True, check=True).stdout)


def vbmeta_properties(path):
    vbmeta = path.read_bytes()
    if vbmeta[:4] != b"AVB0":
        raise SystemExit(f"{path}: not a vbmeta image")
    auth_size, aux_size = struct.unpack_from(">QQ", vbmeta, 12)
    descriptors_offset, descriptors_size = struct.unpack_from(">QQ", vbmeta, 96)
    aux = vbmeta[AVB_HEADER_SIZE + auth_size:AVB_HEADER_SIZE + auth_size + aux_size]
    offset, properties = descriptors_offset, {}
    while offset < descriptors_offset + descriptors_size:
        tag, size = struct.unpack_from(">QQ", aux, offset)
        if tag == AVB_PROPERTY_TAG:
            name_size, value_size = struct.unpack_from(">QQ", aux, offset + 16)
            name = aux[offset + 32:offset + 32 + name_size].decode()
            properties[name] = aux[offset + 33 + name_size:offset + 33 + name_size + value_size].decode()
        offset += 16 + size
    return properties


def date_parts(properties, name):
    try:
        year, month, day = (int(part) for part in properties[name].split("-"))
    except (KeyError, ValueError):
        raise SystemExit(f"vbmeta: no YYYY-MM-DD {name}")
    return year, month, day


def keymint_configuration(vbmeta_path):
    properties = vbmeta_properties(vbmeta_path)
    version = [int(part) for part in properties.get(OS_VERSION, "0").split(".")[:3]] + [0, 0]
    year, month, _ = date_parts(properties, SYSTEM_PATCH)
    vendor_year, vendor_month, vendor_day = date_parts(properties, VENDOR_PATCH)
    return (f"-v {version[0] * 10000 + version[1] * 100 + version[2]} -p {year * 100 + month} "
            f"-V {vendor_year * 10000 + vendor_month * 100 + vendor_day}\n").encode()


def build_tool(work, cc, name, *sources):
    out = work / name
    stage1.run(cc, "-O2", "-static", "-Wall", "-Wextra", "-Werror", "-o", out, INIT_DIR / f"{name}.c",
               *(INIT_DIR / source for source in sources))
    stage1.run(LLVM / "llvm-strip", out)
    return out.read_bytes()


def stripped_module(work, module):
    out = work / module.name
    stage1.run(LLVM / "llvm-strip", "--strip-debug", "-o", out, module)
    return out.read_bytes()


def abl_arguments(dtb):
    bootargs = subprocess.run(["fdtget", "-t", "s", dtb, "/chosen", "bootargs"], capture_output=True, text=True,
                              check=True).stdout.split()
    return [arg for arg in bootargs if arg != "bootconfig" and not arg.startswith("log_buf_len=")]


def shell_entries(work, busybox, musl_cc):
    return [("bin", 0o040755, b"", (0, 0)), ("bin/busybox", 0o100755, busybox.read_bytes(), (0, 0)),
            ("etc", 0o040755, b"", (0, 0)), ("etc/inittab", 0o100644, (INIT_DIR / "inittab").read_bytes(), (0, 0)),
            ("toolsfv/rc", 0o100644, (INIT_DIR / "rc").read_bytes(), (0, 0)),
            ("bin/map_super", 0o100755, build_tool(work, musl_cc, "map_super", "dm.c"), (0, 0)),
            ("bin/panels_off", 0o100755, build_tool(work, musl_cc, "panels_off"), (0, 0))]


def data_entries(work, musl_cc, qsee_module, vbmeta):
    return [("bin/unlock_data", 0o100755, build_tool(work, musl_cc, "unlock_data", "dm.c"), (0, 0)),
            ("toolsfv/user_qsee.ko", 0o100644, stripped_module(work, qsee_module), (0, 0)),
            ("toolsfv/keymint", 0o100644, keymint_configuration(vbmeta), (0, 0))]


def initrd_entries(init, modules, late):
    lists = [(MODULE_LIST, modules), *([(LATE_MODULE_LIST, late)] if late else [])]
    return [("dev", 0o040755, b"", (0, 0)), ("dev/console", 0o020600, b"", (5, 1)),
            ("dev/kmsg", 0o020644, b"", (1, 11)), ("dev/null", 0o020666, b"", (1, 3)),
            ("mnt", 0o040755, b"", (0, 0)), ("proc", 0o040755, b"", (0, 0)),
            ("sys", 0o040755, b"", (0, 0)), ("toolsfv", 0o040755, b"", (0, 0)),
            *((path, 0o100644, "".join(f"{name}\n" for name in names).encode(), (0, 0)) for path, names in lists),
            ("init", 0o100755, init, (0, 0))]


def compress(work, image):
    packed = work / "Image.lzma"
    stage1.run(stage1.BIN / "LzmaCompress", "-e", "-o", packed, image)
    data, original = packed.read_bytes(), image.read_bytes()
    if struct.unpack_from("<Q", data, 5)[0] != len(original) or lzma.decompress(data, lzma.FORMAT_ALONE) != original:
        raise SystemExit("LzmaCompress output does not round-trip")
    return data


def kernel_make(tree, out, *targets):
    stage1.run("make", "-s", "-C", tree, f"O={out}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
               "CROSS_COMPILE=aarch64-linux-gnu-", *targets)


def kernel_modules(tree, out, release, work):
    kernel_make(tree, out, f"INSTALL_MOD_PATH={work}", "INSTALL_MOD_STRIP=1", "modules_install")
    root = work / "lib/modules" / release
    files = {MODULE_DIR + name: (root / name).read_bytes() for name in ("modules.dep", "modules.softdep")}
    files.update((MODULE_DIR + module.name, module.read_bytes()) for module in root.rglob("*.ko"))
    builtin = {canonical(name) for name in (root / "modules.builtin").read_text().split()}
    return files, builtin


def qsee_module(tree, out, source, work):
    module = work / QSEE_MODULE
    module.mkdir()
    for name in (f"{QSEE_MODULE}.c", "Makefile"):
        shutil.copy(source / name, module / name)
    kernel_make(tree, out, f"M={module}", "modules")
    return module / f"{QSEE_MODULE}.ko"


def boot_entry(name, release, title, options):
    if len(f"{name}-{release}") >= MAX_ID:
        raise SystemExit(f"{name}-{release}: entry names and versions must stay under {MAX_ID} characters")
    lines = [("title", title), ("version", release), ("linux", f"/{release}/Image.lzma"),
             ("initrd", f"/{release}/initrd"), ("devicetree", f"/{release}/dtb"),
             *(("options", " ".join(group)) for group in options if group)]
    command_line = " ".join(word for group in options for word in group)
    if len(command_line) >= MAX_COMMAND_LINE:
        raise SystemExit(f"{title}: the command line has {len(command_line)} characters, the limit is "
                         f"{MAX_COMMAND_LINE - 1}")
    return "".join(f"{key:<11}{value}\n" for key, value in lines).encode()


def main():
    parser = argparse.ArgumentParser(description="Build a tree for the LINUXBOOT partition (the FAT filesystem on "
                                                 "sde45): RELEASE/Image.lzma, initrd and dtb of a galaxyxr_defconfig "
                                                 "kernel and Boot Loader Spec entries for them in loader/entries")
    parser.add_argument("--kernel-tree", type=pathlib.Path, default=KERNEL_TREE)
    parser.add_argument("--kernel-out", type=pathlib.Path, help="kernel build directory (default: TREE/out/galaxyxr)")
    parser.add_argument("--dtb", type=pathlib.Path, default=LINUX / "abl.dtb",
                        help="device tree captured from /sys/firmware/fdt")
    parser.add_argument("--vendor-ramdisk", type=pathlib.Path, default=LINUX / "vendor_ramdisk.bin",
                        help="the device's vendor_boot ramdisk: the kernel's builds of its modules are loaded")
    parser.add_argument("--recovery-modules", action="store_true",
                        help="load modules.load.recovery as recovery does (USB among them), not modules.load")
    parser.add_argument("--busybox", type=pathlib.Path,
                        help="static aarch64 busybox: /init then starts busybox init with the USB network shell "
                             "and mounts vendor; the entry is shell-RELEASE, without it log-RELEASE")
    parser.add_argument("--qsee-source", type=pathlib.Path,
                        help=f"directory with {QSEE_MODULE}.c and its Makefile, built against this kernel: the "
                             "shell then unlocks and mounts /data read-only")
    parser.add_argument("--vbmeta", type=pathlib.Path, default=LINUX / "vbmeta.img",
                        help="the device's vbmeta partition, for the KeyMint version and patch levels")
    parser.add_argument("--rootimg", nargs="?", const=UBUNTU_IMAGE, metavar="IMAGE",
                        help=f"also write the entry ubuntu-RELEASE, which boots this ext4 image on /data with "
                             f"systemd (toolsfv.rootimg=, default {UBUNTU_IMAGE}); the initrd then has all of "
                             "this kernel's modules for its /usr/lib/modules, and /data is read-write")
    parser.add_argument("--musl-cc", type=pathlib.Path,
                        help="aarch64 musl C compiler for map_super, panels_off and unlock_data (default: Bootlin's "
                             "toolchain, which build_busybox.py downloads into build/toolchain)")
    parser.add_argument("--output", type=pathlib.Path, default=LINUX / "LINUXBOOT",
                        help="the tree to copy onto LINUXBOOT (default build/linux/LINUXBOOT); entries of this "
                             "release that the build doesn't write are removed from it")
    parser.add_argument("--append", action="append", default=[], metavar="ARG", help="extra kernel argument")
    args = parser.parse_args()
    out = args.kernel_out or args.kernel_tree / "out/galaxyxr"
    if args.qsee_source and not args.busybox:
        raise SystemExit("--qsee-source needs --busybox")
    if args.rootimg and not args.qsee_source:
        raise SystemExit("--rootimg needs --qsee-source")
    if args.rootimg and any(char.isspace() or char == '"' for char in args.rootimg):
        raise SystemExit("--rootimg: the kernel command line can't carry spaces or quotes")

    release = (out / "include/config/kernel.release").read_text().strip()
    _, stock = ramdisk_files(args.vendor_ramdisk)
    blocked = blocked_modules(stock)
    load_list = "modules.load.recovery" if args.recovery_modules else "modules.load"
    wanted = stock[MODULE_DIR + load_list].decode().split()
    musl_cc = (args.musl_cc or build_busybox.musl_cc()) if args.busybox else None
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        files, builtin = kernel_modules(args.kernel_tree, out, release, work)
        known = {canonical(line.partition(":")[0])
                 for line in files[MODULE_DIR + "modules.dep"].decode().splitlines()}
        missing = [name for name in wanted if canonical(name) not in known | builtin]
        for name in {FIRST_STAGE, load_list}:
            files[MODULE_DIR + name] = "\n".join(
                module for module in stock[MODULE_DIR + name].decode().split()
                if canonical(module) in known).encode()
        if args.busybox:
            modules, late = module_stages(files, load_list, blocked)
        else:
            modules, late = module_order(files, load_list, blocked), []
        shell = shell_entries(work, args.busybox, musl_cc) if args.busybox else []
        if args.qsee_source:
            shell += data_entries(work, musl_cc, qsee_module(args.kernel_tree, out, args.qsee_source, work),
                                  args.vbmeta)
        shipped = modules + late
        if args.rootimg:
            shipped = sorted(name.removeprefix(MODULE_DIR) for name in files if name.endswith(".ko") and
                             canonical(name) not in blocked)
        initrd = cpio([*initrd_entries(build_init(work), modules, late), *shell,
                       ("lib", 0o040755, b"", (0, 0)), ("lib/modules", 0o040755, b"", (0, 0)),
                       *((MODULE_DIR + name, 0o100644, files[MODULE_DIR + name], (0, 0)) for name in shipped)])
        packed_initrd = subprocess.run(["zstd", "-19", "-q", "-c"], input=initrd, capture_output=True,
                                       check=True).stdout
        kernel = compress(work, out / "arch/arm64/boot/Image")
        dtb = work / "dtb"
        dtb.write_bytes(args.dtb.read_bytes())
        for name in INITRD_PROPERTIES:
            stage1.run("fdtput", "-d", dtb, "/chosen", name)
        options = [abl_arguments(dtb), [LOG_BUF_LEN, EFI_ARGUMENTS, *args.append]]
        dtb = dtb.read_bytes()

    entries = {"shell": ("USB shell", options)} if args.busybox else {"log": ("Kernel log", options)}
    if args.rootimg:
        entries["ubuntu"] = ("Ubuntu", [*options, [f"toolsfv.rootimg={args.rootimg}"]])
    tree = {f"{release}/Image.lzma": kernel, f"{release}/initrd": packed_initrd, f"{release}/dtb": dtb,
            **{f"loader/entries/{name}-{release}.conf": boot_entry(name, release, *entry)
               for name, entry in entries.items()}}
    used = sum(align(len(data), 4096) for data in tree.values())
    if used > FAT_CAPACITY:
        raise SystemExit(f"{used} bytes do not fit the {FAT_CAPACITY} bytes of LINUXBOOT")
    for name in ("log", "shell", "ubuntu"):
        if name not in entries:
            (args.output / f"loader/entries/{name}-{release}.conf").unlink(missing_ok=True)
    for name, data in tree.items():
        (args.output / name).parent.mkdir(parents=True, exist_ok=True)
        (args.output / name).write_bytes(data)
    print(f"{len(modules) + len(late)} modules from {load_list} ({len(late)} once /vendor is mounted, "
          f"{len(shipped)} in the initrd), initrd {len(initrd)} -> {len(packed_initrd)}, kernel -> {len(kernel)}, "
          f"{used} of {FAT_CAPACITY} bytes; {', '.join(f'{name}-{release}' for name in entries)} in {args.output}")
    if missing:
        print(f"not built: {' '.join(missing)}")


if __name__ == "__main__":
    main()
