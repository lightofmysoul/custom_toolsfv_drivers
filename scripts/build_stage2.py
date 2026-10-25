#!/usr/bin/env python3
import argparse
import pathlib

import build_stage1 as stage1
import build_stage1_5 as stage1_5

DRIVER_EFI = stage1_5.EDK2_OUT / "ToolsFvMarkerDxe.efi"
DRIVER_FILE = "6B2349EC-AFE2-400B-BA2A-693FBC7B3B80"


def build(work, driver_efi):
    return stage1_5.tools_fv(work, stage1_5.driver_ffs(work, driver_efi, DRIVER_FILE, "ToolsFvMarkerDxe"))


def main():
    parser = argparse.ArgumentParser(description="Build the stage-2 toolsfv image: marker + marker driver")
    parser.add_argument("--out", type=pathlib.Path, default=stage1.ROOT / "build/stage2")
    args = parser.parse_args()

    stage1_5.build_drivers()
    stage1.write_image(build(stage1.work_dir(args.out), DRIVER_EFI), args.out / "toolsfv_stage2.img")


if __name__ == "__main__":
    main()
