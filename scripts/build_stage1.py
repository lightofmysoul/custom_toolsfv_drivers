#!/usr/bin/env python3
import argparse
import pathlib
import shutil
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
BIN = ROOT / "tools/edk2/BaseTools/Source/C/bin"

LZMA_GUID = "EE4E5898-3914-4259-9D6E-DC7BD79403CF"
OUTER_FV_NAME = "3F30EA18-7B50-4AEE-AD70-060E211165C4"
INNER_FV_NAME = "DCA4A8AA-2357-4FBD-A765-F9266FBB8DDB"
FV_IMAGE_FILE = "C68903B5-22CE-4212-B641-553D8128E925"
MARKER_FILE = "A4F06BC7-AA5B-49B2-856A-0833AF601DDA"

PARTITION_SIZE = 0x200000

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


def marker(work):
    marker_raw = work / "marker.raw"
    marker_raw.write_bytes(b"galaxy_xr toolsfv stage1 marker\n")
    return genffs(work / "marker.ffs", "EFI_FV_FILETYPE_FREEFORM", MARKER_FILE, [
        gensec(work / "marker_raw.sec", [marker_raw], "-s", "EFI_SECTION_RAW"),
        gensec(work / "marker_version.sec", [], "-s", "EFI_SECTION_VERSION", "-j", "1", "-n", "stage1"),
        gensec(work / "marker_ui.sec", [], "-s", "EFI_SECTION_USER_INTERFACE",
               "-n", "ToolsFvStage1Marker"),
    ])


def package(work, inner_fv):
    fv_section = gensec(work / "inner_fv.sec", [inner_fv], "-s", "EFI_SECTION_FIRMWARE_VOLUME_IMAGE")
    payload = gensec(work / "payload.sec", [fv_section], "--sectionalign", "8")
    compressed = work / "payload.lzma"
    run(BIN / "LzmaCompress", "-e", "-o", compressed, payload)
    guided = gensec(work / "guided.sec", [compressed], "-s", "EFI_SECTION_GUID_DEFINED",
                    "-g", LZMA_GUID, "-r", "PROCESSING_REQUIRED")
    fv_image = genffs(work / "fv_image.ffs", "EFI_FV_FILETYPE_FIRMWARE_VOLUME_IMAGE",
                      FV_IMAGE_FILE, [guided])

    return genfv(work / "outer.fv", OUTER_FV_NAME, [fv_image])


def build(work):
    return package(work, genfv(work / "inner.fv", INNER_FV_NAME, [marker(work)]))


def work_dir(out):
    work = out / "work"
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    return work


def write_image(outer_fv, image):
    outer = outer_fv.read_bytes()
    if len(outer) > PARTITION_SIZE:
        raise SystemExit(f"FV is {len(outer):#x} bytes, partition is {PARTITION_SIZE:#x}")

    image.write_bytes(outer + bytes(PARTITION_SIZE - len(outer)))
    print(f"{image}: FV {len(outer):#x} bytes, padded to {PARTITION_SIZE:#x}")


def main():
    parser = argparse.ArgumentParser(description="Build the stage-1 (mount-only) toolsfv image")
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "build/stage1")
    args = parser.parse_args()

    write_image(build(work_dir(args.out)), args.out / "toolsfv_stage1.img")


if __name__ == "__main__":
    main()
