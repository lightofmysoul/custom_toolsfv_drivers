#!/usr/bin/env python3
import argparse
import dataclasses
import lzma
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid

ROOT = pathlib.Path(__file__).resolve().parent.parent
BIN = ROOT / "tools/edk2/BaseTools/Source/C/bin"
STOCK_DIR = ROOT / "testdata/azci"
STOCK_LISTS = [STOCK_DIR / name for name in (
    "uefi.fv.report.txt", "uefi.fv.guids.csv", "imagefv.fv.report.txt", "imagefv.fv.guids.csv")]

PARTITION_SIZE = 0x200000
PARSER_CONTEXTS = 4
LZMA_SCRATCH = 0x10000
STOCK_FV_ATTRIBUTES = 0x0003FEFF
FV_HEADER_SIZE = 0x48
FV_READ_STATUS = 0x4
FV_MEMORY_MAPPED = 0x400
FV_ERASE_POLARITY = 0x800
FV_WEAK_ALIGNMENT = 0x80000000
STATE_DATA_VALID = 0xF8

FFS2 = "8C8CE578-8A3D-4F1C-9935-896185C32DD3"
FFS3 = "5473C07A-3DCB-4DCA-BD6F-1E9689E7349A"
LZMA = "EE4E5898-3914-4259-9D6E-DC7BD79403CF"
QC_ZLIB = "1D301FE9-BE79-4353-91C2-D23BC959AE0C"
CRC32 = "FC1BCDB0-7D31-49AA-936A-A4600D9DD083"
TOOLS_FV = "C4BE3B58-1C19-4881-B101-8D02FCE6708B"
PAD_NAME = "FFFFFFFF-FFFF-FFFF-FFFF-FFFFFFFFFFFF"
GUID_RE = re.compile(r"[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{12}")

RESERVED = {
    "DB708324-2C6B-4925-92E8-CCDE88DC7B62": "QcomBds TargetFvGuid, its data is parsed as an FV",
    "97745ABA-135A-44C3-9ADC-05616173C24C": "toolsfv partition type",
    "FC510EE7-FFDC-11D4-BD41-0080C73C8881": "DXE apriori file",
    "00000000-0000-0000-0000-000000000000": "zero GUID, matches free decompress slots and nameless FVs",
    PAD_NAME: "pad file name",
    FFS2: "FFS2 file system GUID",
    LZMA: "LZMA section GUID",
    QC_ZLIB: "QC zlib section GUID",
    CRC32: "CRC32 section GUID",
}

BOOT_SERVICE_DRIVER = 11
MAX_IMAGE_SIZE = 16 << 20
SCN_CODE = 0x20
SCN_EXECUTE = 0x20000000
DIR_IMPORT = 1
DIR_SECURITY = 4
DIR_RELOC = 5
DIR_DEBUG = 6
DIR_TLS = 9

FILE_RAW, FILE_FREEFORM, FILE_DRIVER, FILE_FV_IMAGE, FILE_PAD = 0x01, 0x02, 0x07, 0x0B, 0xF0
FILE_TYPES = {0x01: "RAW", 0x02: "FREEFORM", 0x07: "DRIVER", 0x09: "APPLICATION", 0x0B: "FV_IMAGE", 0xF0: "PAD"}

SEC_GUIDED, SEC_PE32, SEC_TE, SEC_DEPEX = 0x02, 0x10, 0x12, 0x13
SEC_VERSION, SEC_UI, SEC_FV_IMAGE, SEC_RAW = 0x14, 0x15, 0x17, 0x19
SECTION_TYPES = {SEC_GUIDED: "GUIDED", SEC_PE32: "PE32", SEC_DEPEX: "DXE_DEPEX", SEC_VERSION: "VERSION",
                 SEC_UI: "UI", SEC_FV_IMAGE: "FV_IMAGE", SEC_RAW: "RAW"}
QCOM_DATA_SECTIONS = (SEC_GUIDED, SEC_PE32, SEC_FV_IMAGE, SEC_RAW)

DEPEX_OPCODES = {0x00: "BEFORE", 0x01: "AFTER", 0x02: "PUSH", 0x03: "AND", 0x04: "OR",
                 0x05: "NOT", 0x06: "TRUE", 0x07: "FALSE", 0x08: "END", 0x09: "SOR"}

BRICK, ERROR, WARN = "BRICK", "ERROR", "WARN"
MOUNTED = "mounted (FVB + FV2)"
FVCHECK_FAILED = "FVB only, DxeCore FvCheck rejects it"


class Malformed(Exception):
    pass


def read(fmt, buf, offset):
    size = struct.calcsize(fmt)
    if offset < 0 or offset + size > len(buf):
        raise Malformed(f"{size}-byte read at {offset:#x} past the end of a {len(buf):#x}-byte buffer")
    return struct.unpack_from(fmt, buf, offset)[0]


def u8(buf, offset):
    return read("<B", buf, offset)


def u16(buf, offset):
    return read("<H", buf, offset)


def u24(buf, offset):
    return read("<H", buf, offset) | read("<B", buf, offset + 2) << 16


def u32(buf, offset):
    return read("<I", buf, offset)


def u64(buf, offset):
    return read("<Q", buf, offset)


def guid(buf, offset):
    return str(uuid.UUID(bytes_le=read("<16s", buf, offset))).upper()


def sum8(data):
    return sum(data) & 0xFF


def sum16(data):
    return sum(struct.unpack(f"<{len(data) // 2}H", data)) & 0xFFFF


def align(value, alignment):
    return (value + alignment - 1) & ~(alignment - 1)


def erased(data):
    return data == b"\xff" * len(data)


def short(name):
    return name[:8] if name else "unnamed"


@dataclasses.dataclass
class Fv:
    buf: bytes
    where: str
    length: int
    attributes: int
    header_length: int
    ext_offset: int
    ext_size: int
    name: str
    fs_guid: str
    revision: int
    blocks: list


@dataclasses.dataclass
class FfsFile:
    offset: int
    name: str
    type: int
    attributes: int
    size: int
    header_size: int
    state: int

    @property
    def end(self):
        return self.offset + self.size


@dataclasses.dataclass
class Section:
    offset: int
    type: int
    size: int

    def data(self, buf):
        return buf[self.offset + 4:self.offset + self.size]


def parse_fv(buf, where):
    header_length = u16(buf, 0x30)
    blocks, offset = [], 0x38
    while offset + 8 <= max(header_length, 0x40) and (u32(buf, offset) or u32(buf, offset + 4)):
        blocks.append((u32(buf, offset), u32(buf, offset + 4)))
        offset += 8
    ext_offset = u16(buf, 0x34)
    name, ext_size = None, 0
    if ext_offset and ext_offset + 20 <= len(buf):
        name, ext_size = guid(buf, ext_offset), u32(buf, ext_offset + 16)
    return Fv(buf, where, u64(buf, 0x20), u32(buf, 0x2C), header_length, ext_offset, ext_size, name,
              guid(buf, 0x10), u8(buf, 0x37), blocks)


def parse_file(buf, offset):
    attributes = u8(buf, offset + 0x13)
    large = attributes & 1
    return FfsFile(offset, guid(buf, offset), u8(buf, offset + 0x12), attributes,
                   u32(buf, offset + 0x18) if large else u24(buf, offset + 0x14),
                   0x20 if large else 0x18, u8(buf, offset + 0x17))


def header_checksum_ok(buf, offset, header_size):
    return u8(buf, offset + 0x11) == (sum8(buf[offset:offset + header_size]) - u8(buf, offset + 0x17)) & 0xFF


def qcom_fv_open_error(buf, fv_size):
    if len(buf) < FV_HEADER_SIZE or buf[0x28:0x2C] != b"_FVH":
        return "no _FVH signature"
    header_length = u16(buf, 0x30)
    if header_length > 0x80 or header_length & 1:
        return f"HeaderLength {header_length:#x} is odd or > 0x80"
    if sum16(buf[:header_length]):
        return "header Sum16 is not 0"
    if u64(buf, 0x20) > fv_size:
        return f"FvLength {u64(buf, 0x20):#x} > {fv_size:#x}"
    return None


def qcom_walk(fv):
    buf, end = fv.buf, fv.length
    files, offset = [], fv.header_length
    while end > offset:
        if end <= offset + 0x18:
            return files, offset, "less than a file header left"
        header_size = 0x20 if u8(buf, offset + 0x13) & 1 else 0x18
        size = u32(buf, offset + 0x18) if header_size == 0x20 else u24(buf, offset + 0x14)
        if size == 0:
            return files, offset, "zero file size"
        if not header_checksum_ok(buf, offset, header_size):
            return files, offset, "header checksum mismatch"
        if u8(buf, offset + 0x12) == 0xFF:
            return files, offset, "file type 0xFF"
        if offset + size > end:
            return files, offset, "file runs past the FV end"
        if u8(buf, offset + 0x12) != FILE_PAD:
            files.append(offset)
        offset += (size + 7) & 0xFFFFFFF8
    return files, offset, "end of FV"


def file_state(state):
    state = ~state & 0xFF
    bit = 0x80
    while bit and not state & bit:
        bit >>= 1
    return bit


def dxe_walk(fv):
    buf, end = fv.buf, fv.length
    offset = align(fv.ext_offset + fv.ext_size if fv.ext_offset else fv.header_length, 8)
    files = []
    while offset <= end - 0x18:
        if erased(buf[offset:offset + 0x18]):
            return files, offset, None, None
        f = parse_file(buf, offset)
        state = file_state(f.state)
        if state not in (0x02, 0x04, 0x08, 0x10) or not header_checksum_ok(buf, offset, f.header_size):
            if state in (0x01, 0x20):
                offset += f.header_size
                continue
            return files, offset, ERROR, "invalid file header, FV2 is not installed"
        if f.size < f.header_size:
            return files, offset, BRICK, f"file size {f.size:#x} below its header: FvCheck hangs or asserts"
        if f.header_size == 0x20 and f.size <= 0xFFFFFF:
            return files, offset, BRICK, "large file with size <= 0xFFFFFF: FwVol.c:591 ASSERT"
        if f.end > end:
            return files, offset, BRICK, "file runs past FvLength: FvCheck checksums memory past the FV"
        expected = (0x100 - sum8(buf[offset + f.header_size:f.end])) & 0xFF if f.attributes & 0x40 else 0xAA
        if state == 0x02 or u8(buf, offset + 0x11) != expected:
            return files, offset, ERROR, "bad file state or data checksum, FV2 is not installed"
        if state != 0x10:
            files.append(offset)
        if not erased(buf[f.end:min(align(f.end, 8), end)]):
            return files, offset, ERROR, "non-0xFF bytes between files"
        offset = align(f.end, 8)
    return files, offset, None, None


def parse_sections(buf, start, end):
    sections, offset = [], start
    while offset < end:
        if offset + 4 > end:
            return sections, f"section header at {offset:#x} crosses the file end"
        size = u24(buf, offset)
        if size == 0xFFFFFF:
            return sections, f"extended section size at {offset:#x}"
        if size < 4:
            return sections, f"section size {size:#x} at {offset:#x}"
        if offset + size > end:
            return sections, f"section at {offset:#x} runs past the file end"
        sections.append(Section(offset, u8(buf, offset + 3), size))
        if offset + size == end:
            return sections, None
        offset = align(offset + size, 4)
    return sections, "section stream is empty or does not end exactly at the file end"


def guided_header(buf, section):
    return guid(buf, section.offset + 4), u16(buf, section.offset + 0x14), u16(buf, section.offset + 0x16)


def ui_string(data):
    if len(data) < 2 or len(data) % 2 or data[-2:] != b"\0\0":
        return None
    return "".join(map(chr, struct.unpack(f"<{len(data) // 2 - 1}H", data[:-2])))


def check_depex(data):
    depth, offset = 0, 0
    while offset < len(data):
        op = data[offset]
        if op not in DEPEX_OPCODES:
            return f"unknown opcode {op:#x}"
        if op in (0x00, 0x01, 0x09):
            return f"{DEPEX_OPCODES[op]} is not allowed"
        if op == 0x02:
            if offset + 17 > len(data):
                return "PUSH without a full GUID"
            depth += 1
            offset += 17
            continue
        if op in (0x06, 0x07):
            depth += 1
        elif op in (0x03, 0x04):
            if depth < 2:
                return f"{DEPEX_OPCODES[op]} with {depth} operands"
            depth -= 1
        elif op == 0x05 and depth < 1:
            return "NOT without an operand"
        elif op == 0x08:
            if depth != 1 or offset != len(data) - 1:
                return "END must be the last opcode, with one value on the stack"
            return None
        offset += 1
    return "no END opcode"


class PeError(ValueError):
    pass


def need(condition, message):
    if not condition:
        raise PeError(message)


def checked_pe(data, subsystems, max_file_size):
    def u16(offset):
        return struct.unpack_from("<H", data, offset)[0]

    def u32(offset):
        return struct.unpack_from("<I", data, offset)[0]

    def file_offset(rva, size):
        for start, end, (raw_pointer, raw_size), _ in spans:
            if start <= rva and rva + size <= end and rva + size - start <= raw_size:
                return raw_pointer + rva - start
        return None

    need(0x40 <= len(data) <= max_file_size and data[:2] == b"MZ", f"not an MZ image of 0x40..{max_file_size:#x} bytes")
    pe = u32(0x3C)
    need(pe + 24 <= len(data) and data[pe:pe + 4] == b"PE\0\0", "no PE signature")
    machine, sections, optional_size, characteristics = u16(pe + 4), u16(pe + 6), u16(pe + 20), u16(pe + 22)
    need(machine == 0xAA64, f"machine {machine:#x} is not AArch64")
    need(characteristics & 0x0002, "not an executable image")
    need(not characteristics & 0x0001, "relocations stripped: LoadImage only accepts the link address")
    optional = pe + 24
    need(optional_size >= 112 and optional + optional_size <= len(data), "optional header truncated")
    need(u16(optional) == 0x20B, "not PE32+")
    entry, section_align, file_align = u32(optional + 16), u32(optional + 32), u32(optional + 36)
    image_size, headers_size, subsystem = u32(optional + 56), u32(optional + 60), u16(optional + 68)
    rva_count = u32(optional + 108)
    need(subsystem in subsystems, f"subsystem {subsystem}, expected one of {sorted(subsystems)}")
    need(rva_count <= 16 and optional_size == 112 + 8 * rva_count, "data directory count does not match the header")
    need(all(value and not value & (value - 1) for value in (section_align, file_align)) and file_align <= section_align,
         f"alignment {section_align:#x}/{file_align:#x}")
    table = optional + optional_size
    need(1 <= sections <= 96 and table + 40 * sections <= headers_size <= len(data), "section table or headers truncated")
    need(headers_size < image_size <= MAX_IMAGE_SIZE and image_size % section_align == 0, f"SizeOfImage {image_size:#x}")

    spans = []
    for index in range(sections):
        virtual_size, va, raw_size, raw_pointer = struct.unpack_from("<IIII", data, table + 40 * index + 8)
        flags = u32(table + 40 * index + 36)
        size = max(virtual_size, raw_size)
        need(size and va >= headers_size and va % section_align == 0 and va + size <= image_size,
             f"section {index} at {va:#x}+{size:#x} is outside the image")
        need(not raw_size or headers_size <= raw_pointer <= raw_pointer + raw_size <= len(data),
             f"section {index} data is outside the file")
        spans.append((va, va + size, (raw_pointer, min(raw_size, virtual_size or raw_size)), flags))
    spans.sort()
    need(all(left[1] <= right[0] for left, right in zip(spans, spans[1:])), "sections overlap")
    need(entry % 4 == 0 and any(start <= entry < end and flags & (SCN_CODE | SCN_EXECUTE)
                                for start, end, _, flags in spans),
         f"entry point {entry:#x} is not in an executable section")

    directories = [struct.unpack_from("<II", data, optional + 112 + 8 * index) for index in range(rva_count)]
    for index, (rva, size) in enumerate(directories):
        if not rva and not size:
            continue
        need(index not in (DIR_IMPORT, DIR_TLS), f"data directory {index}: imports and TLS are not supported")
        if index == DIR_SECURITY:
            need(headers_size <= rva <= rva + size <= len(data), "certificate table is outside the file")
        else:
            need(size and file_offset(rva, size) is not None, f"data directory {index} is outside the section data")

    if rva_count > DIR_RELOC and directories[DIR_RELOC][1]:
        offset = file_offset(*directories[DIR_RELOC])
        end = offset + directories[DIR_RELOC][1]
        while offset < end:
            need(offset + 8 <= end, f"relocation block at {offset:#x}")
            page, block = u32(offset), u32(offset + 4)
            need(block >= 8 and block % 2 == 0 and offset + block <= end and page % 0x1000 == 0,
                 f"relocation block at {offset:#x}")
            for item in range(offset + 8, offset + block, 2):
                kind, target = u16(item) >> 12, page + (u16(item) & 0xFFF)
                need(kind == 0 or (kind == 10 and file_offset(target, 8) is not None),
                     f"relocation type {kind} at {target:#x}")
            offset += block

    if rva_count > DIR_DEBUG and directories[DIR_DEBUG][1]:
        rva, size = directories[DIR_DEBUG]
        need(size % 28 == 0, "debug directory size")
        start = file_offset(rva, size)
        for offset in range(start, start + size, 28):
            kind, data_size, data_rva, data_pointer = u32(offset + 12), u32(offset + 16), u32(offset + 20), \
                u32(offset + 24)
            if not data_size:
                continue
            location = file_offset(data_rva, data_size)
            need(location is not None and location == data_pointer, f"debug data at {data_rva:#x}")
            if kind == 2:
                header = {b"RSDS": 24, b"NB10": 16, b"MTOC": 20}.get(data[location:location + 4])
                need(header and b"\0" in data[location + header:location + data_size], "CodeView entry without a name")
    return subsystem


def check_pe32(data):
    try:
        checked_pe(data, {BOOT_SERVICE_DRIVER}, MAX_IMAGE_SIZE)
    except PeError as error:
        return str(error)
    except struct.error as error:
        return f"truncated: {error}"
    return None


def lzma_decode(payload, size):
    decompressor = lzma.LZMADecompressor(format=lzma.FORMAT_ALONE)
    try:
        output = decompressor.decompress(payload)
    except lzma.LZMAError as error:
        return None, str(error)
    if not decompressor.eof:
        return None, "stream is truncated"
    if len(output) != size:
        return None, f"decoded {len(output):#x} bytes, header says {size:#x}"
    if decompressor.unused_data:
        return None, f"{len(decompressor.unused_data)} bytes after the end of the stream"
    return output, None


class Checker:
    def __init__(self, stock, max_slots):
        self.stock = stock
        self.stock_names = {name.lower() for name in stock.values()}
        self.max_slots = max_slots
        self.findings = []
        self.tree = []
        self.log = []
        self.slots = []
        self.contexts = 0
        self.names = {}
        self.ui_names = {}
        self.mounted = []
        self.volumes = []
        self.files = []
        self.lzma_payloads = []

    def add(self, level, where, message):
        self.findings.append((level, where, message))

    def node(self, depth, text):
        self.tree.append("  " * depth + text)

    def claim_name(self, name, where, what):
        if name in RESERVED:
            self.add(ERROR, where, f"{what} {name} is reserved: {RESERVED[name]}")
        elif name in self.stock:
            self.add(ERROR, where, f"{what} {name} collides with stock {self.stock[name]}")
        elif name in self.names:
            self.add(ERROR, where, f"{what} {name} is already used by {self.names[name]}")
        self.names.setdefault(name, where)

    def check_image(self, image, partition_size):
        if len(image) != partition_size:
            self.add(ERROR, "toolsfv", f"image is {len(image):#x} bytes, partition is {partition_size:#x}")
        if image[:4] == b"\x7fELF":
            self.add(ERROR, "toolsfv", "ELF magic: QcomBds takes the QCOM ELF-FV path, not modeled")
            return
        reason = self.scan_fv(image, len(image), "toolsfv", 0)
        if reason:
            self.add(ERROR, "toolsfv", f"FvParserOpen rejects the outer FV ({reason}), nothing is mounted")
            status = "Invalid Parameter"
        else:
            status = "Success" if any(fv.name == TOOLS_FV for fv in self.mounted) else "Not Found"
        self.log.append(f"[QUEST] QuestLoadDebugToolsFv : MountDesiredFVFromPartition returned {status}")
        if len(self.slots) > self.max_slots:
            self.add(ERROR, "toolsfv", f"{len(self.slots)} decompress slots used, limit {self.max_slots}: "
                     "slots are shared with stock FVs and never released")
        if not self.mounted:
            self.add(ERROR, "toolsfv", "no FV gets FVB + FV2, nothing can be dispatched")

    def scan_fv(self, buf, fv_size, where, depth, state=None):
        reason = qcom_fv_open_error(buf, fv_size)
        if reason:
            if state:
                self.node(depth, f"FV: {state}")
            return reason
        if self.contexts == PARSER_CONTEXTS:
            return "all FvParser contexts are in use"
        try:
            fv = parse_fv(buf, where)
        except Malformed as error:
            return str(error)
        fv.where = f"{where}/FV[{short(fv.name)}]"
        self.volumes.append(fv.name)
        mounted = state == MOUNTED
        self.node(depth, f"FV {fv.name} length {fv.length:#x} attributes {fv.attributes:#x}: "
                  f"{state or 'parsed only, not mounted'}")
        self.contexts += 1
        try:
            self.check_fv(fv, state)
            files, _, _ = qcom_walk(fv)
            for offset in files:
                if not self.scan_file(fv, offset, depth, mounted):
                    break
        except Malformed as error:
            self.add(ERROR, fv.where, f"malformed: {error}")
        self.contexts -= 1
        return None

    def check_fv(self, fv, state):
        where = fv.where
        if fv.fs_guid != FFS2 or fv.revision != 2:
            self.add(ERROR, where, f"file system {fv.fs_guid} rev {fv.revision}, expected FFS2 rev 2")
        if not fv.blocks or fv.header_length != 0x38 + 8 * (len(fv.blocks) + 1):
            self.add(ERROR, where, "block map does not end with {0, 0} at HeaderLength")
        if sum(count * length for count, length in fv.blocks) != fv.length or fv.length % 8:
            self.add(ERROR, where, "block map does not cover FvLength exactly")
        if fv.length > len(fv.buf):
            self.add(ERROR, where, f"FvLength {fv.length:#x} is larger than its data {len(fv.buf):#x}")
        if not fv.attributes & FV_READ_STATUS or not fv.attributes & FV_ERASE_POLARITY:
            self.add(ERROR, where, "attributes must have READ_STATUS and ERASE_POLARITY")
        if fv.attributes & FV_WEAK_ALIGNMENT or (fv.attributes >> 16) > 12:
            self.add(ERROR, where, "FV alignment must be strict and at most 4 KiB")
        if fv.attributes != STOCK_FV_ATTRIBUTES:
            self.add(WARN, where, f"attributes {fv.attributes:#x} differ from stock {STOCK_FV_ATTRIBUTES:#x}")
        if fv.ext_offset < fv.header_length or fv.ext_size < 20 or fv.ext_offset + fv.ext_size > fv.length:
            self.add(ERROR, where, "FV extension header with the FV name is required inside the FV")
        else:
            self.claim_name(fv.name, where, "FV name")

        files, stop, why = qcom_walk(fv)
        if not erased(fv.buf[stop:fv.length]):
            self.add(ERROR, where, f"QcomBds file scan stops at {stop:#x} ({why}), not in erased space")
        dxe_files, dxe_stop, _, problem = dxe_walk(fv)
        if problem and state != FVCHECK_FAILED:
            self.add(ERROR, where, f"DxeCore FvCheck at {dxe_stop:#x}: {problem}")
        elif not problem and not erased(fv.buf[dxe_stop:fv.length]):
            self.add(ERROR, where, f"DxeCore file scan stops at {dxe_stop:#x}, not in erased space")
        dxe_files = [offset for offset in dxe_files if u8(fv.buf, offset + 0x12) != FILE_PAD]
        if not problem and files != dxe_files:
            self.add(ERROR, where, f"QcomBds sees files at {list(map(hex, files))}, "
                     f"DxeCore at {list(map(hex, dxe_files))}")

    def mount_fvb(self, buf, where):
        if len(buf) < FV_HEADER_SIZE or buf[0x28:0x2C] != b"_FVH":
            return "not mounted, no _FVH signature"
        try:
            fv = parse_fv(buf, where)
        except Malformed as error:
            self.add(ERROR, where, f"inner FV header runs past the decompressed data: {error}")
            return "unknown, header reads uninitialized memory"
        alignment = max(8, (1 << ((fv.attributes >> 16) & 31)) & 0xFFFFFFFF)
        if 0x1000 % alignment:
            return f"not mounted, alignment {alignment:#x} is above the page-aligned buffer"
        if not fv.blocks:
            return "not mounted, empty block map"
        if fv.name and (fv.name in self.stock or fv.name in [other.name for other in self.mounted]):
            return "not mounted, duplicate FV device path"
        if not fv.attributes & FV_READ_STATUS:
            return "FVB only, reads are denied so no FV2"
        if fv.fs_guid not in (FFS2, FFS3):
            return "FVB only, unknown file system"
        if fv.header_length < 0x40 or fv.header_length & 1:
            self.add(BRICK, where, f"inner HeaderLength {fv.header_length:#x}: GetFwVolHeader overflows the heap "
                     "below 0x40, CalculateSum16 asserts on odd lengths")
            return "FVB only, DxeCore crashes on the header"
        if sum16(buf[:fv.header_length]):
            return "FVB only, header checksum is wrong"
        if not fv.attributes & FV_MEMORY_MAPPED and sum(n * l for n, l in fv.blocks) > fv.length:
            self.add(BRICK, where, "block map is larger than FvLength: FvCheck overflows its FV copy")
            return "FVB only, DxeCore crashes on the block map"
        try:
            _, offset, level, problem = dxe_walk(fv)
        except Malformed as error:
            level, offset, problem = BRICK, 0, f"reads past the decompressed data: {error}"
        if problem:
            self.add(level, where, f"DxeCore FvCheck at {offset:#x}: {problem}")
            return FVCHECK_FAILED
        self.mounted.append(fv)
        return MOUNTED

    def scan_file(self, fv, offset, depth, mounted):
        buf = fv.buf
        f = parse_file(buf, offset)
        where = f"{fv.where}/{short(f.name)}"
        self.files.append(f.name)
        sections, problem = parse_sections(buf, offset + f.header_size, f.end)
        names = [ui_string(s.data(buf)) for s in sections if s.type == SEC_UI]
        label = f' "{names[0]}"' if names and names[0] else ""
        self.node(depth + 1, f"FILE {f.name} {FILE_TYPES.get(f.type, hex(f.type))} size {f.size:#x}{label}")
        self.claim_name(f.name, where, "file name")
        self.check_file(f, where, depth)
        if problem and f.type != FILE_RAW:
            self.add(BRICK if mounted else ERROR, where,
                     f"bad section stream ({problem}): DxeCore IsValidSectionStream asserts on any ReadSection")
        elif not problem:
            self.check_sections(buf, f, sections, where, depth > 0, mounted)

        guided, section, abort = self.qcom_file_info(buf, f, where)
        if abort:
            self.add(ERROR, where, f"QcomBds stops scanning this FV: {abort}")
            return False
        if guided:
            self.qcom_decompress(buf, f, section, where, depth)
        return True

    def check_file(self, f, where, depth):
        if f.header_size != 0x18:
            self.add(ERROR, where, "large file header")
        if f.state != STATE_DATA_VALID:
            self.add(ERROR, where, f"state {f.state:#x} is not DATA_VALID (0xf8)")
        if depth == 0 and f.type != FILE_FV_IMAGE:
            self.add(ERROR, where, "outer FV must contain only FV_IMAGE files")
        if depth and f.type not in (FILE_FREEFORM, FILE_DRIVER):
            self.add(ERROR, where, "inner FV must contain only FREEFORM and DRIVER files")

    def check_sections(self, buf, f, sections, where, inner, mounted):
        kinds = [s.type for s in sections]
        for section in sections:
            if section.type not in SECTION_TYPES:
                self.add(ERROR, where, f"section type {section.type:#x} is not allowed")
            if section.type == SEC_UI:
                self.check_ui(ui_string(section.data(buf)), where, mounted)
            if section.type == SEC_GUIDED:
                if section.size < 0x18:
                    self.add(ERROR, where, "GUIDED section shorter than its header")
                    continue
                section_guid, data_offset, attributes = guided_header(buf, section)
                if data_offset != 0x18 or attributes != 1:
                    self.add(ERROR, where, f"GUIDED DataOffset {data_offset:#x} Attributes {attributes:#x}, "
                             "expected 0x18 and PROCESSING_REQUIRED only")
                if inner and section_guid in (LZMA, QC_ZLIB, CRC32):
                    self.add(ERROR, where, f"{RESERVED[section_guid]} inside the inner FV: decoded again by "
                             "QcomBds or DxeCore")
                elif inner:
                    self.add(ERROR, where, f"GUIDED {section_guid} has no handler: non-standard, tools cannot "
                             "parse it. Use a VERSION section as a log marker")

        if f.type == FILE_FV_IMAGE:
            if kinds != [SEC_GUIDED] or guided_header(buf, sections[0])[0] != LZMA:
                self.add(ERROR, where, "FV_IMAGE file must hold exactly one LZMA GUIDED section")
        if f.type == FILE_DRIVER:
            self.check_driver(buf, sections, where, mounted)
        if f.type == FILE_FREEFORM and inner:
            for kind in kinds:
                if kind in (SEC_PE32, SEC_DEPEX, SEC_FV_IMAGE):
                    self.add(ERROR, where, f"{SECTION_TYPES[kind]} section in a FREEFORM file")

    def check_ui(self, name, where, mounted):
        if name is None:
            self.add(BRICK if mounted else ERROR, where,
                     "UI is not an even-sized NUL-terminated CHAR16 string: StrLen runs off the section")
            return
        if not name or any(not 0x20 <= ord(char) <= 0x7E for char in name):
            self.add(ERROR, where, f"UI {name!r} must be non-empty printable ASCII")
        elif len(name) > 31:
            self.add(WARN, where, f'UI "{name}" is longer than 31 chars, QcomBds truncates it')
        if name in self.ui_names:
            self.add(ERROR, where, f'UI "{name}" is already used by {self.ui_names[name]}')
        elif name.lower() in self.stock_names:
            self.add(ERROR, where, f'UI "{name}" collides with a stock file name')
        self.ui_names.setdefault(name, where)

    def check_driver(self, buf, sections, where, mounted):
        kinds = [s.type for s in sections]
        if kinds.count(SEC_PE32) != 1 or any(kind in (0x01, SEC_GUIDED) for kind in kinds):
            self.add(BRICK if mounted else ERROR, where, "DRIVER needs one top-level PE32 and no encapsulation: "
                     "FvSimpleFileSystem asserts otherwise")
            return
        if kinds.count(SEC_DEPEX) != 1 or kinds.count(SEC_UI) > 1 \
                or any(kind not in (SEC_DEPEX, SEC_PE32, SEC_UI, SEC_VERSION) for kind in kinds):
            self.add(ERROR, where, "DRIVER must be DXE_DEPEX + PE32 + optional UI/VERSION")
        for section in sections:
            data = section.data(buf)
            if section.type == SEC_DEPEX:
                problem = check_depex(data)
                if problem:
                    self.add(ERROR, where, f"DEPEX {data.hex()}: {problem}")
                elif data != b"\x06\x08":
                    self.add(WARN, where, f"DEPEX is not TRUE: {data.hex()}")
            if section.type == SEC_PE32:
                problem = check_pe32(data)
                if problem:
                    self.add(ERROR, where, f"PE32: {problem}")

    def qcom_file_info(self, buf, f, where):
        guided, last_data = False, None
        section = f.offset + f.header_size
        while section < f.end:
            size, header = u24(buf, section), 4
            if size == 0xFFFFFF:
                size, header = u32(buf, section + 4), 8
            kind = u8(buf, section + 3)
            if kind in QCOM_DATA_SECTIONS:
                guided |= kind == SEC_GUIDED
                last_data = section
            elif kind == SEC_UI:
                self.qcom_ui(buf, section + header, where)
            elif kind == 0xF0:
                return guided, last_data, "section type 0xF0"
            elif kind not in (SEC_TE, SEC_DEPEX):
                self.log.append(f"Unknown section type - {kind:X}")
            step = (size + 3) & 0xFFFFFFFC
            if not step:
                return guided, last_data, "section size rounds up to 0"
            section += step
        return guided, last_data, None

    def qcom_ui(self, buf, source, where):
        if source & 1:
            self.add(BRICK, where, "UI string is not 2-byte aligned: SafeString.c ASSERT")
            return
        chars = []
        for index in range(0x20):
            if source + 2 * index + 2 > len(buf):
                self.add(ERROR, where, "UI string runs past the buffer: StrnLenS reads unknown memory")
                break
            char = u16(buf, source + 2 * index)
            if not char:
                break
            chars.append(char)
        if any(char >= 0x100 for char in chars[:0x1F]):
            self.add(BRICK, where, "UI char >= 0x100 in the first 31: SafeString.c:2749 ASSERT")

    def qcom_decompress(self, buf, f, section, where, depth):
        if u8(buf, section + 3) != SEC_GUIDED:
            self.add(ERROR, where, "GUIDED section is not the last data section, QcomBds skips it")
            return
        size = u24(buf, section)
        if size == 0xFFFFFF:
            size, section_guid, data_offset = u32(buf, section + 4), guid(buf, section + 8), u16(buf, section + 0x1C)
        else:
            section_guid, data_offset = guid(buf, section + 4), u16(buf, section + 0x14)
        if section_guid not in (LZMA, QC_ZLIB):
            self.log.append("Decompress GetInfo Failed - Unsupported")
            return
        if section_guid == QC_ZLIB:
            self.add(ERROR, where, "QC zlib section: not modeled by this checker")
            return
        source_size = (size - data_offset) & 0xFFFFFFFF
        if source_size < 13:
            self.add(BRICK, where, f"LZMA payload is {source_size} bytes: LzmaDecompress.c:146 ASSERT")
            return
        payload = buf[section + data_offset:section + data_offset + source_size]
        if len(payload) != source_size:
            self.add(ERROR, where, "LZMA payload runs past the buffer")
            return
        decoded_size = u64(payload, 5)
        if decoded_size > 0xFFFFFFFF:
            self.log.append("Decompress GetInfo Failed - Unsupported")
            self.add(ERROR, where, "LZMA header has no real size (> 4 GiB)")
            return

        if f.name in self.slots or f.name in RESERVED or f.name in self.stock:
            self.log.append(f"Error: [AllocateDecompressFvInfo] Potential Duplicate entry {f.name} Status= 0x0")
            self.add(ERROR, where, "decompress slot GUID already exists: QcomBds overwrites that entry")
        else:
            self.slots.append(f.name)

        props = payload[0]
        if props > 224:
            self.log += ["Decompress Failed - Invalid Parameter", f"ERROR: DecompressThreadEntry failed for {f.name}"]
            self.add(ERROR, where, f"LZMA props byte {props:#x} is invalid")
            return
        lc, lp = props % 9, props // 9 % 5
        probs = 2 * ((0x300 << (lc + lp)) + 0x7C0)
        if probs > LZMA_SCRATCH:
            self.add(BRICK, where, f"LZMA lc+lp = {lc + lp} needs {probs:#x} bytes of a {LZMA_SCRATCH:#x} "
                     "scratch: SzAlloc ASSERT")
            return
        output, problem = lzma_decode(payload, decoded_size)
        if problem:
            self.log += ["Decompress Failed - Invalid Parameter", f"ERROR: DecompressThreadEntry failed for {f.name}"]
            self.add(ERROR, where, f"LZMA: {problem}")
            return
        self.lzma_payloads.append((where, payload, output))
        self.node(depth + 2, f"LZMA {source_size:#x} -> {decoded_size:#x} bytes, decompress slot {len(self.slots)}")

        if decoded_size < 8 + FV_HEADER_SIZE or output[0x30:0x34] != b"_FVH":
            self.add(ERROR, where, "no FV at +8 of the decompressed data")
            return
        if output[:4] != b"\x04\x00\x00\x19" or output[7] != SEC_FV_IMAGE or u24(output, 4) != decoded_size - 4:
            self.add(ERROR, where, "decompressed data must be RAW(4) + FV_IMAGE section wrapping the rest")
        inner = output[8:]
        if u64(inner, 0x20) != len(inner):
            self.add(ERROR, where, f"inner FvLength {u64(inner, 0x20):#x} != decompressed FV size {len(inner):#x}")
        reason = self.scan_fv(inner, decoded_size, where, depth + 2, self.mount_fvb(inner, where))
        if reason:
            self.add(ERROR, where, f"QcomBds cannot parse the inner FV: {reason}")


def load_stock(paths):
    stock = {}
    for path in paths:
        if not path.exists():
            continue
        for line in path.read_text(errors="replace").splitlines():
            name = line.split(",", 1)[1].strip() if path.suffix == ".csv" and "," in line else ""
            for match in GUID_RE.finditer(line):
                if name or match.group().upper() not in stock:
                    stock[match.group().upper()] = name or f"GUID from {path.name}"
    return stock


def run_tool(args, cwd):
    return subprocess.run([str(arg) for arg in args], cwd=cwd, capture_output=True, text=True)


def cross_check_lzma(checker):
    tool = BIN / "LzmaCompress"
    if not tool.exists():
        checker.add(WARN, "LzmaCompress", f"{tool} not found, EDK2 decode cross-check skipped")
        return
    with tempfile.TemporaryDirectory() as tmp:
        source, target = pathlib.Path(tmp, "in.lzma"), pathlib.Path(tmp, "out.bin")
        for where, payload, output in checker.lzma_payloads:
            source.write_bytes(payload)
            target.unlink(missing_ok=True)
            result = run_tool([tool, "-d", "-q", "-o", target, source], tmp)
            if result.returncode or not target.exists() or target.read_bytes() != output:
                checker.add(ERROR, where, f"EDK2 LzmaDecode disagrees with liblzma: {result.stdout.strip()}")


def cross_check_volinfo(checker, image):
    tool = BIN / "VolInfo"
    if not tool.exists():
        checker.add(WARN, "VolInfo", f"{tool} not found, EDK2 parse cross-check skipped")
        return
    with tempfile.TemporaryDirectory() as tmp:
        fv = pathlib.Path(tmp, "outer.fv")
        fv.write_bytes(image[:u64(image, 0x20)])
        pathlib.Path(tmp, "GuidedSectionTools.txt").write_text(f"{LZMA} LZMA {BIN / 'LzmaCompress'}\n")
        result = run_tool([tool, fv], tmp)
    lines = (result.stdout + result.stderr).splitlines()
    files = [line.split()[2].upper() for line in lines if line.startswith("File Name:")]
    files = [name for name in files if name != PAD_NAME]
    errors = [line.strip() for line in lines if "ERROR" in line or "WARNING" in line]
    if errors:
        checker.add(ERROR, "VolInfo", "; ".join(errors))
    if files != checker.files:
        checker.add(ERROR, "VolInfo", f"file list differs: {files}")


def cross_check_uefiextract(checker, image):
    tool = shutil.which("uefiextract") or shutil.which("UEFIExtract")
    if not tool:
        checker.add(WARN, "UEFIExtract", "uefiextract not found, cross-check skipped")
        return
    with tempfile.TemporaryDirectory() as tmp:
        copy = pathlib.Path(tmp, "toolsfv.img")
        copy.write_bytes(image)
        result = run_tool([tool, copy, "report"], tmp)
        report_path = pathlib.Path(tmp, "toolsfv.img.report.txt")
        report = report_path.read_text() if report_path.exists() else ""
    benign = "parse: not a single Volume Top File is found, the image may be corrupted"
    for message in result.stdout.splitlines():
        if message.strip() and message.strip() != benign:
            checker.add(ERROR, "UEFIExtract", message.strip())
    volumes, files = [], []
    for row in report.splitlines()[1:]:
        columns = [column.strip() for column in row.split("|")]
        match = GUID_RE.search(columns[5]) if len(columns) > 5 else None
        if match and columns[0] == "Volume":
            volumes.append(match.group().upper())
        if match and columns[0] == "File" and columns[1] != "Pad":
            files.append(match.group().upper())
    if volumes != checker.volumes or files != checker.files:
        checker.add(ERROR, "UEFIExtract", f"tree differs: volumes {volumes}, files {files}")


def main():
    parser = argparse.ArgumentParser(description="Check that a toolsfv image mounts safely through QcomBds")
    parser.add_argument("image", type=pathlib.Path)
    parser.add_argument("--partition-size", type=lambda value: int(value, 0), default=PARTITION_SIZE)
    parser.add_argument("--max-slots", type=int, default=1, help="decompress slots the image may take")
    parser.add_argument("--stock", type=pathlib.Path, nargs="*", default=STOCK_LISTS,
                        help="UEFIExtract reports / GUID CSVs of stock FVs, their GUIDs must not be reused")
    parser.add_argument("--no-tools", action="store_true", help="skip the LzmaCompress/VolInfo/UEFIExtract runs")
    args = parser.parse_args()

    image = args.image.read_bytes()
    checker = Checker(load_stock(args.stock), args.max_slots)
    if not checker.stock:
        checker.add(WARN, "stock", "no stock GUID lists found, collision checks are off")
    checker.check_image(image, args.partition_size)
    if not args.no_tools and checker.volumes:
        cross_check_lzma(checker)
        cross_check_volinfo(checker, image)
        cross_check_uefiextract(checker, image)

    print(args.image)
    print("\n".join(checker.tree))
    print("\nPredicted QcomBds log:")
    print("\n".join(f"  {line}" for line in checker.log))
    print(f"\nMounted: {', '.join(fv.name for fv in checker.mounted) or 'nothing'}; "
          f"decompress slots: {len(checker.slots)}/{args.max_slots}\n")
    for level, where, message in checker.findings:
        print(f"{level:5} {where}: {message}")
    bad = [finding for finding in checker.findings if finding[0] != WARN]
    bricks = sum(finding[0] == BRICK for finding in bad)
    print(f"\n{'DO NOT FLASH' if bad else 'OK'}: {bricks} brick, {len(bad) - bricks} error, "
          f"{len(checker.findings) - len(bad)} warning")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
