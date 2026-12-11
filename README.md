# custom toolsfv drivers

Write your own DXE drivers that run on the Samsung Galaxy XR before
the firmware's Android Bootloader (ABL) as part of QUEST system.

It was tested only on I610UEU1AYIA and I610UEU2AZCI firmware.

## Launcher driver example

The launcher example is a small DXE driver. It starts a UEFI
application placed at `logfs:\payload.efi`.

The driver performs the necessary bookkeeping: before starting the
application, it schedules the next quest launch by updating
`logfs:\quest_param`, so the driver is called again on the next boot.

If there is no application to load, or if any buttons other than
VolDown + Power are pressed, the driver returns to the ordinary
Android boot path.

Since the driver schedules 3 launches in `logfs:\quest_param`, QUEST
stops calling the driver once it has been skipped via button presses
3 times in a row.

## Launcher application examples

`ToolsFvPkg/Payloads` has example applications.

| Application | Purpose |
|---|---|
| `Hello` | prints a line and returns |
| `GopProbe` | draws some squares in stereo mode and has interactive bars |
| `UsbProbe` | starts the USB host controller and logs USB devices and volumes |
| `Crash` | writes to address 0 |
| `Hang` | loops forever |
| `XrBoot` | boots Linux, see [XrBoot](docs/XrBoot.md) |

## Writing applications for the driver

The payload should be an AArch64 PE32+ UEFI application or boot
service driver: relocatable, without imports, and up to 4 MB in size.

Add new modules to `ToolsFvPkg/ToolsFvPkg.dsc`.

## Build

Requirements: LLVM 22 or newer (clang, lld and the LLVM tools), Python 3,
`make` and `git`. Set `CLANGDWARF_BIN` if LLVM is not in
`/usr/lib/llvm/23/bin/`.

```
git submodule update --init --depth 1 tools/edk2 tools/musl tools/dosfstools
git -C tools/edk2 submodule update --init --depth 1 \
    BaseTools/Source/C/BrotliCompress/brotli \
    MdePkg/Library/BaseFdtLib/libfdt \
    MdePkg/Library/MipiSysTLib/mipisyst \
    MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
make
```

In `build/`:

- `toolsfv_launcher.img`: the `toolsfv` partition with the launcher
- `edk2/RELEASE_CLANGDWARF/AARCH64/*Payload.efi`: the applications
- `xrboot`: the [XrBoot](docs/XrBoot.md) installer

## Historical documents

See [docs/RESEARCH.md](docs/RESEARCH.md).
