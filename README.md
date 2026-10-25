# Custom toolsfv drivers

Goal: run our own DXE driver from the `toolsfv` partition through
the QUEST path in QcomBds, once.

Status: stages 1–2 done on 2026-10-25, all flashed and verified; their
null and marker drivers are removed now (see git history):
- 1, mount only (`scripts/build_stage1.py`, sha256 `f6f6a43b…`): boot
  log `Unknown section type - 14`, then `Not Found`: inner FV mounted
  and parsed. UEFI boot time unchanged.
- 1.5, idle null driver in the FV named `C4BE3B58-…` (`f5baec18…`):
  `Success`, so DxeCore installed FV2 on our FV. `qet_loaded = "1"`.
- 2, marker driver (`6abaab82…`, still in toolsfv), armed with
  `quest_param.py`: `quefi will start`, `SetResetReason: update
  resetreason 0x41`, ABL `BootReason: 0x0`, `Token not exist`, normal
  boot (UEFI 1566 ms), `logfs:\toolsfv_marker.txt`: `toolsfv marker:
  image 0xBC55A000, reset reason 0x41 -> 0x0 (Success)`.
  `UefiLog_QUEFI.txt` created empty (no room), fsck clean. Then
  disarmed (backup `20261025-190757-disarm`).

Stage 3: the payload launcher (`ToolsFvPkg/LauncherDxe`, see
Launcher), `scripts/build_launcher.py` →
`build/launcher/toolsfv_launcher.img` (sha256 `dc3b839c…`;
`ToolsFvLauncherDxe.efi` `607f1c19…`, `HelloPayload.efi`
`72330181…`). Flashed 2026-10-25; idle boot: mount `Success`, normal
boot, UEFI 1261 ms, no `toolsfv.log`. Two quest runs with Hello,
`toolsfv.log` both times:

```
toolsfv launcher: image 0xBC551000, reset reason 0x41 -> 0x0 (Success)
payload.efi: 16384 bytes, crc32 0x054DC928, renamed to payload.ran
payload loaded at 0xBEB96000, 0x4000 bytes, starting
payload returned Success, exit data 212 bytes
hello from payload: EL1, firmware Qualcomm Technologies, Inc. 0x60260330, UEFI 0x00020046, ConOut Success
```

UEFI runs at EL1. ConOut text lands in the RAM log:
`toolsfv hello payload: ConOut` is in `/proc/last_kmsg` right after
`SetResetReason: update resetreason 0x41`; UEFI 1572 ms, ABL
`BootReason: 0x0`, `Token not exist`, normal boot. In run 1 Android
never handed over to Ubuntu (no `new_world_init` in its kernel log,
saved as `~/toolsfv/logs/last_kmsg_quest_hello_run1.txt`) and was
rebooted from the Android shell; run 2 handed over normally. Then
disarmed (backup `20261025-214428-disarm`); the param copy keeps
Quefi 1 until the next normal boot syncs it.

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
  `scripts/quest_param.py` (see Trigger), the payload by
  `scripts/payload.py` (see Payloads).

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
- PE32 of each driver: the same full check as the payload installer
  (`scripts/pe_check.py`, see Payloads), plus subsystem
  EFI_BOOT_SERVICE_DRIVER. It accepts all 102 PE32 images of the stock
  `uefi.fv`. A bad driver PE fails at Dispatch, after 0x41 is set and
  before our clear.
- Prints the tree, the expected QcomBds log lines and findings:
  BRICK (assert or hang at mount), ERROR, WARN.

`scripts/test_check_toolsfv.py`: 26 images (3 good, 23 broken). Each
broken one must be caught, each good one must predict its mount line
(`Not Found` or `Success`). Run it after changing the checker.

Reversing: `firmware/azci/UEFI/modules/DxeCore.efi.i64`,
`ResetRuntimeDxe.efi.i64`, `SecurityStubDxe.efi.i64`,
`FvSimpleFileSystem.efi.i64`, `ArmCpuDxe.efi.i64`, `Fat.efi.i64`
(EDK2 EnhancedFat: rename, flush), `firmware/azci/UEFI/uefi.elf.i64`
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
  consumed (step 3, counts 0). `arm` only from disarmed or consumed
  (same result, Quefi 1), with both copies identical, param
  ParamImportRequest 0 and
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
  disk, every new directory fsynced into its parent, before writing.
  Backup directories are created exclusively (`-2`, `-3`, ... within
  the same second) and their files with `O_EXCL`, so nothing is ever
  overwritten;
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

`scripts/test_quest_param.py` (headset, root) runs 20 checks on
loop devices over a copy of logfs: arm/disarm/restore, refusals,
an armed backup, wrong hashes, an unrelated root-directory change,
a failure after the write, free space against `statvfs`, backups in
the same second.

logfs is FAT12 with 4 KiB sectors and a 5 MiB filesystem in the
64 MiB partition.
`fsck.fat -n` always exits 1 on it: dirty bit set (boot sector
0x25) and the label only in the root directory. The script accepts
exactly these notes. Linux leaves an already-dirty flag alone.

## Launcher: `ToolsFvPkg/LauncherDxe`

The quest_param count is saved as 0 before Dispatch, and our driver
or ABL clears the reason. That makes one quest boot only if the boot
gets that far: a hang or crash earlier (`BdsConnectAllDrivers`
connects every controller first, other drivers may dispatch before
ours) leaves 0x41 in the PMIC, and a forced reset re-enters quest
despite the count. ABL keys can't help before ABL.

1. `EFI_RESETREASON_PROTOCOL` (`A022155A-4828-4535-A499-11F15240B91B`,
   ResetRuntimeDxe): `GetResetReason` (+0x08) reads the PMIC spare
   reg (value >> 1), `ClearResetReason` (+0x10) writes 0 under mask
   0xFE. Requires Revision >= 0x10002 (as ABL) and both pointers.
   Clears only quest reasons 0x41/42/43/45/47, then reads back and
   requires 0. Any failure: return at once, no filesystem work (ABL
   clears it).
2. Open logfs: the single non-removable SimpleFS handle whose
   `gEfiPartitionRecordGuid` (`FE2555BE-D716-4686-B9D0-79DB5921B70D`)
   entry is named `logfs`, as in QcomBds `OpenFile` 0x38a8. Append
   to `logfs:\toolsfv.log`: image base, reason before/after, clear
   status (PrintLib writes CRLF). Not a quest reason: stop here.
3. `logfs:\payload.efi`: open read/write, 1..4 MiB, read whole,
   rename to `payload.ran` (`SetInfo` with zero times, which keep the
   old ones), flush, `payload.efi` must be gone. Log size and CRC32.
   Any failure is logged and nothing starts. A leftover `payload.ran`
   makes the rename fail (Access Denied), so the installer removes it.
4. `LoadImage` from the buffer with no device path, log base, size
   and `starting`, close logfs, `StartImage`. If that log line can't
   be written, the image is unloaded instead.
5. Log the payload's status and exit data, then return. If
   `StartImage` fails and the payload still has the same LoadedImage,
   its entry point never ran (DxeCore unloads a payload that ran and
   failed; `CoreValidateHandle` rejects the stale handle): unload it
   and log `StartImage failed (...) before the entry point`.

Each log line is written, flushed and closed before the next step.
The FAT driver (stock EDK2 EnhancedFat) flushes its cache and calls
`BlockIo->FlushBlocks` after every Flush and SetInfo
(`FatCleanupVolume` → `FatVolumeFlushCache`); UFSDxe `UFSFlushBlocks`
0x166C sends SYNCHRONIZE CACHE(10) (opcode 0x35) and returns Device
Error on failure, which FAT passes back.

`LoadImage` from a buffer: DxeCore `CoreLoadImageCommon` is stock,
`Security2StubAuthenticate` → `Defer3rdPartyImageLoad` returns
success for a NULL path, no Security2 handlers. `StartImage` nests
fine (DXE lock taken in `CoreStartImageLocked`, dropped around the
entry point).

Run once: quest_param is consumed before Dispatch, the reason is
cleared before the payload runs, and the file is renamed before it
is loaded. A payload crash → ArmCpuDxe `DefaultExceptionHandler`
dump → `DebugAssert` → `WDogForceBite` → reset → normal boot. A hang
needs a forced power-off (UEFI watchdog off in quest mode). Neither
runs the payload again, even if a stale param copy (Quefi 1)
re-armed quest: that boot only finds `payload.ran`.

If the launcher never runs, ABL reads 0x41, clears it and falls back
to a normal boot (no EM token), so there is no loop either.
ABL's `BootReason: 0x0` vs `0x41` in `/proc/last_kmsg` tells "ran"
from "not run".

`gRT->ResetSystem` (`maybe_LibResetSystem` in ResetRuntimeDxe): no
ResetData keeps the reason, `L"RESET_PARAM"` + a byte sets that
reason, any other ResetData clears it; then PSCI SYSTEM_RESET (or
SYSTEM_OFF for shutdown). Hard disable, if ever needed: zero
LBA 0 of toolsfv (BlockIo handle with `gEfiPartitionTypeGuid`
`6848DE61-EB61-4DEF-9A8E-3817CBEB8F1C` == `97745ABA-…`).

`scripts/test_launcher_dxe.c` runs the built launcher natively on the
headset (AArch64 Linux) with fake Boot Services, ResetReason,
SimpleFS/File (EDK2 FAT rename rules) and LoadImage/StartImage:
34 scenarios, including the real `HelloPayload.efi` (its
`mrs CurrentEL` is emulated as EL1, `Exit` copies the exit data like
`CoreExit`), StartImage failing before the entry point and a resident
driver. At StartImage it checks that the payload is renamed, every
write flushed, `starting` logged and all handles closed; no pool,
image or handle leaks:

```
gcc -O2 -o test_launcher_dxe test_launcher_dxe.c
./test_launcher_dxe ToolsFvLauncherDxe.efi HelloPayload.efi
```

## Payloads

- AArch64 PE32+ UEFI application (or boot service driver),
  relocatable, 1..4 MiB. The entry point gets its own image handle;
  return a status, or call `gBS->Exit` with exit data (a CHAR16
  string) to put text into `toolsfv.log` (16 KiB chars max,
  non-printable → `?`). `CoreExit` copies the exit data into its own
  pool buffer before the image is unloaded, so keep the text in the
  image (a static buffer); a pool buffer would leak.
- Payloads are trusted native firmware code. Loaded from a buffer,
  their LoadedImage has no DeviceHandle, FilePath or LoadOptions, and
  there is no shell. A payload must not call ExitBootServices and
  return: the launcher logs to logfs afterwards.
- ConOut works in payloads: the text goes to the UEFI RAM log, so a
  boot that reaches Linux shows it in `/proc/last_kmsg`.
- `ToolsFvPkg/Payloads/Hello`: prints a ConOut line and exits with
  `hello from payload: EL<n>, firmware <vendor> <rev>, UEFI <rev>,
  ConOut <status>`.

`scripts/payload.py show|install|remove|restore` (headset, root):
- `show`: payload files (size, sha256, crc32), free space, quest
  state, the end of `toolsfv.log`.
- `install <efi> --sha256 <hash>`: at least 64 KiB must stay free
  for the log. Removes `payload.ran` and an older `payload.efi`,
  writes the new one through vfat. The image must pass a full PE
  check, at least what EDK2 BasePeCoffLib checks: AArch64 PE32+ app or
  BS driver, executable, relocatable, ≤ 4 MiB file and ≤ 16 MiB image;
  optional header size matching ≤ 16 data directories; section table
  and SizeOfHeaders inside the file; power-of-two alignments,
  SizeOfImage aligned; sections after the headers, aligned,
  non-overlapping, inside the image, raw data inside the file; entry
  point 4-byte aligned in an executable section; no imports or TLS;
  every directory inside section data; relocation blocks well formed,
  only ABSOLUTE/DIR64 with targets inside section data; debug entries
  inside the image, CodeView names NUL-terminated.
- `remove`: deletes both.
- `restore --from <backup>`: writes a backup's whole partition back,
  never one whose quest_param is armed.

Same safety as `quest_param.py`: private mount namespace, exclusive
open, backup (whole logfs + payload files, fsynced) before writing.
Each backup holds the whole 64 MiB partition, so keep the scripts and
their backup directories on the headset's root filesystem, not the
256 MiB `/tmp` tmpfs.
After writing, the whole partition must equal the old one except the
payload's directory slots (removed ones only marked deleted), its FAT
entries (freed clusters 0, the new chain from free clusters) and its
data clusters, which must hold the file; `fsck.fat` notes unchanged
and its cluster count equal to the FAT's; re-read through a fresh
read-only mount. Any failure from the write on says logfs WAS
WRITTEN, with the restore command.

`scripts/test_payload.py <HelloPayload.efi>` (headset, root): 39
checks on a loop device over a copy of logfs: 14 malformed images
(truncated headers or sections, entry point outside code, imports,
overlapping sections, bad relocations, ...), dry run,
install/replace/remove, an EDK2-style `payload.ran` (8.3 entry with
case flags), the free-space reserve, a mounted device, the diff on
tampered images, a failure after the write, restore.

## UEFI logs in logfs

- `UefiLog<MTC % 5>.txt`: 5-slot ring, index from UEFI variable
  `MTC`. Written by `WriteLogBufToPartition` 0x13380 at
  ExitBootServices (kernel start), after ABL in quest mode, or on a
  MOR reset. Quest modes add `_QUEFI` / `_SUEFI` / `_DRAMSCAN`.
- Content: the whole RAM log buffer, 1 MiB (XBL, UEFI and ABL
  lines). Quest mode writes `UefiLog_QUEFI.txt` instead of the ring
  slot.
- The FAT12 filesystem is only 5 MiB with about 860 KiB free, so
  just 4 slots fit: `UefiLog0.txt` stays 0 bytes, and a new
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
- If logfs doesn't mount (checked every boot in
  `PlatformBdsPrintVersionInfo`), `FlashLogFsImageAndMount` 0x18bd8
  writes the 16 KiB FAT12 template `fv2:\logfs_ufs_8mb.bin` (the same
  5 MiB geometry) over its start: every file is gone, quest_param
  falls back to the param copy. The 59 MiB after the filesystem are
  zeros.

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

- The launcher and payloads live in `ToolsFvPkg` (`ToolsFvPkg.dsc`,
  output in `build/edk2/RELEASE_CLANGDWARF/AARCH64`).
  `scripts/build_launcher.py` runs this build itself, then packs the
  stage-1 marker and the launcher into
  `build/launcher/toolsfv_launcher.img`. By hand, from the project
  root:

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

1.5 Idle driver (done): `Success`, DxeCore installed FV2 on our FV.
2. Dispatch (done): the quest boot ran our driver, see Status.
3. Launcher (done, see Status):
   1. One normal boot first: since the stage-2 quest boot the param
      copy still holds the armed struct (CurrStep 3, Quefi 1), and
      `arm` refuses until `QuestSavePonReasons` syncs it. Check with
      `quest_param.py show` that both copies are identical.
   2. While disarmed: `flash_toolsfv.py toolsfv_launcher.img
      --image-sha256 <launcher> --current-sha256 6abaab82…`, reboot
      once idle: expect mount `Success`, a normal boot, no
      `toolsfv.log` (nothing dispatches).
   3. `payload.py install HelloPayload.efi --sha256 <hello>`,
      `quest_param.py arm --toolsfv-sha256 <launcher>`, reboot. Expect
      in `toolsfv.log`: `0x41 -> 0x0 (Success)`, `payload.efi: 16384
      bytes, crc32 …, renamed to payload.ran`, `payload loaded at …,
      starting`, `payload returned Success, …` and the hello line;
      `payload.ran` present, no `payload.efi`. ConOut text in
      `/proc/last_kmsg` or not. Then `quest_param.py disarm` (the
      param copy stays armed until the next normal boot).
4. Real payloads.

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
