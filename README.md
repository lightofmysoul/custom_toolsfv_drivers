# toolsfv launcher

Run your own UEFI application on the Samsung Galaxy XR (SM-I610) once,
inside the boot firmware, before ABL and Android.

QcomBds mounts the `toolsfv` partition on every boot without verifying
it and dispatches its drivers in a QUEST "quest boot", scheduled
through `logfs:\quest_param`. The launcher is a small DXE driver for
that partition. In a quest boot it loads `logfs:\payload.efi`, renames
it to `payload.ran` so it runs at most once, starts it and logs to
`logfs:\toolsfv.log`; then the boot continues normally. Normal boots
run nothing. `scripts/tefi.py` installs an application and schedules
the quest boot from Linux on the headset.

Research notes, internals and history: [docs/RESEARCH.md](docs/RESEARCH.md).

## Requirements

- Galaxy XR on firmware I610UEU2AZCI (the only tested version).
- Linux on the headset with root, Python 3, `fsck.fat`.
- Build host: the `tools/edk2` submodule, clang and lld of the same
  LLVM version, Python 3; `uefiextract` and the stock FV lists in
  `../firmware/azci/UEFI` for a full image check.

## Build

```
git submodule update --init tools/edk2
git -C tools/edk2 submodule update --init --depth 1 \
    BaseTools/Source/C/BrotliCompress/brotli \
    MdePkg/Library/MipiSysTLib/mipisyst \
    MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
make -C tools/edk2/BaseTools
scripts/build_launcher.py
scripts/check_toolsfv.py build/launcher/toolsfv_launcher.img
```

Set `CLANGDWARF_BIN` if LLVM is not in `/usr/lib/llvm/23/bin/`. The
image is `build/launcher/toolsfv_launcher.img`; an example application
is `build/edk2/RELEASE_CLANGDWARF/AARCH64/HelloPayload.efi`. Only flash
an image the checker passes: the mount runs on every boot, before
Android and download mode, so a bad image can make the headset
unbootable.

## Install the launcher (once)

Copy `scripts/tefi.py`, `scripts/flash_toolsfv.py` and the image to the
headset's root filesystem (not `/tmp`: backups are 64 MiB each):

```
sudo dd if=/dev/disk/by-partlabel/toolsfv of=original_toolsfv.img
sha256sum toolsfv_launcher.img original_toolsfv.img
sudo ./flash_toolsfv.py toolsfv_launcher.img --image-sha256 <image> --current-sha256 <original>
sudo ./tefi.py --status
```

Keep `original_toolsfv.img` (ours are in `original_images/azci/`).
`--status` must say `toolsfv: launcher`.

## Run an application

```
sudo ./tefi.py --install app.efi
sudo reboot
sudo ./tefi.py --status
```

`--install` checks the image, backs up logfs to `tefi_backups/`, then
copies the image to `logfs:\payload.efi` and arms one quest boot.
`--status` shows the end of `toolsfv.log`:

```
toolsfv launcher: image 0xBC551000, reset reason 0x41 -> 0x0 (Success)
payload.efi: 16384 bytes, crc32 0x054DC928, renamed to payload.ran
payload loaded at 0xBEB96000, 0x4000 bytes, starting
payload returned Success, exit data 212 bytes
hello from payload: EL1, firmware Qualcomm Technologies, Inc. 0x60260330, UEFI 0x00020046, ConOut Success
```

Console output of the application is in `/proc/last_kmsg`. To run it
again, `--install` again. `--dry-run` checks everything and writes
nothing. If a write fails, `tefi.py` says `WAS WRITTEN` and prints the
`--restore` command for its backup.

## Uninstall

`sudo ./tefi.py --uninstall` removes the application and disarms. The
launcher does nothing without a quest boot; to remove it, flash
`original_toolsfv.img` back with `flash_toolsfv.py`.

## Writing applications

An AArch64 PE32+ UEFI application (or boot service driver),
relocatable, no imports, up to 4 MiB; see `ToolsFvPkg/Payloads/Hello`
and list new modules in `ToolsFvPkg/ToolsFvPkg.dsc`.

- It runs in DXE before ABL, with all boot services: QcomBds.efi
  `BdsConnectAllDrivers` 0x12e3c dispatches the launcher, which starts
  the application.
- `gST->ConOut` text goes to the UEFI log. Exit data from
  `gBS->Exit` (a CHAR16 string, up to 16 KiB) goes to `toolsfv.log`;
  keep it in a static buffer, this firmware copies it.
- Loaded from memory: no DeviceHandle, FilePath or LoadOptions.
- Don't call ExitBootServices.
- A crash resets into a normal boot; a hang needs a forced power-off.
  It never runs twice.

After a quest boot, Android once didn't hand over to Ubuntu; a reboot
from the Android shell fixed it.

## Tests

`scripts/test_check_toolsfv.py` on the build host. On the headset
(copies and loop devices only):

```
gcc -O2 -o test_launcher_dxe test_launcher_dxe.c
./test_launcher_dxe ToolsFvLauncherDxe.efi HelloPayload.efi
sudo ./test_tefi.py HelloPayload.efi toolsfv_launcher.img
```
