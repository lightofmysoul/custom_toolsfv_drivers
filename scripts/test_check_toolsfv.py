#!/usr/bin/env python3
import lzma
import pathlib
import struct
import subprocess
import sys
import tempfile

import check_toolsfv as check

ROOT = pathlib.Path(__file__).resolve().parent.parent
BIN = ROOT / "tools/edk2/BaseTools/Source/C/bin"
STOCK_DRIVER = ROOT / "testdata/azci/FvSimpleFileSystem.efi"
MARKER = ROOT / "ToolsFvPkg/Marker.txt"
OUTER_FV_NAME = "3F30EA18-7B50-4AEE-AD70-060E211165C4"
INNER_FV_NAME = "DCA4A8AA-2357-4FBD-A765-F9266FBB8DDB"
FV_IMAGE_FILE = "C68903B5-22CE-4212-B641-553D8128E925"
MARKER_FILE = "A4F06BC7-AA5B-49B2-856A-0833AF601DDA"
DRIVER_FILE = "5E0F3C9A-6B4D-4C55-9C51-0B8C2B1D7E11"
SECOND_FV_IMAGE = "0F9C1B5E-8E21-4C5F-A0B4-3E8D6F7A9C12"
STOCK_DXE_CORE = "D6A2CB7F-6A18-4E2F-B43B-9920A733700A"
ZERO = "00000000-0000-0000-0000-000000000000"
FV_ATTRIBUTES = [
    "EFI_READ_DISABLED_CAP", "EFI_READ_ENABLED_CAP", "EFI_READ_STATUS",
    "EFI_WRITE_DISABLED_CAP", "EFI_WRITE_ENABLED_CAP", "EFI_WRITE_STATUS",
    "EFI_LOCK_CAP", "EFI_LOCK_STATUS", "EFI_STICKY_WRITE",
    "EFI_MEMORY_MAPPED", "EFI_READ_LOCK_CAP", "EFI_READ_LOCK_STATUS",
    "EFI_WRITE_LOCK_CAP", "EFI_WRITE_LOCK_STATUS", "EFI_FVB2_ALIGNMENT_8",
]


def run(*args):
    subprocess.run([str(a) for a in args], check=True)


def gensec(out, inputs, *opts):
    run(BIN / "GenSec", "-o", out, *opts, *inputs)
    return out


def genffs(out, file_type, guid, sections):
    args = [BIN / "GenFfs", "-o", out, "-t", file_type, "-g", guid]
    for section in sections:
        args += ["-i", section]
    run(*args)
    return out


def genfv(out, name_guid, ffs_files):
    inf = out.with_suffix(".inf")
    lines = ["[options]", "EFI_BLOCK_SIZE = 0x1000", "[attributes]"]
    lines += [f"{attr} = TRUE" for attr in FV_ATTRIBUTES]
    lines += ["EFI_ERASE_POLARITY = 1", "[files]"]
    lines += [f"EFI_FILE_NAME = {ffs}" for ffs in ffs_files]
    inf.write_text("\n".join(lines) + "\n")
    run(BIN / "GenFv", "-i", inf, "-o", out, "--FvNameGuid", name_guid)
    return out


def section(kind, data):
    return struct.pack("<I", (len(data) + 4) | kind << 24) + data


def ui(text, terminator=b"\0\0"):
    return section(check.SEC_UI, text.encode("utf-16-le") + terminator)


def raw(data):
    return section(check.SEC_RAW, data)


def unknown_guided(inner):
    return section(check.SEC_GUIDED, bytes.fromhex("84b788968d714a4ba292e9d7405f26b7") + b"\x18\0\x01\0" + inner)


def make_ffs(work, name, file_type, sections):
    paths = []
    for index, data in enumerate(sections):
        path = work / f"{name}.{index}.sec"
        path.write_bytes(data)
        paths.append(path)
    return genffs(work / f"{name}.ffs", file_type, name, paths)


def marker(work, *extra):
    return make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM", [raw(b"marker\n"), ui("Marker"), *extra])


def driver(work, sections=None):
    pe32 = section(check.SEC_PE32, STOCK_DRIVER.read_bytes())
    sections = sections or [section(check.SEC_DEPEX, b"\x06\x08"), pe32, ui("ToolsFvTestDriver")]
    return make_ffs(work, DRIVER_FILE, "EFI_FV_FILETYPE_DRIVER", sections)


def inner_fv(work, files, name=INNER_FV_NAME):
    return genfv(work / "inner.fv", name, files).read_bytes()


def fix_fv_checksum(fv):
    fv[0x32:0x34] = b"\0\0"
    fv[0x32:0x34] = struct.pack("<H", -check.sum16(bytes(fv[:check.u16(fv, 0x30)])) & 0xFFFF)


def fix_file_checksum(fv, offset):
    header = fv[offset:offset + 0x18]
    fv[offset + 0x10] = -(sum(header) - header[0x10] - header[0x11] - header[0x17]) & 0xFF


def wrap(work, inner, file_names=(FV_IMAGE_FILE,), patch_lzma=None):
    (work / "inner_in.fv").write_bytes(inner)
    fv_section = gensec(work / "inner_fv.sec", [work / "inner_in.fv"], "-s", "EFI_SECTION_FIRMWARE_VOLUME_IMAGE")
    payload = gensec(work / "payload.sec", [fv_section], "--sectionalign", "8")
    compressed = work / "payload.lzma"
    run(BIN / "LzmaCompress", "-e", "-o", compressed, payload)
    if patch_lzma:
        compressed.write_bytes(patch_lzma(compressed.read_bytes(), payload.read_bytes()))
    guided = gensec(work / "guided.sec", [compressed], "-s", "EFI_SECTION_GUID_DEFINED",
                    "-g", check.LZMA, "-r", "PROCESSING_REQUIRED")
    files = [genffs(work / f"{name}.ffs", "EFI_FV_FILETYPE_FIRMWARE_VOLUME_IMAGE", name, [guided])
             for name in file_names]
    outer = genfv(work / "outer.fv", OUTER_FV_NAME, files).read_bytes()
    return outer + bytes(check.PARTITION_SIZE - len(outer))


def stage1(work):
    version = section(check.SEC_VERSION, struct.pack("<H", 1) + "stage1".encode("utf-16-le") + b"\0\0")
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM",
                                               [raw(MARKER.read_bytes()), version, ui("ToolsFvStage1Marker")])]))


def with_driver(work):
    return wrap(work, inner_fv(work, [marker(work), driver(work)]))


def tools_fv_name(work):
    return wrap(work, inner_fv(work, [marker(work)], name=check.TOOLS_FV))


def ui_wide_char(work):
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM",
                                               [raw(b"x"), ui("BadЖ")])]))


def ui_unterminated(work):
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM",
                                               [raw(b"x"), ui("Open", terminator=b"")])]))


def driver_guided(work):
    pe32 = section(check.SEC_PE32, STOCK_DRIVER.read_bytes())
    return wrap(work, inner_fv(work, [driver(work, [section(check.SEC_DEPEX, b"\x06\x08"), unknown_guided(pe32)])]))


def relocs_stripped(work):
    pe32 = bytearray(STOCK_DRIVER.read_bytes())
    pe32[struct.unpack_from("<I", pe32, 0x3C)[0] + 0x16] |= 1
    return wrap(work, inner_fv(work, [driver(work, [section(check.SEC_DEPEX, b"\x06\x08"),
                                                    section(check.SEC_PE32, bytes(pe32))])]))


def patched_driver(work, offset, fmt, *values):
    pe32 = bytearray(STOCK_DRIVER.read_bytes())
    optional = struct.unpack_from("<I", pe32, 0x3C)[0] + 24
    struct.pack_into(fmt, pe32, optional + offset, *(value(pe32, optional) if callable(value) else value
                                                     for value in values))
    return wrap(work, inner_fv(work, [driver(work, [section(check.SEC_DEPEX, b"\x06\x08"),
                                                    section(check.SEC_PE32, bytes(pe32))])]))


def pe_entry_outside(work):
    return patched_driver(work, 16, "<I", lambda pe32, optional: struct.unpack_from("<I", pe32, optional + 56)[0])


def pe_imports(work):
    return patched_driver(work, 120, "<II", 0x1000, 0x28)


def pe_cases():
    stock = STOCK_DRIVER.read_bytes()
    pe = struct.unpack_from("<I", stock, 0x3C)[0]
    optional = pe + 24
    table = optional + struct.unpack_from("<H", stock, pe + 20)[0]
    data_section = next(table + 40 * index for index in range(struct.unpack_from("<H", stock, pe + 6)[0])
                        if struct.unpack_from("<I", stock, table + 40 * index + 36)[0] & 0x80000000)
    reloc_offset = struct.unpack_from("<I", stock, data_section + 20)[0] + 0x100
    reloc_rva = struct.unpack_from("<I", stock, data_section + 12)[0] + 0x100
    debug = struct.unpack_from("<I", stock, optional + 112 + 48)[0]
    image_size = struct.unpack_from("<I", stock, optional + 56)[0]

    def patched(*edits):
        data = bytearray(stock)
        for offset, fmt, value in edits:
            struct.pack_into(fmt, data, offset, value)
        return bytes(data)

    def relocation(second):
        return patched((optional + 152, "<I", reloc_rva), (optional + 156, "<I", 12),
                       (reloc_offset, "<I", 0x1000), (reloc_offset + 4, "<I", 12),
                       (reloc_offset + 8, "<H", 0xA008), (reloc_offset + 10, "<H", second))

    return [
        ("not PE", b"\x7fELF" + bytes(200), "MZ"),
        ("x64", patched((pe + 4, "<H", 0x8664)), "AArch64"),
        ("runtime driver", patched((optional + 68, "<H", 12)), "subsystem"),
        ("truncated optional header", stock[:optional + 0x50], "optional header truncated"),
        ("truncated section data", stock[:len(stock) // 2], "outside the file"),
        ("entry in a data section", patched((optional + 16, "<I", reloc_rva)), "entry point"),
        ("17 data directories", patched((optional + 108, "<I", 17)), "data directory count"),
        ("overlapping sections", patched((data_section + 12, "<I", struct.unpack_from("<I", stock, table + 12)[0])),
         "overlap"),
        ("relocation type 3", relocation(0x3010), "relocation type 3"),
        ("unterminated CodeView name", patched((debug + 16, "<I", 16)), "CodeView"),
        ("unaligned SizeOfImage", patched((optional + 56, "<I", image_size - 0x100)), "SizeOfImage"),
        ("valid DIR64 relocation", relocation(0), None),
    ]


def depex_after(work):
    depex = section(check.SEC_DEPEX, b"\x06\x01" + bytes(16) + b"\x08")
    pe32 = section(check.SEC_PE32, STOCK_DRIVER.read_bytes())
    return wrap(work, inner_fv(work, [driver(work, [depex, pe32])]))


def lzma_lclp(work):
    return wrap(work, inner_fv(work, [marker(work)]), patch_lzma=lambda data, _: b"\xe0" + data[1:])


def lzma_short(work):
    return wrap(work, inner_fv(work, [marker(work)]), patch_lzma=lambda data, _: data[:12])


def lzma_unknown_size(work):
    return wrap(work, inner_fv(work, [marker(work)]),
                patch_lzma=lambda _, payload: lzma.compress(payload, format=lzma.FORMAT_ALONE))


def two_slots(work):
    return wrap(work, inner_fv(work, [marker(work)]), file_names=(FV_IMAGE_FILE, SECOND_FV_IMAGE))


def zero_slot_guid(work):
    image = bytearray(wrap(work, inner_fv(work, [marker(work)])))
    image[0x78:0x88] = bytes(16)
    fix_file_checksum(image, 0x78)
    return bytes(image)


def stock_file_guid(work):
    return wrap(work, inner_fv(work, [make_ffs(work, STOCK_DXE_CORE, "EFI_FV_FILETYPE_FREEFORM", [raw(b"x")])]))


def apriori(work):
    return wrap(work, inner_fv(work, [make_ffs(work, "FC510EE7-FFDC-11D4-BD41-0080C73C8881",
                                               "EFI_FV_FILETYPE_FREEFORM", [raw(bytes(16))])]))


def canary(work):
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM",
                                               [unknown_guided(raw(b"canary\n"))])]))


def section_tail(work):
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_FREEFORM",
                                               [raw(b"abcd") + b"\0\0\0\0"])]))


def f0_section(work):
    return wrap(work, inner_fv(work, [marker(work, section(0xF0, b"\0\0\0\0")), driver(work)]))


def raw_file(work):
    return wrap(work, inner_fv(work, [make_ffs(work, MARKER_FILE, "EFI_FV_FILETYPE_RAW", [b"rawdata!"])]))


def zero_size_file(work):
    fv = bytearray(inner_fv(work, [marker(work)]))
    offset = 0x78
    fv[offset + 0x14:offset + 0x17] = b"\0\0\0"
    fix_file_checksum(fv, offset)
    return wrap(work, bytes(fv))


def no_read_status(work):
    fv = bytearray(inner_fv(work, [marker(work)]))
    fv[0x2C] &= ~check.FV_READ_STATUS & 0xFF
    fix_fv_checksum(fv)
    return wrap(work, bytes(fv))


def inner_odd_header(work):
    fv = bytearray(inner_fv(work, [marker(work)]))
    fv[0x30] = 0x49
    return wrap(work, bytes(fv))


def outer_checksum(work):
    image = bytearray(stage1(work))
    image[0x32] ^= 1
    return bytes(image)


def elf(work):
    return b"\x7fELF" + stage1(work)[4:]


CASES = [
    (stage1, None, "returned Not Found"),
    (with_driver, None, "returned Not Found"),
    (tools_fv_name, None, "returned Success"),
    (relocs_stripped, check.ERROR, "relocations stripped"),
    (pe_entry_outside, check.ERROR, "entry point"),
    (pe_imports, check.ERROR, "imports"),
    (ui_wide_char, check.BRICK, "SafeString.c:2749"),
    (ui_unterminated, check.BRICK, "NUL-terminated"),
    (driver_guided, check.BRICK, "no encapsulation"),
    (depex_after, check.ERROR, "AFTER is not allowed"),
    (lzma_lclp, check.BRICK, "SzAlloc ASSERT"),
    (lzma_short, check.BRICK, "LzmaDecompress.c:146"),
    (lzma_unknown_size, check.ERROR, "no real size"),
    (two_slots, check.ERROR, "2 decompress slots used"),
    (zero_slot_guid, check.ERROR, "decompress slot GUID already exists"),
    (stock_file_guid, check.ERROR, "collides with stock DxeCore"),
    (apriori, check.ERROR, "DXE apriori file"),
    (canary, check.ERROR, "has no handler"),
    (section_tail, check.BRICK, "IsValidSectionStream"),
    (f0_section, check.ERROR, "QcomBds stops scanning"),
    (raw_file, check.ERROR, "only FREEFORM and DRIVER"),
    (inner_odd_header, check.BRICK, "CalculateSum16 asserts"),
    (zero_size_file, check.BRICK, "FvCheck hangs"),
    (no_read_status, check.ERROR, "READ_STATUS"),
    (outer_checksum, check.ERROR, "FvParserOpen rejects"),
    (elf, check.ERROR, "ELF magic"),
]


def main():
    stock = check.load_stock(check.STOCK_LISTS)
    failed = 0
    for builder, level, text in CASES:
        with tempfile.TemporaryDirectory() as tmp:
            image = builder(pathlib.Path(tmp))
        checker = check.Checker(stock, 1)
        checker.check_image(image, check.PARTITION_SIZE)
        bad = [(lvl, msg) for lvl, _, msg in checker.findings if lvl != check.WARN]
        if level is None:
            ok = not bad and any(text in line for line in checker.log)
        else:
            ok = any(lvl == level and text in msg for lvl, msg in bad)
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} {builder.__name__}: {bad[:3] if not ok or level else 'clean'}")
    for name, data, text in pe_cases():
        problem = check.check_pe32(data)
        ok = bool(problem) and text in problem if text else problem is None
        failed += not ok
        print(f"{'ok  ' if ok else 'FAIL'} PE32 {name}: {problem or 'clean'}")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
