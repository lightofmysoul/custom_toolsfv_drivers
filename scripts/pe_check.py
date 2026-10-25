import struct

APPLICATION = 10
BOOT_SERVICE_DRIVER = 11
MAX_IMAGE_SIZE = 16 << 20
SCN_CODE = 0x20
SCN_EXECUTE = 0x20000000
DIR_IMPORT = 1
DIR_SECURITY = 4
DIR_RELOC = 5
DIR_DEBUG = 6
DIR_TLS = 9


class PeError(ValueError):
    pass


def need(condition, message):
    if not condition:
        raise PeError(message)


def check(data, subsystems, max_file_size):
    try:
        return checked(data, subsystems, max_file_size)
    except struct.error as error:
        raise PeError(f"truncated: {error}") from None


def checked(data, subsystems, max_file_size):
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
