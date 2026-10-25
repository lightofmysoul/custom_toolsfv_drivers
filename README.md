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

Stage 2 image built by `scripts/build_stage2.py` →
`build/stage2/toolsfv_stage2.img` (sha256 `6abaab82…`): the stage-1
marker plus `ToolsFvPkg/MarkerDxe` (see Driver below). Passes the
checker with no warnings and `scripts/test_marker_dxe.c` on the
headset. Flashed 2026-10-25 with `scripts/flash_toolsfv.py` (read
back `6abaab82…`), then `quest_param.py arm` (backup
`~/toolsfv/quest_param_backups/20261025-185354-arm` on the headset).
Quest boot 2026-10-25: `quefi will start`, `SetResetReason: update
resetreason 0x41`, ABL `BootReason: 0x0`, `Token not exist`, normal
boot to Linux (UEFI 1566 ms). `logfs:\toolsfv_marker.txt`:
`toolsfv marker: image 0xBC55A000, reset reason 0x41 -> 0x0
(Success)`. `UefiLog_QUEFI.txt` created empty (`Unable to write
complete log ... Written:0x00000000`; fsck still clean, no lost
clusters). Our driver ran from toolsfv. quest_param was consumed,
then disarmed (backup `20261025-190757-disarm`); the param copy
keeps Quefi 1 until the next boot syncs it from logfs.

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
   `QuestPrepareEnvironment` also disables the UEFI watchdog and
   signals ReadyToBoot first. Quest mode changes nothing else before
   ABL; `mIsQuefiMode` only renames the ExitBootServices log to
   `logfs:\UefiLog_QUEFI.txt` (which doesn't fit, see UEFI logs).
7. ABL. If it returns: `QuestCoreSetupAfterABL` 0x180cc launches
   `fv2:\SamsungQuestApp` (main uefi FV, not toolsfv).

## ABL (LinuxLoader)

- `NormalBootChecker` 0x4c1e0 → `ConvertParamFlagToBootMode`:
  `GetResetReason`, then `ClearResetReason` on every boot (protocol
  Revision 0x10002), prints `BootReason: 0x%x`. So 0x41 only
  survives a boot that never reaches ABL. Not called with FMM lock
  on (headset: `FMMLock is OFF`).
- 0x41 → `SEC_BOOT_MODE_QUEST` → `quest_abl_setup` 0x514c0 →
  `BLGetStatus(EM_MODE_QUEST_BOOT)` needs an `ENG` EM token. Retail
  has none (`[EM]BLInitToken : Token not exist`) →
  `QUEST_TOKEN_FAIL` → normal boot, no QuestUSB.
- Keys are read before that: VolUp+VolDown → Odin, VolUp+Power →
  recovery (also clears the reason).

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

- `toolsfv` (2 MiB): our FV image at offset 0, written by
  `scripts/flash_toolsfv.py <img> --image-sha256 <new>
  --current-sha256 <old>` (headset, root): unique label, type GUID
  and size via `quest_param.py`, both hashes must match, exclusive
  open, fsync, cache drop, read-back.
- `logfs` (64 MiB): plain FAT, `quest_param` edited by
  `scripts/quest_param.py` (see Trigger).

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
`ResetRuntimeDxe.efi.i64`, `SecurityStubDxe.efi.i64`,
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

`quest_load_param_quest_data` first copies 0x1E8 bytes from
`param`@0x800000; if that copy has ParamImportRequest != 0 it is
written over `logfs:\quest_param`. Then the logfs file (up to 0x1E8
bytes) overrides it. `QuestSavePonReasons` then writes the struct to
both, before scheduling. The scheduler's own save
(`quest_save_param_quest_data` 0x1952c) writes only logfs. So the
copies are identical on a normal boot, but after the quest boot
param still holds the armed copy (Quefi 1) until the next boot
syncs it. That is harmless while logfs reads work (ImportRequest 0,
logfs wins). The count save goes through `WriteFile`, which returns
`Close`'s status and can hide a failed write; if the save is lost,
the next boot schedules another quest boot.

`scripts/quest_param.py show|arm|disarm|restore` (headset, root)
edits the logfs file through the vfat driver:
- partitions by GPT label (unique, size; toolsfv type GUID);
- states: disarmed (step 0, counts 0), armed (step 3, Quefi 1),
  consumed (step 3, counts 0). `arm` only from disarmed, with both
  copies identical, param ParamImportRequest 0 and
  `--toolsfv-sha256` matching the partition. `disarm` from armed or
  consumed. Only the CurrStep/Quefi bytes may change.
  `restore --from <backup>` writes a backup's quest_param back, but
  only a disarmed or consumed one: restore never arms. An explicit
  `--toolsfv-sha256` is enforced for every action;
- runs in its own private mount namespace: its temporary mounts are
  invisible to udisks and other sessions and vanish if it dies;
- the raw cluster of quest_param (own FAT12 parser) must equal the
  file read through the mount before anything is written;
- backup (both copies + whole logfs), fsynced and read back from
  disk, every new directory fsynced into its parent, before writing;
- reports logfs free space (computed from the FAT) against the 1 MiB
  quest log;
- after writing: the whole partition must equal the old image with
  only the new quest_param bytes and the timestamps of its own
  directory entry (+0x0D..0x11, +0x16..0x19; Linux keeps ctime in
  the creation fields) changed; `fsck.fat -n` output unchanged;
  re-read through a fresh read-only mount; param copy untouched.
  Any failure from the write on says that quest_param WAS WRITTEN
  and may be armed, with the restore command. `--dry-run` writes
  nothing.

`scripts/test_quest_param.py` (headset, root) runs 19 checks on
loop devices over a copy of logfs: arm/disarm/restore, refusals,
an armed backup, wrong hashes, an unrelated root-directory change,
a failure after the write, free space against `statvfs`.

logfs is FAT12 with 4 KiB sectors and a 5 MiB filesystem in the
64 MiB partition.
`fsck.fat -n` always exits 1 on it: dirty bit set (boot sector
0x25) and the label only in the root directory. The script accepts
exactly these notes. Linux leaves an already-dirty flag alone.

## Driver: run once

The quest_param count is saved as 0 before Dispatch, and our driver
or ABL clears the reason. That makes one quest boot only if the boot
gets that far: a hang or crash earlier (`BdsConnectAllDrivers`
connects every controller first, other drivers may dispatch before
ours) leaves 0x41 in the PMIC, and a forced reset re-enters quest
despite the count. ABL keys can't help before ABL.
`ToolsFvPkg/MarkerDxe`:

1. `EFI_RESETREASON_PROTOCOL` (`A022155A-4828-4535-A499-11F15240B91B`,
   ResetRuntimeDxe): `GetResetReason` (+0x08) reads the PMIC spare
   reg (value >> 1), `ClearResetReason` (+0x10) writes 0 under mask
   0xFE. Requires Revision >= 0x10002 (as ABL) and both pointers.
   Clears only quest reasons 0x41/42/43/45/47, then reads back and
   requires 0.
2. Only if the final reason was read and is not a quest reason
   (cleared, or never set), append a line to
   `logfs:\toolsfv_marker.txt`: image base, reason before/after, clear
   status (PrintLib writes CRLF). Otherwise return the error at once:
   no filesystem work while 0x41 may still be set, ABL clears it.
   logfs is the single non-removable SimpleFS handle whose
   `gEfiPartitionRecordGuid` (`FE2555BE-D716-4686-B9D0-79DB5921B70D`)
   entry is named `logfs`, as in `OpenFile` 0x38a8 /
   `GetBlkIOHandles` 0x2f2c. Flush, close.
3. Return the clear or marker status; DxeCore unloads the image on an
   error (and may log `start failed: <status>`). QcomBds goes on to
   ABL, which sees reason 0 and boots normally. The quest boot log is
   only in `/proc/last_kmsg` (logfs has no room for
   `UefiLog_QUEFI.txt`).

If the driver never runs, ABL reads 0x41, clears it and falls back to
a normal boot (no EM token), so there is no loop either. A missing
marker alone can't tell "not run" from "clear failed" or a write
error; ABL's `BootReason: 0x0` vs `0x41` in `/proc/last_kmsg` can.

`gRT->ResetSystem` (`maybe_LibResetSystem` in ResetRuntimeDxe): no
ResetData keeps the reason, `L"RESET_PARAM"` + a byte sets that
reason, any other ResetData clears it; then PSCI SYSTEM_RESET (or
SYSTEM_OFF for shutdown). Hard disable, if ever needed: zero
LBA 0 of toolsfv (BlockIo handle with `gEfiPartitionTypeGuid`
`6848DE61-EB61-4DEF-9A8E-3817CBEB8F1C` == `97745ABA-…`).

`scripts/test_marker_dxe.c` runs the built `.efi` natively on the
headset (AArch64 Linux) with fake Boot Services, ResetReason, BlockIo
and SimpleFS, 13 scenarios (clear/readback/revision failures write
nothing):

```
gcc -O2 -o test_marker_dxe test_marker_dxe.c
./test_marker_dxe ToolsFvMarkerDxe.efi
```

## UEFI logs in logfs

- `UefiLog<MTC % 5>.txt`: 5-slot ring, index from UEFI variable
  `MTC`. Written by `WriteLogBufToPartition` 0x13380 at
  ExitBootServices (kernel start), after ABL in quest mode, or on a
  MOR reset. Quest modes add `_QUEFI` / `_SUEFI` / `_DRAMSCAN`.
- Content: the whole RAM log buffer, 1 MiB (XBL, UEFI and ABL
  lines). Quest mode writes `UefiLog_QUEFI.txt` instead of the ring
  slot.
- The FAT12 filesystem is only 5 MiB with 864 KiB free, so just 4
  slots fit: `UefiLog0.txt` stays 0 bytes, and a new
  `UefiLog_QUEFI.txt` won't fit either. The boot goes on either
  way: `WriteFile` returns `Close`'s status, so a failed write
  usually shows as `Unable to write complete log to partition`
  (byte count), and `BdsExitBootServicesHandler` only prints
  `LogFs sync skipped` on an error status.
- A boot that resets or crashes before that is not saved. A driver
  that resets should dump the buffer itself: GUID HOB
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
- A crash or hang between `SetResetReason(0x41)` and the clear
  (connect-all, other drivers, our entry) → quest again after every
  reset. Keep the driver tiny; no recovery path is known for that
  window except full power loss (unverified).
- Image auth: SecurityStubDxe registers no handlers (both handler
  counts are never written). `Security2StubAuthenticate` only calls
  `Defer3rdPartyImageLoad`, which allows any file on an FV2 handle.
  Only DxeCore and SecurityStubDxe reference the Security arch
  GUIDs. `CoreDispatcher` and `CoreStartImage` are stock EDK2.
- FP/SIMD is on in DXE (QcomBds `DebugPrint` saves q0-q7 too), so
  PrintLib varargs are fine.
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
  `build/edk2`). `scripts/build_stage1_5.py` and `build_stage2.py`
  run this build themselves. By hand, from the project root:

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

2. Dispatch: flash stage 2, `quest_param.py arm --toolsfv-sha256
   <stage-2 sha256>`, reboot. Expect
   `quefi will start`, `SetResetReason: update resetreason 0x41`,
   ABL `BootReason: 0x0`, a normal boot to Linux and
   `toolsfv marker: ... reset reason 0x41 -> 0x0 (Success)` in
   `logfs:\toolsfv_marker.txt`. Then `quest_param.py disarm`.
3. Real drivers.

## QuestFVFlashed

NV+BS variable (`gQcomTokenSpaceGuid`), set by QcomBds every boot
to `MountDesiredFVFromPartition == Success`. Its only reader is ABL
`QuestGetVariableForFVflashed` (LinuxLoader 0x513d0), which only
appends `androidboot.qet_loaded=%d` to bootconfig. On Android,
`ro.boot.qet_loaded` is read only by `DeviceTest.apk`
(`AtQuestchk`), which answers the factory `AT+QUESTCHK` command
with it. It has no effect on boot. Retail: `qet_loaded = "0"`.

## Reasons 0x51/0x52

`reboot user_quefi_quest` (0x51) / `user_suefi_quest` (0x52) don't
schedule anything: QcomBds ignores them, and ABL's reason switch has
no case for them (normal boot, reason cleared). Editing logfs stays
the trigger.
