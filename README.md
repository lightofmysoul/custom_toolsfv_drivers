# Custom toolsfv drivers

Goal: run our own DXE driver from the `toolsfv` partition through
the QUEST path in QcomBds, once.

Status: stage-1 (mount-only) image built by `scripts/build_stage1.py`
→ `build/stage1/toolsfv_stage1.img`. Passes `scripts/check_toolsfv.py`
with no warnings; `uefiextract` output matches stock FVs. Flashed
2026-10-25 (sha256 `f6f6a43b…`): the boot log shows
`Unknown section type - 14`, then `Not Found`, so the inner FV is
mounted and parsed. UEFI boot time is unchanged.

Stage 1.5 image built by `scripts/build_stage1_5.py` →
`build/stage1_5/toolsfv_stage1_5.img`: the stage-1 marker plus the
idle null driver `ToolsFvPkg/NullDxe`, inner FV named `C4BE3B58-…`.
Passes the checker with no warnings. Flashed 2026-10-25 (sha256
`f5baec18…`): `Unknown section type - 14`, then `Success`, so
DxeCore installed FV2 on our FV with the driver inside.
`qet_loaded = "1"`, UEFI boot time unchanged.

`toolsfv` and `logfs` is a mechanism for QUEST tooling, so it runs
without verification of these partitions, but they can be written/updated
only from the running system (from Linux). So, updates of the partitions
will be performed from running Ubuntu on the headset.

## Execution path (QcomBds.efi)

`PlatBdsLaunchDefaultApps` 0x1389c → `QuestCoreSetupBeforeABL` 0x17d34:

1. `quest_load_param_quest_data` 0x18f90: reads `param`@0x800000
   (0x1E8 B), then `logfs:\quest_param` overrides it.
   `Version != 1` → struct zeroed.
2. `MountDesiredFVFromPartition` 0x19a08 mounts the partition with
   type `97745ABA-135A-44C3-9ADC-05616173C24C`. Every boot, before
   any reset-reason check.
3. `QuestSavePonReasons` 0x17b34: writes quest_param to logfs and to
   `param`@0x800000.
4. Reason 0x02/0x15 (bootloader/download) → return.
   0x54 → `ClearResetReason` + erase quest data.
5. `QuestScheduleNextTest` 0x185ec may call `SetResetReason` 0x1887c
   (PMIC spare reg + `mQuestResetReason`).
6. Reason 0x41/0x42/0x43/0x45/0x47 → `QuestPrepareEnvironment`
   0x18008 → `BdsConnectAllDrivers` 0x12e3c → `gDS->Dispatch()` loop
   → **our driver runs here**.
7. ABL. If it returns: `QuestCoreSetupAfterABL` 0x180cc launches
   `fv2:\SamsungQuestApp` (main uefi FV, not toolsfv).

Normal boot: FV mounted, no Dispatch → driver stays idle.
Other Dispatch callers: `BootFromRemovableMedia`,
`BuildMediaBootOptionList`, `PlatBdsStartPxeBoot`,
`BdsLibConnectAllDriversToAllControllers`, `BdsLibConnectDevicePathEx`.

## Evidence

- Retail (`last_kernel`, logfs `UefiLog*.txt`):
  `MountDesiredFVFromPartition returned Invalid Parameter`.
  The stock partition is all zeros.
- Factory run (logfs `SMD/UefiLog_QUEFI.txt.bz2`): toolsfv mount
  `Success` → `SetResetReason 0x41` → ABL `BootReason: 41`,
  `BootIntoQUEST!!!` (QuestUSB) → SamsungQuestApp
  `QUEST protocol located successfully` (likely from a toolsfv
  driver; main uefi FV has no QUEST DXE). Factory device was
  non-secure (0x60), retail is 0x40.

## Partitions

Written directly from Linux. Back up both first.

- `toolsfv` (2 MiB): `dd` our FV image at offset 0. Check size and
  type GUID before writing.
- `logfs` (64 MiB): plain FAT, mount it and edit `quest_param`.

Backups: `original_toolsfv.img` (zeros up to 0x90000, Samsung signer
block, leftover bytes from flashing; no FV), `original_logfs.img`.

## toolsfv image format

`MountFvImage` 0x197ec → `MountNestedFvs` 0x11f44 →
`FvParserOpen` 0x17410 / `FvParserFindNextFile` 0x17688 /
`FvParserGetFileInfo` 0x174f8 → `StartFvDecompression` 0x177f4 →
`ProduceFVBProtocolOnBuffer` 0x11c80.

- The whole partition is read; FV at offset 0.
- Must not be ELF: `\x7fELF` goes to the QCOM ELF-FV protocol
  (`1F4F1DA3-4D8D-4894-BA2A-13D3207F9739`), probably signed.
- Outer FV: `_FVH`, HeaderLength ≤ 0x80 and even, Sum16 == 0,
  FvLength ≤ 2 MiB. Only parsed, never mounted.
- Files: valid header checksum, type 0xFF ends the scan, 0xF0 is
  skipped. A file with a GUID_DEFINED section is decompressed and
  mounted (recursively). Handlers: LZMA
  `EE4E5898-3914-4259-9D6E-DC7BD79403CF`, QC zlib
  `1D301FE9-BE79-4353-91C2-D23BC959AE0C`.
- Decompressed data: the FV is taken at +8 (`DecompressThreadEntry`
  0x1799c), so RAW 4-byte pad + FV_IMAGE header + FV. This is what
  GenFds emits for `SECTION GUIDED { SECTION FV_IMAGE = X }` and what
  stock `uefi.fv` has. Keep it < 16 MiB (4-byte section headers).
- Inner FV: FFS2 `8C8CE578-…`, `1 << (Attributes >> 16)` ≤ 0x1000
  (page-aligned buffer). Stock inner FV uses 0x0003FEFF.
- Inner FV name `C4BE3B58-1C19-4881-B101-8D02FCE6708B` (tools FV
  name): `IsFvMounted` only looks at FV2 handles, so the mount log
  says `Success` only if DxeCore installed FV2 on our FV. Side
  effect: `QuestFVFlashed` = 1 (see QuestFVFlashed below).
- Driver: FFS type 0x07 (DRIVER), DEPEX TRUE, PE32 AArch64 with
  `RELOCS_STRIPPED` clear. DxeCore's PE/COFF loader is EDK2
  BasePeCoffLib from SEC (`BuildPeCoffLoaderHob` in `uefi.elf`): it
  loads at any address unless that flag is set; an empty relocation
  directory is fine.

```
toolsfv (raw, <= 2 MiB)
└ FV (FFS2)
  └ FILE FV_IMAGE (0x0B)
    └ GUIDED LZMA (PROCESSING_REQUIRED)
      ├ RAW (4-byte pad)
      └ FV_IMAGE
        └ FV (FFS2, align 8)
          └ FILE DRIVER (0x07)
            ├ DXE_DEPEX (TRUE)
            ├ PE32
            └ UI
```

## Image constraints (asserts are live)

`DebugAssert` never returns (QcomBds: watchdog bite, DxeCore: dead
loop) and the mount runs every boot, so an assert here bricks the
device. QcomBds installs the FVB on the inner FV before its own
`FvParserOpen`, so DxeCore parses the inner FV first.

Crashes if:
- a UI section name is not 2-byte aligned or has a char ≥ 0x100
  before its NUL (`UnicodeStrnToAsciiStrS` 0x687c). An unterminated
  UI reads on into the next bytes (0xFFFF fill → assert);
- the LZMA payload (section size − DataOffset) is under 13 bytes
  (`LzmaUefiDecompressGetInfo` 0xd550);
- LZMA lc + lp > 5: the probs no longer fit the 64 KiB scratch
  (`SzAlloc` 0xd4c0). EDK2 `LzmaCompress` writes 0x5D (lc 3, lp 0);
- the inner HeaderLength is < 0x40 (DxeCore `GetFwVolHeader` heap
  overflow) or odd (`CalculateSum16` assert);
- an inner file is smaller than its header (`FvCheck` hangs), is a
  LARGE_FILE under 16 MiB, or runs past FvLength;
- without MEMORY_MAPPED, the block map covers more than FvLength;
- an inner file's sections don't tile it exactly or use extended
  sizes (`IsValidSectionStream` / `GetSection` assert on any
  ReadSection: DEPEX at mount, FvSimpleFileSystem on OpenVolume);
- a DRIVER holds more than DEPEX + PE32 (+ UI/VERSION): a wrapped
  PE32 asserts in FvSimpleFileSystem;
- a DEPEX has BEFORE/AFTER past its first byte (on Dispatch).

Corrupts state or fails silently if:
- an FV_IMAGE file GUID is all zeros or reused from a stock FV: the
  8-slot decompress table (`AllocateDecompressFvInfo` 0xf770, shared
  with stock FVs) reuses and overwrites that entry. Slots are never
  released and the factory image took at least one, so use one;
- the guided section is not the last data section of its file:
  QcomBds skips it;
- a section has type 0xF0 or a size that rounds to 0: QcomBds stops
  scanning that FV;
- the inner FV name matches a stock FV: duplicate device path, no
  FVB;
- inner files hold LZMA/CRC32 GUIDED sections: DxeCore decodes them
  on any section read. Unknown GUIDs with PROCESSING_REQUIRED only
  arm a protocol-notify event, but no tool can parse them, so the
  checker rejects them too.

DxeCore dispatches only DRIVER files (Qualcomm `mDxeFileTypes`). No
apriori file.

## Checker

`scripts/check_toolsfv.py <image>`: exit 0 means OK to flash.

- Emulates QcomBds: `FvParserOpen`, `FvParserFindNextFile`,
  `FvParserGetFileInfo` with the UI conversion, LZMA GetInfo and
  decode, decompress slots, FV at +8, `ProduceFVBProtocolOnBuffer`.
- Emulates DxeCore at mount (`GetFwVolHeader`, `FvCheck`, section
  streams, DEPEX) and the FvSimpleFileSystem UI/PE32 rules.
- Policy: outer FV holds only FV_IMAGE → LZMA, inner FV only
  FREEFORM/DRIVER, no unknown GUIDED sections, FV names from ext
  headers, GUIDs and UI names unique and not stock
  (`firmware/azci/UEFI/*.report.txt`, `*.csv`).
- Cross-checks with EDK2 `VolInfo`, `LzmaCompress -d`, `uefiextract`.
- Prints the tree, the expected QcomBds log lines and findings:
  BRICK (assert or hang at mount), ERROR, WARN.

`scripts/test_check_toolsfv.py`: 24 images (3 good, 21 broken). Each
broken one must be caught, each good one must predict its mount line
(`Not Found` or `Success`). Run it after changing the checker.

Reversing: `firmware/azci/UEFI/modules/DxeCore.efi.i64`,
`FvSimpleFileSystem.efi.i64`, `firmware/azci/UEFI/uefi.elf.i64`
(PE/COFF loader).

## Trigger: `logfs:\quest_param`

| Off  | Field                | Value |
|------|----------------------|-------|
| 0x00 | Version              | 1     |
| 0x28 | CurrStep             | 3     |
| 0x30 | HlosRemainedCount    | 0     |
| 0x34 | QuefiRemainedCount   | 1     |
| 0x38 | SuefiRemainedCount   | 0     |
| 0x3C | DdrscanRemainedCount | 0     |
| 0xE8 | ParamImportRequest   | 0     |

Keep the other bytes (current file: step 0, counts 0, factory
results). Step 3 with Quefi != 0 (asm 0x18720 → 0x18820): prints
"quefi will start", Quefi → 0, saves logfs, `SetResetReason(0x41)`.
CurrStep 1 is reset to 0 on retail ("wrong step at user binary").

## Driver: run once

The quest_param count is saved as 0 before Dispatch, so it disarms
itself. The driver does the rest, in this order:

1. `EFI_RESETREASON_PROTOCOL` (`A022155A-4828-4535-A499-11F15240B91B`)
   `->ClearResetReason(This)` (+0x10). 0x41 lives in a PMIC spare
   reg and survives reset. Left set → every boot re-enters quest →
   Dispatch → loop. QcomBds does the same for 0x54.
2. Marker check (logfs file) → return if already done. The FV is
   mounted on every boot and other BDS paths can Dispatch.
3. Write the marker and a RAM log dump (see UEFI logs) to logfs:
   SimpleFS handle whose
   `gEfiPartitionRecordGuid` (`FE2555BE-D716-4686-B9D0-79DB5921B70D`)
   `EFI_PARTITION_ENTRY.PartitionName` is `logfs`, as in
   `GetBlkIOHandles` 0x2f2c. Close the file to flush.
4. Optional hard disable: zero LBA 0 of toolsfv (BlockIo handle with
   `gEfiPartitionTypeGuid` `6848DE61-EB61-4DEF-9A8E-3817CBEB8F1C` ==
   `97745ABA-…`). Next boot is the stock `Invalid Parameter`.
5. `gRT->ResetSystem(EfiResetCold)`. Do not return: on 0x41 ABL
   enters QuestUSB (factory log; waits for a factory host), then
   `SamsungQuestApp "nmcheckerQUEST"` runs with a 500 s HW watchdog.

## UEFI logs in logfs

- `UefiLog<MTC % 5>.txt`: 5-slot ring, index from UEFI variable
  `MTC`. Written by `WriteLogBufToPartition` 0x13380 at
  ExitBootServices (kernel start), after ABL in quest mode, or on a
  MOR reset. Quest modes add `_QUEFI` / `_SUEFI` / `_DRAMSCAN`.
- Content: the RAM log buffer (XBL, UEFI and ABL lines).
- A boot that resets or crashes before that is not saved. The driver
  should dump the buffer itself: GUID HOB
  `90A49AFD-422F-08AE-9611-E788D3804845`, its data holds a pointer
  to InfoBlk; `UartLogBufferPtr` +0x38, `UartLogBufferLen` +0x40.
- NV variables are also flushed at ExitBootServices
  (`BdsExitBootServicesHandler`), so a variable set by the driver
  may be lost after its reset. Use a logfs file as the marker.

## Risks

- The mount runs every boot, before ABL. A toolsfv that crashes the
  parser, decompressor or DxeCore FwVol stops every boot before
  Android and download mode, so it can't be rewritten anymore.
  Run `scripts/check_toolsfv.py` on every image before `dd`.
- A crash before `ClearResetReason` → boot loop in quest mode. Keep
  the driver tiny.
- Image auth not reversed. SecurityStubDxe strings show only the EDK2
  `Defer3rdPartyImageLoad` handler (FV images always allowed), no
  DxeImageVerificationLib/TPM. DxeCore strings look stock.
- Recovery from Android: `adb reboot erase_param_quest` (0x54) →
  ClearResetReason + quest data erased, no Dispatch.

## Build environment

- `tools/edk2`: git submodule pinned to `edk2-stable202608`,
  shallow, with nested submodules `BaseTools/.../brotli`,
  `MdePkg/.../mipisyst`, `MdeModulePkg/.../brotli`. BaseTools built
  with host gcc. Fresh clone:

```
git submodule update --init tools/edk2
git -C tools/edk2 submodule update --init --depth 1 \
    BaseTools/Source/C/BrotliCompress/brotli \
    MdePkg/Library/MipiSysTLib/mipisyst \
    MdeModulePkg/Library/BrotliCustomDecompressLib/brotli
make -C tools/edk2/BaseTools
```

- Toolchain `CLANGDWARF` (no AArch64 gcc here). clang and lld must be
  the same LLVM version: RELEASE uses LTO, older lld can't read newer
  bitcode ("Invalid record").

- Our drivers live in `ToolsFvPkg` (`ToolsFvPkg.dsc`, output in
  `build/edk2`). `scripts/build_stage1_5.py` runs this build itself.
  By hand, from the project root:

```
export WORKSPACE=$PWD PACKAGES_PATH=$PWD:$PWD/tools/edk2
export EDK_TOOLS_PATH=$PWD/tools/edk2/BaseTools CONF_PATH=$PWD/tools/edk2/Conf
export CLANGDWARF_BIN=/usr/lib/llvm/23/bin/
source tools/edk2/edksetup.sh
build -a AARCH64 -t CLANGDWARF -b RELEASE -p ToolsFvPkg/ToolsFvPkg.dsc
```

## Plan

0. Tooling, offline:
   - Build with EDK2 BaseTools (`GenSec`, `GenFfs`, `GenFv`,
     `LzmaCompress`). Python `lzma` writes an unknown size into the
     header; the EDK2 LZMA GetInfo needs the real size.
   - Checker: done, see above.
1. Mount only: inner FV with one FREEFORM marker file (RAW + VERSION
   + UI), no driver, quest_param untouched. Boot normally, read the
   next `UefiLog*.txt` or `/proc/last_kmsg` (it holds the current
   boot's UEFI log):
   - `Invalid Parameter`: outer FV rejected.
   - `Unknown section type - 14`, then `Not Found`: inner FV mounted
     and parsed. `FvParserGetFileInfo` prints this for the marker's
     VERSION section; no stock log has it.
   - `Decompress ... Failed`: outer LZMA rejected.
   - `Not Found` alone: the inner FV was not parsed by QcomBds.
   - `Success`: only when the inner FV is named `C4BE3B58-…`. This
     also sets `QuestFVFlashed` = 1.

1.5 Idle driver: stage 1 plus a null DXE driver (DEPEX TRUE, entry
returns `EFI_SUCCESS`), inner FV named `C4BE3B58-…`, quest_param
untouched. Nothing dispatches on a normal boot (QcomBds only in
quest mode, ABL uses `gDS` only for memory space), so this tests
what every mount does with a driver inside: QcomBds parsing PE32 and
DEPEX, DxeCore discovery (DEPEX read), FvSimpleFileSystem listing.
Expect `Unknown section type - 14`, then `Success`: DxeCore
installed FV2 on our FV. Image auth and LoadImage are not tested.

2. Dispatch: add the driver, arm quest_param, expect one quest boot
   (marker + log dump in logfs), then a normal boot.
3. Real drivers.

## QuestFVFlashed

NV+BS variable (`gQcomTokenSpaceGuid`), set by QcomBds every boot
to `MountDesiredFVFromPartition == Success`. Its only reader is ABL
`QuestGetVariableForFVflashed` (LinuxLoader 0x513d0), which only
appends `androidboot.qet_loaded=%d` to bootconfig. On Android,
`ro.boot.qet_loaded` is read only by `DeviceTest.apk`
(`AtQuestchk`), which answers the factory `AT+QUESTCHK` command
with it. It has no effect on boot. Retail: `qet_loaded = "0"`.

## Open questions

- Does ABL turn `reboot user_quefi_quest` (0x51) /
  `user_suefi_quest` (0x52) into a quest_param schedule? QcomBds
  ignores 0x51/0x52. This would remove the need to edit logfs.
