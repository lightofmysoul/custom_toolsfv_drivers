#!/usr/bin/env python3
import argparse
import os
import pathlib
import shlex
import subprocess

import build_stage1 as stage1

ROOT = stage1.ROOT
EDK2 = ROOT / "tools/edk2"
EDK2_OUT = ROOT / "build/edk2/RELEASE_CLANGDWARF/AARCH64"
DRIVER_EFI = EDK2_OUT / "ToolsFvNullDxe.efi"
DRIVER_FILE = "91AA04F5-73E6-45B2-BE09-ABE3F32AF9BB"
TOOLS_FV_NAME = "C4BE3B58-1C19-4881-B101-8D02FCE6708B"
DEPEX_TRUE = b"\x06\x08"


def build_drivers():
    env = dict(os.environ, WORKSPACE=str(ROOT), PACKAGES_PATH=f"{ROOT}:{EDK2}",
               EDK_TOOLS_PATH=str(EDK2 / "BaseTools"), CONF_PATH=str(EDK2 / "Conf"))
    env.setdefault("CLANGDWARF_BIN", "/usr/lib/llvm/23/bin/")
    command = (f"source {shlex.quote(str(EDK2 / 'edksetup.sh'))} >/dev/null && "
               "build -q -a AARCH64 -t CLANGDWARF -b RELEASE -p ToolsFvPkg/ToolsFvPkg.dsc")
    subprocess.run(["bash", "-c", command], cwd=ROOT, env=env, check=True)


def driver_ffs(work, driver_efi, file_guid, ui_name):
    depex = work / "driver.depex"
    depex.write_bytes(DEPEX_TRUE)
    return stage1.genffs(work / "driver.ffs", "EFI_FV_FILETYPE_DRIVER", file_guid, [
        stage1.gensec(work / "driver_depex.sec", [depex], "-s", "EFI_SECTION_DXE_DEPEX"),
        stage1.gensec(work / "driver_pe32.sec", [driver_efi], "-s", "EFI_SECTION_PE32"),
        stage1.gensec(work / "driver_ui.sec", [], "-s", "EFI_SECTION_USER_INTERFACE", "-n", ui_name),
    ])


def tools_fv(work, driver):
    inner_fv = stage1.genfv(work / "inner.fv", TOOLS_FV_NAME, [stage1.marker(work), driver])
    return stage1.package(work, inner_fv)


def build(work, driver_efi):
    return tools_fv(work, driver_ffs(work, driver_efi, DRIVER_FILE, "ToolsFvNullDxe"))


def main():
    parser = argparse.ArgumentParser(description="Build the stage-1.5 toolsfv image: marker + idle null driver")
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "build/stage1_5")
    args = parser.parse_args()

    build_drivers()
    stage1.write_image(build(stage1.work_dir(args.out), DRIVER_EFI), args.out / "toolsfv_stage1_5.img")


if __name__ == "__main__":
    main()
