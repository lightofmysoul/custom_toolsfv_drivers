# toolsfv launcher

Run your own UEFI application on the Samsung Galaxy XR (SM-I610) on
every boot, inside the boot firmware, before ABL and Android.

QcomBds mounts the `toolsfv` partition on every boot without verifying
it and dispatches its drivers in a QUEST "quest boot", scheduled
through `logfs:\quest_param`. The launcher is a small DXE driver for
that partition. In a quest boot it checks the keys and the `misc`
BCB, loads `logfs:\payload.efi`, schedules the next quest boots and
starts it, printing its progress to the UEFI console. If the
application returns, the boot goes on through ABL. Normal boots run
nothing. `scripts/tefi.py` installs an application and schedules the
first quest boot from Linux on the headset.

Research notes, internals and history: [docs/RESEARCH.md](docs/RESEARCH.md).

## Requirements

- Galaxy XR on firmware I610UEU2AZCI (the only tested version).
- Linux on the headset with root, Python 3, `fsck.fat`.
- Build host: the `tools/edk2` submodule, clang and lld of the same
  LLVM version, Python 3, `make`; `uefiextract` and the stock FV
  lists in `../firmware/azci/UEFI` for a full image check.
- For `LINUXBOOT` also `llvm-strip` of that LLVM, `lz4`, `zstd`,
  `fdtget` (dtc) and `tar` with xz and bzip2, and internet access
  once: `build_busybox.py` downloads busybox and Bootlin's musl
  toolchain.

## Build

```
git submodule update --init tools/edk2
git -C tools/edk2 submodule update --init --depth 1 \
    BaseTools/Source/C/BrotliCompress/brotli \
    MdePkg/Library/BaseFdtLib/libfdt \
    MdePkg/Library/MipiSysTLib/mipisyst \
    MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
make -C tools/edk2/BaseTools
scripts/build_launcher.py
scripts/check_toolsfv.py build/launcher/toolsfv_launcher.img
sha256sum build/launcher/toolsfv_launcher.img
```

`build/` holds only what the scripts make and can be deleted. Set
`CLANGDWARF_BIN` if LLVM is not in `/usr/lib/llvm/23/bin/`. The image is
`build/launcher/toolsfv_launcher.img`; an example application is
`build/edk2/RELEASE_CLANGDWARF/AARCH64/HelloPayload.efi`. Only flash an
image the checker passes, by the sha256 printed here: the mount runs on
every boot, before Android and download mode, so a bad image can make
the headset unbootable.

## Install the launcher (once)

Copy `scripts/tefi.py`, `scripts/flash_toolsfv.py` and the image to the
headset's root filesystem (not `/tmp`: backups are 64 MiB each):

```
sudo dd if=/dev/disk/by-partlabel/toolsfv of=original_toolsfv.img
sha256sum original_toolsfv.img
sudo ./flash_toolsfv.py toolsfv_launcher.img --image-sha256 <from the build> --current-sha256 <original>
sudo ./tefi.py --status
```

`--image-sha256` is the build host's, so a copy that changed on the
way isn't written. Keep `original_toolsfv.img` (ours are in
`original_images/azci/`).
`--status` must say `toolsfv: launcher`.

## Run an application

```
sudo ./tefi.py --install app.efi
sudo reboot
sudo ./tefi.py --status
```

`--install` checks the image, backs up logfs to `tefi_backups/`, then
copies the image to `logfs:\payload.efi` and arms one quest boot.
Each time the launcher starts the application it arms 3 quest boots
again, so the application runs on every boot until `--uninstall`.
`--status` shows the launcher's lines from `/proc/last_kmsg`:

```
toolsfv: launcher at 0xBC550000, counter 0x2FA631B, reset reason 0x41 -> 0x0 (Success)
toolsfv: keys 0x00 (Success), misc command "" (Success), reset reason before quest 0x14
toolsfv: payload.efi: 16384 bytes, crc32 0x86DB17D2
toolsfv: quest_param re-armed for 3 quest boots (Success)
toolsfv: payload loaded at 0xBEB98000, 0x4000 bytes, starting
toolsfv: payload returned Success
toolsfv: reset reason 0x14 written back (Success)
```

The application's lines with `toolsfv: ` are there too. `--status`
only shows the current boot's lines, so check before the next reboot.
`--dry-run` checks everything and writes nothing. If a write fails,
`tefi.py` says `WAS WRITTEN` and prints the `--restore` command for
its backup.

## Skip the application

Hold VolUp while the headset starts: the launcher doesn't start the
application and the boot goes on through ABL. Any keys with VolUp or
VolDown do the same, so Odin (VolUp+VolDown) and recovery
(VolUp+Power) work as before; only VolDown+Power is left to the
application. A command in the `misc` BCB (recovery, an update) skips
it too. Neither a skipped boot nor a missing or broken `payload.efi`
re-arms: after 3 such boots in a row the headset boots normally until
the next `--install`. Whenever the application doesn't start
or returns, the launcher writes the original reset reason back, so
ABL boots as it would without toolsfv.

## Boot Linux

`ToolsFvPkg/Payloads/LinuxBoot` is a boot manager for the `LINUXBOOT`
partition (FAT on `sde45`): it boots kernels through their EFI stub
and starts other applications.

- `\loader\entries\*.conf`: Boot Loader Spec entries with `title`,
  `version`, `sort-key`, `linux`, `initrd` (repeatable), `devicetree`,
  `options` and `efi`. `linux` boots through the EFI stub (`.lzma` is
  unpacked) and needs `devicetree`: a DTB, used as it is, or a
  directory of base trees (`.dtb`) and board overlays (`.dtbo`), from
  which LinuxBoot builds the tree ABL would: the base for this SoC, the
  overlay for this board revision and the hypervisor's overlays. Its
  `options` lines, joined, are the command line (up to 2047
  characters, quotes closed), plus the panel and board options that
  ABL would add and the KeyMint levels for `/data`, unless the entry
  sets them ([docs/LINUXBOOT_HACKS.md](docs/LINUXBOOT_HACKS.md)); if
  they don't fit, the entry fails. `efi` starts
  another application, with `DeviceHandle` and `FilePath` pointing to
  its file and `options` as its load options. Entries
  with a `sort-key` come first, then the newest `version`, compared
  like systemd-boot does (`6.12~rc1` is older than `6.12`).
- `\loader\loader.conf`: `default`, a pattern on the entry name (the
  first match, otherwise the first entry; `ubuntu-*` is the newest
  Ubuntu), and `linuxboot-log yes` for `logfs:\linuxboot.log`.
- `\loader\oneshot`: an entry name, `android` (straight to ABL) or
  `menu`. It is deleted before it is used, so a kernel that hangs or
  resets leaves the next boot to the default.
- The menu: hold VolDown+Power while the headset starts and let go
  when it shows (held about 8 s they reset the PMIC), or the one-shot
  `menu`. Both eyes show the entries' titles (with the version where
  titles repeat) and Android; VolUp/VolDown move, Power boots the
  choice like a one-shot entry.
  Opened with the keys it waits for a choice; the one-shot `menu`
  boots on after 60 s unless a key is pressed. After 2 min without a
  key both panels go black until the next one.

It tries the one-shot entry, then the default entry, and otherwise
returns to ABL. The KeyMint root of
trust and levels come from `vbmeta` at boot, so an Android update
needs no rebuild. The root of trust is sent once, for the first
kernel that loads, and ABL
can't send it again: if that kernel's EFI stub returns, the next
entries boot with it, and when nothing boots the payload writes the
one-shot `android` and resets instead of returning.

```
sudo ./tefi.py --install LinuxBootPayload.efi
```

`scripts/build_efi_stub.py` makes a tree to copy onto `LINUXBOOT`
from a `galaxyxr_defconfig` build of the Samsung kernel tree in
`out/galaxyxr`: `RELEASE/Image.lzma`, `initrd` and `dtbs` (the
build's base trees and board overlays; `RELEASE` is the kernel
release) and an entry for them in `loader/entries`. Its command line
is the base trees' `bootargs` and the static options that Android's
`vendor_boot` and ABL add, at most 1535 characters so that
LinuxBoot's own fit. The initrd's `/init`
loads the first-stage modules, writes the kernel log to
`logfs:\kernel.log` and reboots, which boots it again: hold VolUp
for a normal boot and `--uninstall` there. With busybox it gives a
shell over USB instead, and
`--rootimg` adds an entry that boots Ubuntu from `/data`, see
[docs/SHELL.md](docs/SHELL.md). Which modules load when comes from
the kernel tree (`Documentation/galaxyxr/samsung-build`), as in
Qualcomm's build: `modules.list.anorak` in the first stage, all others
in the second, none of `modules.vendor_blocklist.anorak`.

## Uninstall

`sudo ./tefi.py --uninstall` removes the application and disarms. The
launcher does nothing without a quest boot; to remove it, flash
`original_toolsfv.img` back with `flash_toolsfv.py`.

## Writing applications

An AArch64 PE32+ UEFI application (or boot service driver),
relocatable, no imports, up to 4 MiB; see `ToolsFvPkg/Payloads/Hello`
and list new modules in `ToolsFvPkg/ToolsFvPkg.dsc`.
`ToolsFvPkg/Payloads/GopProbe` is the reference for the display and
the keys: it logs the GOP, draws an alignment target in both eyes
(VolUp/VolDown move it, Power ends) and then chainloads
`LINUXBOOT:\linuxboot.efi` (put a copy of the LinuxBoot payload
there), so the boot still ends in Linux.

- It runs in DXE before ABL, with all boot services: QcomBds.efi
  `BdsConnectAllDrivers` 0x12e3c dispatches the launcher, which starts
  the application.
- Print with `gST->ConOut`; the text goes to the UEFI log.
- Loaded from memory: no DeviceHandle, FilePath or LoadOptions.
- Don't call ExitBootServices unless you never return.
- It runs on every boot: a crash resets and runs it again, a hang
  needs a forced power-off. Hold VolUp at power-on to get out.
- Returning goes on to ABL in the same boot. Before that, wait until
  no key is held and `Reset` ConIn (ABL reads the keys once right
  after), and close every event and protocol you created: the
  application is unloaded when it returns.
- VolDown+Power reaches the application, for a menu for example.
  Held for about 8 s it resets the PMIC.
- Keys: one ConIn event per press, no `Reset` needed; the ScanCode is
  0x1 for VolUp, 0x2 for VolDown, 0x80 for Power.
- The GOP draws on the left panel, DisplayDxe's extension
  `SecondaryBlt` (GOP+0x28) on the right one. The same picture centered
  on both panels doesn't fuse: put each eye's copy 324 px toward the
  nose, as ABL's boot logo does.

## Tests

`scripts/test_check_toolsfv.py` and `scripts/test_init.py` (needs user
namespaces and `strace`) on the build host, and the boot manager's sources against
fakes (needs `dtc`; the vbmeta part needs the `vbmeta` and `dtbo`
partitions and `androidboot.vbmeta.digest` from `/proc/bootconfig` as
`vbmeta.digest`, this firmware's in `testdata/azci/`):

```
L=tools/edk2/MdePkg/Library/BaseFdtLib/libfdt/libfdt
gcc -Wno-discarded-qualifiers -fshort-wchar -DEFIAPI= -I tools/edk2/MdePkg/Include \
    -I tools/edk2/MdePkg/Include/X64 -I ToolsFvPkg/Payloads/LinuxBoot -I $L -o build/test_boot_manager \
    scripts/test_boot_manager.c scripts/test_fdt_lib.c $L/fdt*.c
build/test_boot_manager testdata/azci/vbmeta.img testdata/azci/dtbo.img testdata/azci/vbmeta.digest
```

On the headset (copies and loop devices only):

```
gcc -O2 -o test_launcher_dxe test_launcher_dxe.c
./test_launcher_dxe ToolsFvLauncherDxe.efi HelloPayload.efi
sudo ./test_tefi.py HelloPayload.efi toolsfv_launcher.img
```
