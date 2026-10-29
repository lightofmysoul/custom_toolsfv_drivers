#!/usr/bin/env python3
import argparse
import hashlib
import lzma
import os
import pathlib
import struct
import subprocess
import tempfile
import zlib

import build_busybox
import build_launcher
import build_stage1 as stage1
import tefi

ROOT = stage1.ROOT
LINUX = ROOT / "build/linux"
PAYLOAD_EFI = build_launcher.EDK2_OUT / "LinuxBootPayload.efi"
INIT_DIR = ROOT / "ToolsFvPkg/Payloads/LinuxBoot/Init"
INIT_SOURCE = INIT_DIR / "init.c"
LLVM = pathlib.Path(os.environ.get("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/"))

BUNDLE_HEADER = struct.Struct("<4s12I32s32s32s")
BUNDLE_MAGIC = b"TFLB"
BUNDLE_VERSION = 5
BUNDLE_FLAG_EFI_STUB = 1
BUNDLE_FLAG_LOG = 2
AVB_HEADER_SIZE = 256
AVB_PROPERTY_TAG = 0
SECURITY_PATCH = "com.android.build.boot.security_patch"
OS_VERSION = "com.android.build.system.os_version"
SYSTEM_PATCH = "com.android.build.system.security_patch"
VENDOR_PATCH = "com.android.build.vendor.security_patch"
SECTION_NAME = b".bundle"
SECTION_FLAGS = 0x40000040
FDT_MAGIC = 0xD00DFEED
FDT_BEGIN_NODE, FDT_END_NODE, FDT_PROP, FDT_NOP, FDT_END = 1, 2, 3, 4, 9
INITRD_PROPERTIES = ("linux,initrd-start", "linux,initrd-end")
UH_GUEST_REGION = "/reserved-memory/uh_guest_region"
LOG_BUF_LEN = "log_buf_len=4M"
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


def vendor_ramdisk(path, load_list, late):
    data, files = ramdisk_files(path)
    blocked = blocked_modules(files)
    if late:
        return data, *module_stages(files, load_list, blocked), blocked
    return data, module_order(files, load_list, blocked), [], blocked


def vbmeta_contents(path):
    vbmeta = path.read_bytes()
    if vbmeta[:4] != b"AVB0":
        raise SystemExit(f"{path}: not a vbmeta image")
    auth_size, aux_size = struct.unpack_from(">QQ", vbmeta, 12)
    key_offset, key_size = struct.unpack_from(">QQ", vbmeta, 64)
    descriptors_offset, descriptors_size = struct.unpack_from(">QQ", vbmeta, 96)
    aux = vbmeta[AVB_HEADER_SIZE + auth_size:AVB_HEADER_SIZE + auth_size + aux_size]
    key = aux[key_offset:key_offset + key_size]
    offset, properties = descriptors_offset, {}
    while offset < descriptors_offset + descriptors_size:
        tag, size = struct.unpack_from(">QQ", aux, offset)
        if tag == AVB_PROPERTY_TAG:
            name_size, value_size = struct.unpack_from(">QQ", aux, offset + 16)
            name = aux[offset + 32:offset + 32 + name_size].decode()
            properties[name] = aux[offset + 33 + name_size:offset + 33 + name_size + value_size].decode()
        offset += 16 + size
    if len(key) != key_size or not key:
        raise SystemExit(f"{path}: no public key")
    return key, properties


def date_parts(properties, name):
    try:
        year, month, day = (int(part) for part in properties[name].split("-"))
    except (KeyError, ValueError):
        raise SystemExit(f"vbmeta: no YYYY-MM-DD {name}")
    return year, month, day


def keymaster_root(vbmeta_path, digest_path):
    key, properties = vbmeta_contents(vbmeta_path)
    year, month, day = date_parts(properties, SECURITY_PATCH)
    vbh = bytes.fromhex(digest_path.read_text().strip())
    if len(vbh) != 32:
        raise SystemExit(f"{digest_path}: not a 32-byte digest")
    patch = (16 * year - 32000) | (day << 11) | month
    return patch, hashlib.sha256(key + b"\0").digest(), hashlib.sha256(key).digest(), vbh


def keymint_configuration(vbmeta_path):
    _, properties = vbmeta_contents(vbmeta_path)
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


def fdt_properties(dtb):
    magic, total, struct_offset, strings_offset = struct.unpack_from(">4I", dtb)
    if magic != FDT_MAGIC or total != len(dtb):
        raise SystemExit("device tree: bad header")
    path, offset, found = [], struct_offset, {}
    while True:
        token, = struct.unpack_from(">I", dtb, offset)
        offset += 4
        if token == FDT_BEGIN_NODE:
            end = dtb.index(b"\0", offset)
            path.append(dtb[offset:end].decode())
            offset = align(end + 1, 4)
        elif token == FDT_END_NODE:
            path.pop()
        elif token == FDT_PROP:
            length, name_offset = struct.unpack_from(">2I", dtb, offset)
            start = strings_offset + name_offset
            name = dtb[start:dtb.index(b"\0", start)].decode()
            found["/".join(path) or "/", name] = offset + 8, length
            offset = align(offset + 8 + length, 4)
        elif token == FDT_END:
            return found
        elif token != FDT_NOP:
            raise SystemExit(f"device tree: bad token {token} at {offset - 4:#x}")


def kernel_arguments(dtb, append):
    bootargs = subprocess.run(["fdtget", "-t", "s", dtb, "/chosen", "bootargs"], capture_output=True, text=True,
                              check=True).stdout.split()
    bootargs = [arg for arg in bootargs if arg != "bootconfig" and not arg.startswith("log_buf_len=")]
    return " ".join([*bootargs, LOG_BUF_LEN, *append])


def shell_entries(work, busybox, musl_cc, blocked):
    return [("bin", 0o040755, b"", (0, 0)), ("bin/busybox", 0o100755, busybox.read_bytes(), (0, 0)),
            ("etc", 0o040755, b"", (0, 0)), ("etc/inittab", 0o100644, (INIT_DIR / "inittab").read_bytes(), (0, 0)),
            ("toolsfv/rc", 0o100644, (INIT_DIR / "rc").read_bytes(), (0, 0)),
            ("bin/map_super", 0o100755, build_tool(work, musl_cc, "map_super", "dm.c"), (0, 0)),
            ("bin/panels_off", 0o100755, build_tool(work, musl_cc, "panels_off"), (0, 0)),
            ("toolsfv/blocklist", 0o100644, "".join(f"{name}\n" for name in sorted(blocked)).encode(), (0, 0))]


def data_entries(work, musl_cc, qsee_module, vbmeta, ubuntu):
    entries = [("bin/unlock_data", 0o100755, build_tool(work, musl_cc, "unlock_data", "dm.c"), (0, 0)),
               ("toolsfv/user_qsee.ko", 0o100644, stripped_module(work, qsee_module), (0, 0)),
               ("toolsfv/keymint", 0o100644, keymint_configuration(vbmeta), (0, 0))]
    if ubuntu:
        entries.append(("toolsfv/ubuntu", 0o100644, f"{ubuntu}\n".encode(), (0, 0)))
    return entries


def initrd_entries(init, modules, late):
    lists = [(MODULE_LIST, modules), *([(LATE_MODULE_LIST, late)] if late else [])]
    return [("dev", 0o040755, b"", (0, 0)), ("dev/console", 0o020600, b"", (5, 1)),
            ("dev/kmsg", 0o020644, b"", (1, 11)), ("dev/null", 0o020666, b"", (1, 3)),
            ("mnt", 0o040755, b"", (0, 0)), ("proc", 0o040755, b"", (0, 0)),
            ("sys", 0o040755, b"", (0, 0)), ("toolsfv", 0o040755, b"", (0, 0)),
            *((path, 0o100644, "".join(f"{name}\n" for name in names).encode(), (0, 0)) for path, names in lists),
            ("init", 0o100755, init, (0, 0))]


def prepare_dtb(source, work, append):
    dtb = work / "linux.dtb"
    dtb.write_bytes(source.read_bytes())
    stage1.run("fdtput", "-t", "s", dtb, "/chosen", "bootargs", kernel_arguments(dtb, append))
    for name in INITRD_PROPERTIES:
        stage1.run("fdtput", "-t", "x", dtb, "/chosen", name, "0", "0")
    data = dtb.read_bytes()
    properties = fdt_properties(data)
    offsets = []
    for name in INITRD_PROPERTIES:
        offset, length = properties["/chosen", name]
        if length != 8:
            raise SystemExit(f"device tree: /chosen/{name} is {length} bytes")
        offsets.append(offset)
    offset, length = properties.get((UH_GUEST_REGION, "reg"), (0, 0))
    if length != 16:
        raise SystemExit(f"device tree: {UH_GUEST_REGION}/reg is {length} bytes")
    offsets.append(offset)
    return data, offsets


def make_bundle(flags, dtb, initrd, offsets, vendor, keymaster):
    dtb_offset = align(BUNDLE_HEADER.size, 8)
    initrd_offset = align(dtb_offset + len(dtb), 8)
    header = BUNDLE_HEADER.pack(BUNDLE_MAGIC, BUNDLE_VERSION, flags, dtb_offset, len(dtb), initrd_offset, len(initrd),
                                *offsets, len(vendor), zlib.crc32(vendor), *keymaster)
    return header.ljust(dtb_offset, b"\0") + dtb.ljust(initrd_offset - dtb_offset, b"\0") + initrd


def compress(work, bundle):
    source, packed = work / "bundle.bin", work / "bundle.lzma"
    source.write_bytes(bundle)
    stage1.run(stage1.BIN / "LzmaCompress", "-e", "-o", packed, source)
    data = packed.read_bytes()
    if struct.unpack_from("<Q", data, 5)[0] != len(bundle) or lzma.decompress(data, lzma.FORMAT_ALONE) != bundle:
        raise SystemExit("LzmaCompress output does not round-trip")
    return data


def add_section(image, name, data):
    image = bytearray(image)
    pe, = struct.unpack_from("<I", image, 0x3C)
    count, = struct.unpack_from("<H", image, pe + 6)
    optional_size, = struct.unpack_from("<H", image, pe + 20)
    optional = pe + 24
    section_alignment, file_alignment = struct.unpack_from("<2I", image, optional + 32)
    headers, = struct.unpack_from("<I", image, optional + 60)
    table = optional + optional_size
    slot = table + 40 * count
    if slot + 40 > headers or any(image[slot:slot + 40]):
        raise SystemExit("no room for another section header")
    sections = [struct.unpack_from("<8s4I", image, table + 40 * index) for index in range(count)]
    virtual = align(max(address + max(size, raw_size) for _, size, address, raw_size, _ in sections), section_alignment)
    raw = align(max(len(image), *(pointer + raw_size for *_, raw_size, pointer in sections)), file_alignment)
    raw_size = align(len(data), file_alignment)
    image[slot:slot + 40] = struct.pack("<8s6I2HI", name, len(data), virtual, raw_size, raw, 0, 0, 0, 0, SECTION_FLAGS)
    struct.pack_into("<H", image, pe + 6, count + 1)
    struct.pack_into("<I", image, optional + 8, struct.unpack_from("<I", image, optional + 8)[0] + raw_size)
    struct.pack_into("<I", image, optional + 56, align(virtual + len(data), section_alignment))
    struct.pack_into("<I", image, optional + 64, 0)
    return bytes(image.ljust(raw, b"\0") + data.ljust(raw_size, b"\0"))


def main():
    parser = argparse.ArgumentParser(description="Build the LinuxBoot payload: the stock kernel from the boot "
                                                 "partition, a captured device tree, our init and the vendor_boot "
                                                 "ramdisk with its first stage modules; or with --efi-stub the kernel "
                                                 "on the LINUXBOOT partition")
    parser.add_argument("--dtb", type=pathlib.Path, default=LINUX / "abl.dtb",
                        help="device tree captured from /sys/firmware/fdt")
    parser.add_argument("--vendor-ramdisk", type=pathlib.Path, default=LINUX / "vendor_ramdisk.bin",
                        help="the device's vendor_boot partition or just its ramdisk; the payload refuses any other")
    parser.add_argument("--vbmeta", type=pathlib.Path, default=LINUX / "vbmeta.img",
                        help="the device's vbmeta partition, for the keymaster root of trust")
    parser.add_argument("--vbmeta-digest", type=pathlib.Path, default=LINUX / "vbmeta.digest",
                        help="androidboot.vbmeta.digest from the device's /proc/bootconfig")
    parser.add_argument("--recovery-modules", action="store_true",
                        help="load modules.load.recovery as recovery does (USB among them), not modules.load")
    parser.add_argument("--busybox", type=pathlib.Path,
                        help="static aarch64 busybox: /init then starts busybox init with a USB network shell "
                             "and mounts vendor and vendor_dlkm")
    parser.add_argument("--qsee-module", type=pathlib.Path,
                        help="user_qsee.ko (../dev/qsee_cli): the shell then unlocks and mounts /data read-only")
    parser.add_argument("--ubuntu", nargs="?", const=UBUNTU_IMAGE, metavar="IMAGE",
                        help=f"boot this ext4 image on /data with systemd (default {UBUNTU_IMAGE}); "
                             "/data is then read-write")
    parser.add_argument("--musl-cc", type=pathlib.Path,
                        help="aarch64 musl C compiler for map_super, panels_off and unlock_data (default: Bootlin's "
                             "toolchain, which build_busybox.py downloads into build/toolchain)")
    parser.add_argument("--efi-stub", action="store_true",
                        help="boot Image or Image.lzma, dtb, initrd and cmdline from the LINUXBOOT partition (the FAT "
                             "filesystem on sde45, see build_efi_stub.py) through the kernel's EFI stub instead of the "
                             "stock kernel from boot")
    parser.add_argument("--log", action="store_true",
                        help="copy the payload's console output to logfs:\\linuxboot.log, with --efi-stub also the EFI "
                             "stub's messages and the UEFI memory map; delete the file after reading it")
    parser.add_argument("--output", type=pathlib.Path,
                        help="default build/linux/LinuxBootPayload.efi, with --efi-stub LinuxBootEfiStub.efi")
    parser.add_argument("--append", action="append", default=[], metavar="ARG", help="extra kernel argument")
    args = parser.parse_args()
    if args.efi_stub and (args.busybox or args.append or args.recovery_modules):
        raise SystemExit("--efi-stub boots the initrd and cmdline from LINUXBOOT; --recovery-modules, --busybox and "
                         "--append are for the stock kernel")
    output = args.output or LINUX / ("LinuxBootEfiStub.efi" if args.efi_stub else "LinuxBootPayload.efi")
    flags = (BUNDLE_FLAG_EFI_STUB if args.efi_stub else 0) | (BUNDLE_FLAG_LOG if args.log else 0)

    load_list = "modules.load.recovery" if args.recovery_modules else "modules.load"
    vendor, modules, late, blocked = vendor_ramdisk(args.vendor_ramdisk, load_list, args.busybox)
    keymaster = keymaster_root(args.vbmeta, args.vbmeta_digest)
    if args.qsee_module and not args.busybox:
        raise SystemExit("--qsee-module needs --busybox")
    if args.ubuntu and not args.qsee_module:
        raise SystemExit("--ubuntu needs --qsee-module")
    build_launcher.build_edk2()
    musl_cc = (args.musl_cc or build_busybox.musl_cc()) if args.busybox else None
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        init = build_init(work)
        shell = shell_entries(work, args.busybox, musl_cc, blocked) if args.busybox else []
        if args.qsee_module:
            shell += data_entries(work, musl_cc, args.qsee_module, args.vbmeta, args.ubuntu)
        initrd = cpio([*initrd_entries(init, modules, late), *shell])
        dtb, offsets = prepare_dtb(args.dtb, work, args.append)
        bundle = make_bundle(flags, dtb, initrd, offsets, vendor, keymaster)
        packed = compress(work, bundle)
    image = add_section(PAYLOAD_EFI.read_bytes(), SECTION_NAME, packed)
    kind = tefi.check_payload(image)
    output.write_bytes(image)
    print(f"init {len(init)}, initrd {len(initrd)}, dtb {len(dtb)}, bundle {len(bundle)} -> {len(packed)} bytes, "
          f"{len(modules) + len(late)} modules from {load_list} ({len(late)} once /vendor is mounted), "
          f"vendor ramdisk {len(vendor)} bytes crc32 {zlib.crc32(vendor):#010x}, "
          f"security patch {keymaster[0]:#x}, {'EFI stub kernel from LINUXBOOT' if args.efi_stub else 'stock kernel'}"
          f"{', log to logfs' if args.log else ''}")
    print(tefi.describe_file(str(output), image) + f", {kind}")


if __name__ == "__main__":
    main()
