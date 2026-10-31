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

INIT_DIR = pathlib.Path(__file__).resolve().parent
ROOT = INIT_DIR.parent
LINUX = ROOT / "build/linux"
INIT_SOURCE = INIT_DIR / "init.c"
LLVM = pathlib.Path(os.environ.get("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/"))
LZMA_COMPRESS = ROOT / "tools/edk2/BaseTools/Source/C/bin/LzmaCompress"
KERNEL_TREE = ROOT.parent / "opensource_drops/samsung_kernel"
EFI_ARGUMENTS = "efi=noruntime,novamap"
FAT_CAPACITY = 57035 * 4096
QSEE_MODULE = "user_qsee"
QSEE_SOURCE = INIT_DIR / QSEE_MODULE
QSEE_BUILD = LINUX / QSEE_MODULE
LOG_BUF_LEN = "log_buf_len=4M"
DT_DIRS = ("vendor/qcom", "samsung/xrvst2")
DT_DIR = "dtbs"
VENDOR_OPTIONS = ["cgroup.memory=nokmem,nosocket", "printk.devkmsg=on", "firmware_class.path=/vendor/firmware_mnt/image"]
ABL_OPTIONS = ["console=null", "common_muic.muic_param_pmic_info=3", "pdic_notifier_module.pdic_param_lpcharge=0",
               "softdog.soft_margin=100", "softdog.soft_panic=1", "usb_notify_layer.usb_restrict=0",
               "sec_qc_user_reset.boot_recovery=0", "sec_debug.debug_level=0x4f4c", "sec_debug.enable=0",
               "sec_debug.enable_user=0", "sec_debug.force_upload=0x0", "sec_debug.dump_sink=0x0",
               "sec_debug.reboot_multicmd=0x1"]
MAX_COMMAND_LINE = 2048
LINUXBOOT_OPTIONS = 512
MAX_ID = 64
MODULE_DIR = "lib/modules/"
MODULE_LIST = "toolsfv/modules"
LATE_MODULE_LIST = "toolsfv/modules.late"
MODULE_LISTS = "Documentation/galaxyxr/samsung-build"
FIRST_STAGE = "modules.list.anorak"
BLOCKLIST = "modules.vendor_blocklist.anorak"
RC_MODULES = {"wlan"}
UBUNTU_IMAGE = "/data/local/tmp/new-world/default.ext4"


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def align(value, alignment):
    return -(-value // alignment) * alignment


def build_init(work):
    out = work / "init"
    run(LLVM / "clang", "--target=aarch64-linux-gnu", "-O2", "-static", "-no-pie", "-nostdlib",
               "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fuse-ld=lld", "-Wl,-e,_start",
               "-Wl,--build-id=none", "-o", out, INIT_SOURCE)
    run(LLVM / "llvm-strip", out)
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


def canonical(name):
    name = name.rsplit("/", 1)[-1]
    return (name[:-3] if name.endswith(".ko") else name).replace("-", "_")


def tree_lists(tree):
    try:
        first = (tree / MODULE_LISTS / FIRST_STAGE).read_text().split()
        blocklist = (tree / MODULE_LISTS / BLOCKLIST).read_text().splitlines()
    except OSError as error:
        raise SystemExit(f"{error.filename}: {error.strerror}, the kernel tree's module lists")
    return [canonical(name) for name in first], {
        canonical(words[1]) for words in map(str.split, blocklist) if words[:1] == ["blocklist"] and len(words) > 1}


def module_order(files, names, blocked):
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
                raise SystemExit(f"{name} is not in modules.dep")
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

    for name in names:
        load(name, True)
    missing = [name for name in order if MODULE_DIR + name not in files]
    if missing:
        raise SystemExit(f"modules_install left out {', '.join(missing)}")
    return order


def build_tool(work, cc, name, *sources):
    out = work / name
    run(cc, "-O2", "-static", "-Wall", "-Wextra", "-Werror", "-o", out, INIT_DIR / f"{name}.c",
               *(INIT_DIR / source for source in sources))
    run(LLVM / "llvm-strip", out)
    return out.read_bytes()


def stripped_module(work, module):
    out = work / module.name
    run(LLVM / "llvm-strip", "--strip-debug", "-o", out, module)
    return out.read_bytes()


def fdtget(path, node, name, kind="s"):
    result = subprocess.run(["fdtget", "-t", kind, path, node, name], capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else None


def device_trees(out):
    root = out / "arch/arm64/boot/dts"
    missing = [name for name in DT_DIRS if not (root / name).is_dir()]
    if missing:
        raise SystemExit(f"{root}: no {', '.join(missing)}")
    paths = sorted(path for name in DT_DIRS for path in (root / name).iterdir() if path.suffix in (".dtb", ".dtbo"))
    bases = [path for path in paths if path.suffix == ".dtb"]
    if not bases or len(bases) == len(paths) or len({path.name for path in paths}) != len(paths):
        raise SystemExit(f"{root}: {', '.join(DT_DIRS)} need a .dtb, a .dtbo and names that don't repeat")
    for path in paths:
        name = "qcom,msm-id" if path.suffix == ".dtb" else "qcom,board-id"
        if fdtget(path, "/", name, "x") is None:
            raise SystemExit(f"{path}: no {name}, LinuxBoot could not choose it")
    bootargs = {fdtget(path, "/chosen", "bootargs") or "" for path in bases}
    if len(bootargs) != 1:
        raise SystemExit(f"{root}: the device trees' bootargs differ")
    return {f"{DT_DIR}/{path.name}": path.read_bytes() for path in paths}, bootargs.pop().split()


def shell_entries(work, busybox, musl_cc):
    return [("bin", 0o040755, b"", (0, 0)), ("bin/busybox", 0o100755, busybox.read_bytes(), (0, 0)),
            ("etc", 0o040755, b"", (0, 0)), ("etc/inittab", 0o100644, (INIT_DIR / "inittab").read_bytes(), (0, 0)),
            ("toolsfv/rc", 0o100644, (INIT_DIR / "rc").read_bytes(), (0, 0)),
            ("bin/map_super", 0o100755, build_tool(work, musl_cc, "map_super", "dm.c"), (0, 0)),
            ("bin/panels_off", 0o100755, build_tool(work, musl_cc, "panels_off"), (0, 0))]


def data_entries(work, musl_cc, qsee_module):
    return [("bin/unlock_data", 0o100755, build_tool(work, musl_cc, "unlock_data", "dm.c"), (0, 0)),
            ("toolsfv/user_qsee.ko", 0o100644, stripped_module(work, qsee_module), (0, 0))]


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
    run(LZMA_COMPRESS, "-e", "-o", packed, image)
    data, original = packed.read_bytes(), image.read_bytes()
    if struct.unpack_from("<Q", data, 5)[0] != len(original) or lzma.decompress(data, lzma.FORMAT_ALONE) != original:
        raise SystemExit("LzmaCompress output does not round-trip")
    return data


def kernel_make(tree, out, *targets):
    run("make", "-s", "-C", tree, f"O={out}", "ARCH=arm64", "LLVM=1", "LLVM_IAS=1",
               "CROSS_COMPILE=aarch64-linux-gnu-", *targets)


def kernel_modules(tree, out, release, work):
    kernel_make(tree, out, f"INSTALL_MOD_PATH={work}", "INSTALL_MOD_STRIP=1", "modules_install")
    root = work / "lib/modules" / release
    files = {MODULE_DIR + name: (root / name).read_bytes() for name in ("modules.dep", "modules.softdep")}
    files.update((MODULE_DIR + module.name, module.read_bytes()) for module in root.rglob("*.ko"))
    builtin = {canonical(name) for name in (root / "modules.builtin").read_text().split()}
    return files, builtin, [canonical(name) for name in (root / "modules.order").read_text().split()]


def qsee_module(tree, out):
    QSEE_BUILD.mkdir(parents=True, exist_ok=True)
    for name in (f"{QSEE_MODULE}.c", "Kbuild"):
        shutil.copy2(QSEE_SOURCE / name, QSEE_BUILD)
    kernel_make(tree, out, f"M={QSEE_BUILD}", "modules")
    return QSEE_BUILD / f"{QSEE_MODULE}.ko"


def boot_entry(name, release, title, options):
    if len(f"{name}-{release}") >= MAX_ID:
        raise SystemExit(f"{name}-{release}: entry names and versions must stay under {MAX_ID} characters")
    lines = [("title", title), ("version", release), ("linux", f"/{release}/Image.lzma"),
             ("initrd", f"/{release}/initrd"), ("devicetree", f"/{release}/{DT_DIR}"),
             *(("options", " ".join(group)) for group in options if group)]
    command_line = " ".join(word for group in options for word in group)
    limit = MAX_COMMAND_LINE - 1 - LINUXBOOT_OPTIONS
    if len(command_line) > limit:
        raise SystemExit(f"{title}: the command line has {len(command_line)} characters, the limit is {limit}: "
                         f"LinuxBoot adds up to {LINUXBOOT_OPTIONS} within its {MAX_COMMAND_LINE - 1}")
    if command_line.count('"') % 2 != 0:
        raise SystemExit(f"{title}: the command line leaves a quote open, LinuxBoot would refuse it")
    return "".join(f"{key:<11}{value}\n" for key, value in lines).encode()


def main():
    parser = argparse.ArgumentParser(description="Build a tree for the LINUXBOOT partition (the FAT filesystem on "
                                                 "sde45): RELEASE/Image.lzma, initrd and dtbs of a galaxyxr_defconfig "
                                                 "kernel and Boot Loader Spec entries for them in loader/entries")
    parser.add_argument("--kernel-tree", type=pathlib.Path, default=KERNEL_TREE)
    parser.add_argument("--kernel-out", type=pathlib.Path, help="kernel build directory (default: TREE/out/galaxyxr)")
    parser.add_argument("--busybox", type=pathlib.Path,
                        help="static aarch64 busybox: /init then starts busybox init with the USB network shell "
                             "and mounts vendor; the entry is shell-RELEASE, without it log-RELEASE")
    parser.add_argument("--data", action="store_true",
                        help=f"add {QSEE_MODULE}.ko (built against this kernel in {QSEE_BUILD.relative_to(ROOT)}) "
                             "and unlock_data: the shell then unlocks and mounts /data read-only")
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
    if args.data and not args.busybox:
        raise SystemExit("--data needs --busybox")
    if args.rootimg and not args.data:
        raise SystemExit("--rootimg needs --data")
    if args.rootimg and any(char.isspace() or char == '"' for char in args.rootimg):
        raise SystemExit("--rootimg: the kernel command line can't carry spaces or quotes")

    release = (out / "include/config/kernel.release").read_text().strip()
    dtbs, bootargs = device_trees(out)
    options = [[arg for arg in bootargs if not arg.startswith("log_buf_len=")], VENDOR_OPTIONS, ABL_OPTIONS,
               [LOG_BUF_LEN, EFI_ARGUMENTS, *args.append]]
    first_stage, blocked = tree_lists(args.kernel_tree)
    musl_cc = (args.musl_cc or build_busybox.musl_cc()) if args.busybox else None
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        files, builtin, built = kernel_modules(args.kernel_tree, out, release, work)
        known = {canonical(line.partition(":")[0])
                 for line in files[MODULE_DIR + "modules.dep"].decode().splitlines()}
        missing = [name for name in first_stage if name not in known | builtin]
        modules = module_order(files, [name for name in first_stage if name in known], blocked)
        late = []
        if args.busybox:
            late = [name for name in module_order(files, [name for name in built if name not in RC_MODULES], blocked)
                    if name not in modules]
        shell = shell_entries(work, args.busybox, musl_cc) if args.busybox else []
        if args.data:
            shell += data_entries(work, musl_cc, qsee_module(args.kernel_tree, out))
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

    entries = {"shell": ("USB shell", options)} if args.busybox else {"log": ("Kernel log", options)}
    if args.rootimg:
        entries["ubuntu"] = ("Ubuntu", [*options, [f"toolsfv.rootimg={args.rootimg}"]])
    tree = {f"{release}/Image.lzma": kernel, f"{release}/initrd": packed_initrd,
            **{f"{release}/{name}": data for name, data in dtbs.items()},
            **{f"loader/entries/{name}-{release}.conf": boot_entry(name, release, *entry)
               for name, entry in entries.items()}}
    used = sum(align(len(data), 4096) for data in tree.values())
    if used > FAT_CAPACITY:
        raise SystemExit(f"{used} bytes do not fit the {FAT_CAPACITY} bytes of LINUXBOOT")
    for name in ("log", "shell", "ubuntu"):
        if name not in entries:
            (args.output / f"loader/entries/{name}-{release}.conf").unlink(missing_ok=True)
    for path in (args.output / release / DT_DIR).glob("*"):
        if f"{release}/{DT_DIR}/{path.name}" not in tree:
            path.unlink()
    for name, data in tree.items():
        (args.output / name).parent.mkdir(parents=True, exist_ok=True)
        (args.output / name).write_bytes(data)
    print(f"{len(modules) + len(late)} modules ({len(late)} once /vendor is mounted, "
          f"{len(shipped)} in the initrd), initrd {len(initrd)} -> {len(packed_initrd)}, kernel -> {len(kernel)}, "
          f"{used} of {FAT_CAPACITY} bytes; {', '.join(f'{name}-{release}' for name in entries)} in {args.output}")
    if missing:
        print(f"not built: {' '.join(missing)}")


if __name__ == "__main__":
    main()
