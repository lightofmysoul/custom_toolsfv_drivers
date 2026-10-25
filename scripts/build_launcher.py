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
DRIVER_EFI = EDK2_OUT / "ToolsFvLauncherDxe.efi"
DRIVER_FILE = "5CB166DE-B0E1-4448-B043-7A0D34AB99B8"
TOOLS_FV_NAME = "C4BE3B58-1C19-4881-B101-8D02FCE6708B"
DEPEX_TRUE = b"\x06\x08"


def build_edk2():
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


def build(work, driver_efi):
    driver = driver_ffs(work, driver_efi, DRIVER_FILE, "ToolsFvLauncherDxe")
    inner_fv = stage1.genfv(work / "inner.fv", TOOLS_FV_NAME, [stage1.marker(work), driver])
    return stage1.package(work, inner_fv)


def main():
    parser = argparse.ArgumentParser(description="Build ToolsFvPkg and the toolsfv image: marker + payload launcher")
    parser.add_argument("--out", type=pathlib.Path, default=ROOT / "build/launcher")
    args = parser.parse_args()

    build_edk2()
    stage1.write_image(build(stage1.work_dir(args.out), DRIVER_EFI), args.out / "toolsfv_launcher.img")


if __name__ == "__main__":
    main()
