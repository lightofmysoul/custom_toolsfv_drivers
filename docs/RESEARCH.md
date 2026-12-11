# toolsfv launcher: research notes

How running our own code from the `toolsfv` partition works on the
Galaxy XR (SM-I610, firmware/bootloader I610UEU2AZCI), how it was
found and verified, and the internals of the launcher and `tefi.py`.
Usage is in the [README](../README.md). Addresses are in the stock
modules (`firmware/azci/UEFI/modules/*.i64`, ABL
`firmware/azci/abl/modules/LinuxLoader.efi`).

`toolsfv` and `logfs` belong to the QUEST factory tooling. QcomBds
uses them without verification, and both can be written from the
running system, so all updates are done from Linux on the headset.

## History

All on 2026-10-25, each stage flashed and verified on the headset.

1. Mount only (`scripts/build_stage1.py`, sha256 `f6f6a43b…`): inner
   FV with one FREEFORM marker file, no driver. Boot log
   `Unknown section type - 14`, then `Not Found`: the inner FV was
   mounted and parsed. UEFI boot time unchanged.
2. Idle null driver in the FV named `C4BE3B58-…` (`f5baec18…`):
   `Success`, so DxeCore installed FV2 on our FV. `qet_loaded = "1"`.
3. Marker driver (`6abaab82…`), armed through `logfs:\quest_param`:
   `quefi will start`, `SetResetReason: update resetreason 0x41`, ABL
   `BootReason: 0x0`, `Token not exist`, normal boot (UEFI 1566 ms),
   and `logfs:\toolsfv_marker.txt`: `toolsfv marker: image
   0xBC55A000, reset reason 0x41 -> 0x0 (Success)`.
   `UefiLog_QUEFI.txt` created empty (no room), fsck clean.
4. Payload launcher (`ToolsFvPkg/LauncherDxe`, image `dc3b839c…`,
   `ToolsFvLauncherDxe.efi` `607f1c19…`, `HelloPayload.efi`
   `72330181…`). Idle boot: mount `Success`, normal boot, UEFI
   1261 ms, no `toolsfv.log`. Two quest runs with Hello, both logged:

   ```
   toolsfv launcher: image 0xBC551000, reset reason 0x41 -> 0x0 (Success)
   payload.efi: 16384 bytes, crc32 0x054DC928, renamed to payload.ran
   payload loaded at 0xBEB96000, 0x4000 bytes, starting
   payload returned Success, exit data 212 bytes
   hello from payload: EL1, firmware Qualcomm Technologies, Inc. 0x60260330, UEFI 0x00020046, ConOut Success
   ```

   UEFI runs at EL1. ConOut text lands in the RAM log
   (`toolsfv hello payload: ConOut` right after `SetResetReason`);
   UEFI 1572 ms, ABL `BootReason: 0x0`, normal boot. In run 1 Android
   never handed over to Ubuntu (no `new_world_init` in its kernel log)
   and was rebooted from the Android shell; run 2 handed over
   normally. Cause unknown.
5. Console log (image `9935a8ad…`, `ToolsFvLauncherDxe.efi`
   `2ecf86ef…`, `HelloPayload.efi` `34da2eb4…`): the launcher prints
   to ConOut instead of writing `toolsfv.log`, Hello prints its own
   line. Quest run: between `SetResetReason` and `UEFI Total`
   (1567 ms), `/proc/last_kmsg` has

   ```
   toolsfv: launcher at 0xBC55B000, reset reason 0x41 -> 0x0 (Success)
   toolsfv: payload.efi: 16384 bytes, crc32 0x86DB17D2, renamed to payload.ran
   toolsfv: payload loaded at 0xBEBA0000, 0x4000 bytes, starting
   hello from payload: EL1, firmware Qualcomm Technologies, Inc. 0x60260330, UEFI 0x00020046
   toolsfv: payload returned Success
   ```

   ABL `BootReason: 0x0`, Ubuntu up. The
   leftover `toolsfv.log` and `toolsfv_marker.txt` were then removed
   from logfs.
6. Failure paths, same launcher. `Payloads/Crash` (`b44606e9…`)
   checks address 0 with `AT S1E1W` (`PAR_EL1 0x80F`: level 3
   translation fault, page 0 unmapped as in `uefiplat.cfg`) and
   writes to it: `data fault … FAR 0x0, iss 0x47`, register and stack
   dump, page-table walk, `panic … die`, then TZ
   `TZBSP_ERR_FATAL_NON_SECURE_WDT` and `XBL(…, warm reset, valid
   magic)`: debug level LOW, `ForceUploadFlag : 0`, dump summary, no
   upload mode. The next boot is normal (UEFI 1250 ms), ABL
   `BootReason: 0x1F` (`PON_RESTART_REASON_WTSR`, no case in
   `ConvertParamFlagToBootMode`), Ubuntu up 107 s after the reboot
   (97 s for a clean quest run). The crashed boot's whole log stays in
   `/proc/last_kmsg`.
   `Payloads/Hang` (`7249a9cb…`) prints a line and spins with
   interrupts on: no recovery for 4 minutes until power was cut, then
   a normal boot (UEFI 1239 ms, `BootReason: 0x0`); the hung boot's
   log is lost. Both left `payload.ran` and consumed quest_param;
   neither ran twice.
7. Stock kernel without ABL (`Payloads/LinuxBoot`, 2026-10-26), same
   launcher.
   - Run 1 (`7e29c2ee…`): data abort at Image+0x16380 right after the
     jump. MdePkg's `BaseCacheMaintenanceLib` range functions are
     `ASSERT (FALSE)` stubs on ARM, so nothing was cleaned; ArmPkg's
     `ArmCacheMaintenanceLib` since.
   - Runs 2-3 (`34c98c87…`, `ddbe67c5…`): TZ non-secure WDT bite about
     20 s later, no `/init`. The kernel's `uh_call` loops until uH
     returns 0, and only ABL initializes uH.
   - Run 4 (`fb60cd23…`, with the uH calls): clean PS_HOLD reset,
     reason 0, the log lost: `/init`'s reboot or a panic.
   - Runs 5-6 (`52908306…`, `61bc70bd…`): `/init` sleeping 1 s at a
     time (run 6: `reboot=warm`, 3 sleeps then reboot) hung until
     power was cut. Not isolated.
   - Run 7 (`972d45ca…`): the remaining ABL steps and the vendor_boot
     ramdisk. `Run /init` at 0.448 s, 114 of 114 first-stage modules,
     UFS at 0.77 s, `logfs:\linuxboot.log` (98940 bytes) at 0.82 s,
     then a warm reset through Samsung's reboot path (the log is also
     in `/proc/last_kmsg`) and a normal boot. The timeline of an ABL
     boot; no new errors, and none of ABL's `x1-x3 nonzero` and
     `Kernel image misaligned` warnings.
   - Run 8 (`8f09f32b…`, `--recovery-modules --busybox`): all 337
     modules of `modules.load.recovery` and `linuxboot.log`, then at
     4.94 s a `BUG` in `msm_drm`: `list_add double add` in
     `ss_panel_init`, reached from the firmware request callback
     (`dsi_display_firmware_display` → `dsi_display_bind` →
     `dsi_panel_drv_init`) while another worker set up the continuous
     splash. Panic, gh-watchdog bite, warm reset, normal boot.
   - Run 9 (`4097b7c6…`, without `msm_drm`): 336 modules in 4.4 s,
     busybox init, the NCM gadget bound, and the shell answered on
     10.66.0.2 26 s after `reboot` (uptime 16 s). The same kernel
     warnings as a normal boot (10 `device_create_file`, cnss2
     `enable_irq`, `kdp_put_cred_rcu`).
   - Run 10 (`3e2a9c67…`, then `8e7553db…` logging the values sent):
     ABL's KeyMint calls replayed, every one answered 0. In that boot
     Samsung's `skeymast` TA (loaded through `user_qsee.ko` from
     `../dev/qsee_cli`, outside this repo) reports the same root of
     trust as after ABL and
     decrypts vold's metadata key; the key decrypts `userdata` block 0
     to an f2fs superblock.
   - Run 11 (`dc7b3a2a…`, `user_qsee.ko` and `unlock_data` in the
     initramfs): no `/data`. `mdev -s` had already made
     `/dev/mapper/control` (device-mapper's node name), so the
     startup script's `mknod` failed and ended the chain; by hand the
     rest worked.
   - Run 12 (`13617b61…`): `/data` mapped, mounted read-only and the
     system key added 5.1 s into the boot, `/data/local/tmp` readable.
   - Run 13 (`ed6f272a…`, `--ubuntu`): `/data` read-write at 5.2 s,
     e2fsck clean at 6.3 s, systemd at 7.4 s, sshd on 10.66.0.2
     about 18 s after `reboot`, no failed units. `reboot` from Ubuntu,
     then Android mounted `/data` and started its Ubuntu as usual.
   - Run 14 (`819e194e…`): `vendor` and `vendor_dlkm` mapped and
     mounted at 4.9 s, systemd `running`, `modprobe` from
     `/lib/modules/$(uname -r)`, no firmware load failures after
     `/vendor` was mounted.
   - Runs 15-17 (`d16cc2ab…`, `eb0f1320…`, `ff6c840d…`): Wi-Fi from
     `rc`. Run 15 panicked at 6.7 s (`/vendor` moved while calibration
     loaded firmware, no cnss recovery), run 16 waited for `wlan0`
     (sshd at 28 s), run 17 binds `/vendor`: sshd at about 16 s, Wi-Fi
     connected at about 23 s with the efs MAC.
   - Run 18 (`60d48799…`): module options from the command line;
     `msm_drm` loads at 4.9 s with the boot panels, 337 modules, none
     failed. `sec_efs` and `persist` mounted.
   - Run 19 (`39efddf1…`): both panels off at 5.07 s and still off with
     the desktop running.
8. Re-arming launcher (2026-10-29/30). First a test application
   started by launcher 5 (`Payloads/Probe`, since removed) did what the
   new launcher would: Quefi 3 gave 3 quest boots, also across a
   battery pull; keys read ABL's way still let ABL enter Odin
   (VolUp+VolDown, after `reboot` and after a battery power-on) and
   recovery (VolUp+Power); the reason before quest came from the RAM
   log; a Quefi write from UEFI held; the reason written back made ABL
   log `BootReason: 0x14`. Then the launcher itself (image
   `c2f20e61…`, `ToolsFvLauncherDxe.efi` `5268df52…`) with Hello:

   ```
   toolsfv: launcher at 0xBC550000, counter 0x2FA631B, reset reason 0x41 -> 0x0 (Success)
   toolsfv: keys 0x00 (Success), misc command "" (Success), reset reason before quest 0x14
   toolsfv: payload.efi: 16384 bytes, crc32 0x86DB17D2
   toolsfv: quest_param re-armed for 3 quest boots (Success)
   toolsfv: payload loaded at 0xBEB98000, 0x4000 bytes, starting
   hello from payload: EL1, firmware Qualcomm Technologies, Inc. 0x60260330, UEFI 0x00020046
   toolsfv: payload returned Success
   toolsfv: reset reason 0x14 written back (Success)
   ```

   ABL `BootReason: 0x14` at 3.0 s, Ubuntu up, Quefi 3. With VolUp
   held: `keys 0x01`, `cancelled, not started`, 0x14 written back, no
   Hello line, ABL `jig_status = 0` and a normal boot, Quefi 2. Then
   `LinuxBootEfiStub.efi` (`061471f9…`) on every boot: our kernel,
   sshd about 30 s after `reboot`.
9. Display and keys (2026-10-30, `Payloads/GopProbe` chainloading
   `LINUXBOOT:\linuxboot.efi` = `LinuxBootEfiStub.efi`). The GOP alone
   drew only in the left eye; with `SecondaryBlt` both eyes showed the
   picture, but centered on both panels it didn't fuse. Placed like
   ABL's boot logo (324 px toward the nose) it did: the offset swept
   from 252 to 388 px in 8 px steps and settled at 316 to 324. Key
   events as in Keys; the chain into LinuxBoot and Ubuntu worked every
   time.
10. Boot manager (2026-10-30, `LinuxBootPayload.efi` `9d9ff255…`
    without a bundle). With `\loader\entries\linuxboot.conf`
    (`/Image.lzma`, `/initrd`) as the default: the same Ubuntu boot,
    the root of trust from `vbmeta` at boot (patch 0x29A2, VBH
    `65B407E1…` = `androidboot.vbmeta.digest`), all three KeyMint
    commands 0, `/data` unlocked. One-shot `bundle` (`efi
    /linuxboot.efi`, the bundled payload `061471f9…`): chainloaded,
    Ubuntu up, `\loader\oneshot` gone.
11. Review fixes and the menu (2026-10-30). A one-shot whose `linux`
    is `HelloPayload.efi` loaded, got the root of trust and the
    milestone and returned; the default then booted with them (no
    second KeyMint exchange), `/data` unlocked. An `efi` entry given
    its file path in `LoadImage` got Access Denied; loaded from memory
    with `DeviceHandle` and `FilePath` set, it booted. The menu
    (`194d5a28…`): one-shot `menu` → `bundle`; VolDown+Power (the
    launcher's `keys 0x82`) → Ubuntu; VolDown+Power → Android
    (`payload returned Success`, 0x14 written back). Both eyes fused,
    the text readable.
12. Bundles removed (2026-10-30, `LinuxBootPayload.efi` `d1ddca5e…`):
    the stock-kernel and bundled EFI stub modes and
    `build_linuxboot.py`; `build_efi_stub.py` took its initrd helpers
    and builds the same files (`user_qsee.ko`'s build ID aside).
    `LINUXBOOT` without `bundle.conf` and `linuxboot.efi`: Ubuntu as
    before, os_version 0x38000 from the `boot` header, patch 0x29A2,
    all three KeyMint commands 0, `/data` unlocked.
13. `LINUXBOOT` without defaults (2026-10-30, `LinuxBootPayload.efi`
    `bbbc3ec7…`): `linux` entries need `devicetree` and their `options`
    are the whole command line; `\dtb`, `\cmdline` and the
    `\Image.lzma` fallback are gone, and the partition is found by its
    FAT label alone. `build_efi_stub.py` writes `RELEASE/` and the
    entries `ubuntu-RELEASE` (`toolsfv.rootimg=`) and `shell-RELEASE`
    over one initrd; `rc` lost the stock kernel's branches. Ubuntu
    booted twice from `ubuntu-5.10.240-lightofmysoul-galaxyxr+` (1337
    characters, the old `cmdline` plus `toolsfv.rootimg=`), root of
    trust and `/data` as before; the old `linuxboot.conf` was dropped
    for lacking `devicetree`. `shell-RELEASE` as a one-shot: the USB
    shell answered 17 s after `reboot`, devtmpfs, `/vendor`, `apnhlos`
    and `/data` (read-only, `/data/local/tmp` readable), 337 modules,
    both DRM cards with the panels off; its `reboot` went back to
    Ubuntu. The one-shot `menu` without a key timed out into the
    default (the kernel started 71 s after `reboot`). Opened by the
    keys, the menu stayed up, went black after 2 min and came back
    on a volume key; `USB shell` chosen from it booted (337 modules,
    both DSI connectors disabled). Not tried: a key stopping the
    one-shot's 60 s.
14. Panel options at boot (2026-10-30, `LinuxBootPayload.efi`
    `f1325555…`): `linux` entries get DisplayDxe's
    `DisplayPanelConfiguration` the way ABL's command line does, and
    the entries lost their copies of it (184 bytes each). Ubuntu
    booted with the same six options and values as before and the
    rest of the command line unchanged; `msm_drm` took both panel
    names from them (`boot_disp_en=1`), both DRM cards came up.
15. Device tree and command line at boot (2026-10-30,
    `LinuxBootPayload.efi` `a5a613f5…`): `devicetree` names the kernel
    build's `dtbs` directory, and LinuxBoot picks `anorakp.dtb` by the
    SoC and r22 by the board revision, then merges r22 and Gunyah's
    overlay the way ABL does (`Overlay.c`, 35 ms with the files;
    libfdt's `fdt_overlay_apply` took 2.8 s for r22) and adds the uH
    regions and `splash_region`. The tree is the one ABL passes but
    for the resource manager's IDs, now this boot's, and what nothing
    reads. The command line comes from the base tree's `bootargs` and
    fixed lists in the builder; LinuxBoot adds the board revision, the
    CCIC state and the sales code. Ubuntu came up with no failed unit,
    both DRM cards, the Gunyah watchdog and Wi-Fi.
16. Review fixes (2026-10-31, `LinuxBootPayload.efi` `4235bfb3…`): a
    `.dtb` or `.dtbo` with a damaged structure fails the entry (r22
    with a zeroed tag had left the choice to r21), so does no room for
    LinuxBoot's options (a 2010-character entry had booted without
    `dsi_display1` and the board options) and, at parse time, a quote
    that never closes; `/init` drops a bare `m.--`; the KeyMint levels
    come from `vbmeta` at boot (`toolsfv.keymint=`), no longer from the
    build, and `rc` reads its options with `/init`'s parser (initrd
    `d6d2e738…`). Ubuntu came up with no failed unit, both DRM cards, Wi-Fi,
    `/data` read-write and the same tree but for `/chosen` and this
    boot's resource manager IDs.
17. Aliases (2026-10-31, `LinuxBootPayload.efi` `90fea456…`): paths
    without a leading `/` resolve through `/aliases` as in ABL, where
    the fragment used to be skipped.
18. `user_qsee.ko` from `initramfs/` (2026-10-31, initrd `bfc90adc…`):
    built against our kernel in a fixed directory, so the initrd comes
    out the same from build to build; `/data` unlocked as before.
19. Module lists from the kernel tree (2026-10-31, initrd
    `f1cdabb4…`): no `vendor_boot` dump. The same 113 in the first
    stage, 290 in the second (67 more than recovery's list: audio,
    camera, video, EVA, HDMI, `autofs4`, nftables), none failing.
    Ubuntu as before, with the sound card; the shell with both DRM
    cards and the panels off, no sound card (nothing boots the ADSP
    there), no new warning.
20. Firmware links (2026-10-31, initrd `6b430984…`): `rc` links
    `apnhlos` and `/vendor/firmware` into `/run/firmware`
    (`firmware_class.path`) and binds `/run` into the image instead of
    adding `/lib/firmware/RELEASE`. Test initrd `6252cd65…` as a
    one-shot: 282 links, also in the kernel threads' root, systemd kept
    the `/run` tmpfs, Wi-Fi up, no failed unit, no firmware load
    failure; the camera ICP's firmware downloaded (it had hit `ELOOP`).
    `v4l_id`'s earlier open of the ICP still can't reserve its secure
    heap, as in the boot before. `wlanmdsp.otaupdate`, a link into
    `/data/vendor/firmware`, was left out; `rc` now links dangling
    entries too (283 with the initrd's busybox).
21. Compressed firmware (2026-10-31, kernel #38, initrd `96368e02…`):
    the kernel tree's `a52468363` puts upstream's zstd loader
    (`23cfbc6ec44e`, `07953c54a105`) on the tree's old zstd library,
    `12cc84365` turns xz and zstd on in the defconfig. A test build
    with `test_firmware.ko` loaded 53 `.zst` files of `linux-firmware`
    (the largest 63.5 MB unpacked, 11 symlinks) the same as
    `zstd -dc`, and upstream's `fw_filesystem.sh` passed, xz and zstd
    included (it needs `ignore_sysfs_fallback` 0, `rc` sets 1). #38
    as a one-shot: 283 links, no firmware load failure, Wi-Fi, no
    failed unit. It drops the uncommitted `sec_qc_qcom_reboot_reason.c`
    change #37 carried; the reboot through it went through the
    launcher and XrBoot as before.
22. The kernel's own options (2026-10-31, kernel #40, initrd
    `2cf0f849…`): the kernel tree's `CONFIG_CMDLINE` is Samsung's
    again, `CONFIG_LOG_BUF_SHIFT=22` replaces `log_buf_len=4M` and
    `user_qsee` is built there (`CONFIG_QCOM_USER_QSEE`). The entries
    take only the tree's `debian/cmdline`, not the base trees'
    `bootargs` or the `vendor_boot` and ABL defaults (`/proc/cmdline`
    571 characters with XrBoot's). `rc` sets `firmware_class.path`
    when it links `/run/firmware`, and `/init` opens `/dev/kmsg` for
    each line: without `printk.devkmsg=on` the boot starts at
    `ratelimit`, 10 lines in 5 s per open file. Ubuntu and the shell
    as one-shots, then the promoted entries: no failed unit, schedutil
    instead of `performance`, 283 links, no firmware load failure or
    suppressed line, Wi-Fi; the shell with 404 modules, `/data`
    read-only and both DRM cards.
23. EndOfDxe (2026-11-01, `XrBootPayload.efi` `ed9c791c…`): the boot
    manager signals EndOfDxe before its first entry and loads `efi`
    entries by their path. A copy of it as a one-shot `efi` entry:
    under the previous payload (`4fe4ca26…`, from a buffer) it
    signalled EndOfDxe and booted Ubuntu; installed, the same one-shot
    was loaded by its path and booted Ubuntu, signalling EndOfDxe
    again. Ubuntu's GRUB 2.14 (`grub-mkimage` from
    `grub-efi-arm64-bin`, embedded config `chainloader
    /xrboot-test.efi`, `boot`, `exit`) as a one-shot: its
    `chainloader` (`LoadImage` with the file's device path) loaded the
    copy, which booted Ubuntu; under the previous payload the same
    image got `error: cannot load image` and returned. GRUB's `reboot`
    is a cold reset, which loses that boot's log as a power cut does;
    GRUB's `$cmdpath` stays empty, `$root` is `hd4,gpt45`.

The null and marker drivers were removed after stage 3 (git history).
The Python packer (`build_stage1.py`, `build_launcher.py`) gave way to
`ToolsFvPkg/ToolsFvPkg.fdf`, which makes the same image (`c2f20e61…`).
LinuxBoot became XrBoot (`Payloads/XrBoot`, `XrBootPayload.efi`,
`xrboot:` log lines) and its partition `LINUXBOOT` became `XRBOOT`.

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
   → **the launcher runs here**.
   `QuestPrepareEnvironment` also disables the UEFI watchdog and
   signals ReadyToBoot first. Quest mode changes nothing else before
   ABL; `mIsQuefiMode` only renames the ExitBootServices log to
   `logfs:\UefiLog_QUEFI.txt` (which doesn't fit, see UEFI logs).
7. ABL. If it returns: `QuestCoreSetupAfterABL` 0x180cc launches
   `fv2:\SamsungQuestApp` (main uefi FV, not toolsfv).

Normal boot: FV mounted, no Dispatch → the launcher stays idle.
Other Dispatch callers: `BootFromRemovableMedia`,
`BuildMediaBootOptionList`, `PlatBdsStartPxeBoot`,
`BdsLibConnectAllDriversToAllControllers`, `BdsLibConnectDevicePathEx`.

EndOfDxe: `PlatformBdsInitSequence` signals it (the QcomBdsPlatform
protocol's `SignalEndOfDxe`, `PlatformBdsSignalEndOfDxe` 0x15138)
only after `PlatBdsLaunchDefaultApps`, which ends in
`WaitForKeyAndShutdown` when ABL returns. So no boot of the headset
signals it, and nothing installs DxeSmmReadyToLock.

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
- Keys are read before that, once: ConIn `ReadKeyStrokeEx`, then
  `Reset`. The ScanCode is a mask: VolUp 1, VolDown 2, Power 0x80.
  VolUp+VolDown (with or without Power) → Odin, VolUp+Power →
  recovery (also clears the reason). VolUp alone only matters with
  the factory UART jig (`SecUpdateKernelCmdline`, `console=ttyMSM0`);
  otherwise `jig_status = 0` and a normal boot.
- `RecoveryInit` boots recovery for `boot-recovery` or
  `boot-fastboot` in the `misc` BCB, whatever the reason.
- `LinuxLoaderEntry` calls `LongPressPwrKeyCheck` 0x4d800 only while
  the timer reads under 2000 ms: without a cable it shuts down unless
  Power stays held until then. In a quest boot ABL starts at about
  3.0 s, so an application may take as long as it likes.
- Kernel, ramdisk and DTB go to the "Kernel" region (0xA8000000,
  256 MiB, see below), `Reserv` in `uefiplat.cfg`: no allocation of
  an application can overlap it.

## Keys (ButtonsDxe)

`firmware/azci/UEFI/modules/ButtonsDxe.efi.i64`. VolUp is a GPIO,
VolDown and Power come from the PMIC PON real-time status. ConIn
queues one key per press, the mask held at its first change; a read
consumes it and `Reset` re-arms it, so a held key is reported again
after a `Reset`. Reading ABL's way (read, `Reset`) therefore hides
nothing from ABL: Odin and recovery still worked after the launcher's
reads (history 8). The SDAM keypress latch was always 0.

- Booted by the power key: Power still held at 2.6 s (where the
  launcher runs) and released at 5.0 s, so Power alone means no key.
- VolDown+Power held about 7.9 s resets the PMIC, also in UEFI; the
  next boot's reason is 0x13 (`MANUAL_RESET`). Under Linux Samsung's
  `sec_crashkey_long` panics first, at 6.6 s.
- PON reasons (PwrOn `GetPonReasons` +0x78): battery attach
  0x20008340, warm reboot 0xA0010001, power key 0x60800180. With the
  battery attached the headset powers on by itself.
- In an application (history 9): one event per press without a
  `Reset`, presses 200 ms apart all arrive. ScanCode VolUp 0x1, VolDown
  0x2, Power 0x80, no Unicode character, no shift or toggle state.

## Display (DisplayDxe)

`firmware/azci/UEFI/modules/DisplayDxe.efi.i64`, ABL's side in
`firmware/azci/abl/modules/LinuxLoader.efi.i64`. One GOP handle,
device path `VenHw(9042A9DE-…)` (the GOP GUID itself): 3552x3840,
PixelBlueGreenRedReserved8BitPerColor, 3552 pixels per line, frame
buffer 0xBFC00000, 0x3408000 bytes. It is the left panel only.

- The first `SetMode` (`DisplayDxe_SetMode` 0x23B8, done before the
  launcher runs) lays out one frame buffer per panel in "Display
  Reserved" (the DT's `splash_region`, 0x7E90000 bytes), 256-byte
  aligned, zeroes the region and sets both displays' mode count to 1.
  `MaxMode` stays 7, so `QueryMode` fails for modes 1 to 6.
- Each `SetMode` also rebuilds the volatile variable
  `DisplayPanelConfiguration` (`gQcomTokenSpaceGuid`): Qualcomm's
  ` msm_drm.dsi_display0=`/`1=` with the panel nodes, then Samsung's
  `update_cmdline` adds the panel IDs. ABL appends it to the kernel
  command line, XrBoot too ([XRBOOT_HACKS.md](XRBOOT_HACKS.md)).
- The GOP interface has two more entries: +0x20
  `QuerySecondaryMode (This, Mode, &SizeOfInfo, &Info, UINT8 Flags[4])`
  for the right panel's mode (3552x3840, the same format) and +0x28
  `SecondaryBlt`, Blt's signature for display 1. ABL calls them
  `QueryModeSS` and `BltSS` (`GlibBltOperationInit`). Flags 2 and 3
  are the left and right display's state 16, in which Blt does
  nothing; both were 0.
- Blt writes the frame buffer of its display
  (`gDisplayCtx.FrameBuffers`) and only cleans the cache when the
  region is mapped cached: no panel kick, the panels scan out
  continuously.
- ConOut (modes 80x25, 80x50, 100x31) isn't on the GOP handle, so text
  lands in the RAM log only. The HII font protocol is there.
- At 2.7 s, where the application runs, the left panel is dark but for
  a little at its top left (x 27-693, y 30-270), the right one black.

The display modules are canted outward (about 6°), so one picture
centered on both panels doesn't fuse, which is what Odin's download
screen shows. ABL's boot logo (`GlibDrawBootImage`, `gImgBootBlack`
and `gImgBootBlackSub`, its own JPEGs per eye) is centered at x 2100
on the left panel and x 1452 on the right one: 324 px toward the nose
from the panel center, the same rows (1760-2160), no distortion
correction. That fuses as a plane a little ahead, and so does
GopProbe's target placed the same way.

## ABL's boot steps

What ABL's `BootLinux` 0x14d30 does before the jump. XrBoot's
stock-kernel mode (history 7, removed with the bundles) replayed it;
through the EFI stub only the KeyMint part is left (Boot manager).

- Layout (`UpdateBootParams`): variables `KernelBaseAddr` and
  `KernelSize` (`gQcomTokenSpaceGuid`, 0xA8000000 and 0x10000000);
  kernel at base + text_offset, ramdisk at the region end - (its
  size rounded to a page + a page), DTB 2 MiB + a page below it.
  `GZipPkgCheck` 0x16e10 adds a random physical offset
  (`KaslrGetAddr` 0x14750: (rand & 0x3F) << 15) and records it at
  0xB01FF000 (`kaslr_region`: magic 0xCDEFCDEF, offset). Neither
  the kernel, its modules nor uH reads it. The stock mode used offset
  0 and wrote the record.
- `ClearRticMpData` → `TxMpdatatoQhee` 0x3a290: SCM 0x02001901,
  param id 0x43, {kernel physical base, MP data 0, 0}, once per boot.
  This DT has no `qcom,rtic-id`, so ABL never sends MP data. Gunyah
  handles it itself (`hypvm` `kp_notify_rtic_dtb_location` 0x3aeb4)
  and keeps the first nonzero base for Qualcomm's kernel protection
  (KP), which never starts here: its handlers are only registered
  when the HypX module slot is free, and Samsung's uH takes it
  (`hypx_register_callbacks` 0x6c70). The base's only reader, SMC
  0x02001907 (`kp_fetch_mpdata_and_protect` 0x3b260) from
  `qcom-scm.ko`, answers -3 on every boot, ABL's included
  (`scm_mem_protection_init_do: SCM call failed 0, resp -3`).
- `GetVmData` 0x3cb90: SCM 0x02000609, `Results[1]` is the hypervisor
  boot info ("Hyp version: 1"). XrBoot asks for its DTBOs the same
  way ([ABL's device tree](#abls-device-tree)).
- uH (`maybe_ReserveUhRegions` 0x22450, `uh_call` 0x21cc0, SMC
  0xC300C000): command 0, command 2 per RAM partition (base, length),
  command 4 (&base, &size) → guest region 0xB1000000+0x1E00000, which
  goes into `/reserved-memory/uh_guest_region`.
- `SignalNormalBooting` 0x14a70: event group
  `7AB77467-16CC-4B13-A983-38D1E3072DA1`. DisplayDxe then keeps the
  panel on at ExitBootServices (`normal_uefi_exit (1)`, otherwise
  `(0)` and the panel is switched off).
- KeyMint, in `LoadImageAndAuth` before `BootLinux`, only if
  VerifiedBoot protocol (`8E5EFF91-21B6-47D3-AF2B-C15A01E020EC`)
  `VBIsKeymasterEnabled` (+0x50) says so (`androidboot.keymaster=1`):
  QSEECOM protocol (`A74862CE-680F-4FE1-A311-DF41F4030391`) starts app
  `keymaster` (`KeyMasterStartApp` 0x7b70, `GET_VERSION` 0x200, major
  > 1), then `GET_DATE_SUPPORT` 0x215, `SET_ROT` 0x201 {SHA-256 of
  the vbmeta public key (1032 bytes, = ABL's `OEMPublicKey`) ‖
  unlocked byte} and `SET_BOOT_STATE` 0x208 {unlocked 0, SHA-256 of
  the key, green 0, os_version >> 11, patch level}
  (`KeyMasterSetRotAndBootState` 0x7d5c), `SET_VBH` 0x211 {SHA-256 of
  all vbmeta images = `androidboot.vbmeta.digest`}
  (`SetVerifiedBootHash`), and at the end `VBSendMilestone` (+0x20).
  os_version comes from the `boot` header (+16); the patch level, with
  date support, from vbmeta's `com.android.build.boot.security_patch`
  ((Y * 16 - 32000) | D << 11 | M), else os_version & 0x7FF. The
  TA overwrites the request buffer, so the payload logs what it
  computed, not what came back.
- After ExitBootServices: `DisableHypUartUsageForLogging` 0x3ce40
  (SMC 0x86000000) when the VM query worked, `PreparePlatformHardware`
  0x113d0 (clean, caches and MMU off), jump with x0 = DTB.
- Not done by the stock mode: AVB, bksecapp `bl_boot_complete`, the
  logo, x1/x2 = memory base/kernel offset (the kernel only warns about
  them).

The DTB is `/sys/firmware/fdt` captured on the headset, the DT ABL
passed (it holds identifiers, so it stays in `build/linux`); the build
takes the command line from its `bootargs` without `bootconfig` and
with `log_buf_len=4M`, and drops the initrd properties. The kernel
zeroed `kaslr-seed` in it, so there is no KASLR. The stock mode's
initrd was our uncompressed cpio followed by the `vendor_boot` ramdisk
read at boot (lz4, 13.8 MB), pinned by size and CRC32.

## ABL's device tree

ABL builds the DT it passes from a base tree for the SoC in
`vendor_boot` (two: `anorak`, msm-id 0x225, and `anorakp`, 0x289) and
the `dtbo` overlay for the board revision in SMEM item 135
(`GetBoardMatchDtb` 0x21110, `ReadDtbFindMatch` 0x1DD80: the exact
revision wins, otherwise the highest below it; the table entries carry
no IDs, so it reads each overlay's `qcom,board-id`). Revision 24 here
gives entry 22, r22. Against the same base and overlay merged by
libfdt (`fdtoverlay`), compared by names only:

- Root: `compatible`, `model` and `qcom,board-id` become the overlay's
  (libfdt's merge keeps the base's).
- Added nodes: `/hypervisor` with `qcom,gh-watchdog`, `qcom,gunyah-vm`
  and `qcom,resource-manager-rpc@…` (Gunyah's DTBOs, `GetVmData`), and
  in `/reserved-memory` `uh_guest_region`, `uh_heap_region` (uH) and
  `kaslr_region` (ABL's KASLR record).
- Added properties: `/chosen` `kaslr-seed`, `linux,initrd-start` and
  `-end`; `/ddr-regions` `region0` to `region2`; `/memory`
  `ddr_device_type`; `/firmware/qcom_scm` `interrupts` and
  `qcom,max-queues`, with a second `compatible`; `/soc/timer`
  `always-on`.
- Changed: `/chosen` `bootargs`, `/memory` `reg` (16 → 128 bytes) and
  `/reserved-memory/splash_region` `reg`.
- Nothing else but phandle numbering (libufdt numbers the overlay's
  nodes differently: `phandle`, `parent-node`, `pinctrl-N`,
  `qcom,rproc-handle`) and `__symbols__` (libfdt adds the overlay's
  566, ABL doesn't).

The kernel tree's `anorakp.dtb` with its r22 differs from the
headset's pair only in `/chosen` `bootargs` (the headset's has
`cgroup.memory=nokmem,nosocket`), two `qcom,iommu-group` references
and three phandles. The EFI stub rewrites `/chosen` and keeps
`/memory`; only the memory reserve map goes, and RAM comes from the
EFI memory map.

Where the additions come from, and who reads them in our build:

- Gunyah's resource manager writes overlays at boot (the strings are
  in `hypvm_resource_manager.elf`): `/hypervisor`, `/firmware/qcom_scm`
  and the timer's `always-on`. ABL asks for them with SCM
  `HYP_INFO_GET_HYP_DTB_ADDRESS_ID` 0x02000609 (`GetVmData` 0x3CB90):
  result 1 is `HypBootInfo` (magic 0xC06B0071), a page outside UEFI's
  memory map that `MapHypInfo` 0x3D0D0 adds to the GCD; `SetHypInfo`
  0x3D2F0 takes up to 4 overlay addresses from `primary_vm_info`, and
  `DTBImgCheckAndAppendDT` applies them after the board's. Readers:
  `gh_virt_wdt` (`qcom,gh-watchdog`), `gh_rm_drv` (`qcom,gunyah-vm`,
  the resource manager's message queues), the arch timer
  (`always-on`); nothing reads `qcom,max-queues`.
- `UhSetupAndReserveRegions` 0x22450 (from `UpdateDeviceTree`
  0x23460) registers RAM with uH and reserves `uh_heap_region`
  (0xB0200000, 0x40000), `uh_guest_region` (uH command 4) and
  `kaslr_region` (0xB01FF000, a no-map page). Only the reserved-memory
  core reads them, by their `reg`.
- `UpdateSplashMemInfo` 0x25290 sets `splash_region`'s `reg` from the
  UEFI variable `DisplaySplashBufferInfo` (`gQcomTokenSpaceGuid`, frame
  address and size); `msm_drm` (`sde_kms.c`) reads the region.
- `GetDDRInfo` 0x24E30 gives `/memory` `ddr_device_type`: the DDR
  info protocol (`1A7C0EB8-5646-45F7-AB20-EAE5DA4640A2`)
  `GetDDRDetails` +0x08 fills 0xD8 bytes, byte 1 is the type (8,
  LPDDR5, here); only when `Revision` (+0x00) >> 16 is above 4.
  Readers, through `of_fdt_get_ddrtype()`: `msm_video` (without it
  `msm_vidc_anorak_check_ddr_type` fails the probe), `msm_drm` (UBWC
  highest bank bit 2 instead of 3, bandwidth limits 7 instead of
  16 GB/s), the camera (LPDDR4 UBWC settings) and `msm_eva` (sends
  the CDSP 9 instead of 8). `kgsl` and `dcvs` have no per-type nodes
  in this tree.
- `AddDDrRegion` 0x26B80 adds the `/ddr-regions` (`AddDDrRegionNode`
  0x28010). No reader: `mem-offline` isn't configured.
- `GetRandomSeed` 0x25DC0 zeroes what EFI_RNG gives it, so `/chosen`
  `rng-seed` (64 values, which the kernel consumes and turns into
  NOPs) and `kaslr-seed` are zeros.

An ABL boot on 2026-10-30 (the one-shot `android`) passed the same
tree as the one captured on 2026-10-26, but for the resource manager
node: `qcom,resource-manager-rpc@` and its `reg` hold message-queue
capability IDs that change on every boot. Until history 15 our boots
had the captured tree's stale ones.

Until 2026-11-18 XrBoot built the tree the same way from a directory
with the kernel build's base trees and overlays (a `devicetree` key
naming a directory). The 5.10 kernel now ships a complete tree per
board revision, and XrBoot only applies Gunyah's overlays to the tree
it is given (`DeviceTree.c`, `Overlay.c`,
[XRBOOT_HACKS.md](XRBOOT_HACKS.md#device-tree)). What that flow
established:

- Choice: ABL scores every tree (`ReadDtbFindMatch`). A base must
  carry the chip's ID in `qcom,msm-id` (low 16 bits, bit 55); the
  exact SoC version beats a lower one, and of the lower ones the
  highest wins (XrBoot broke a full tie by the file name). An
  overlay's `qcom,board-id` must have the platform type (PlatformInfo,
  38 here) in its low byte (bit 54), and its revision byte must not be
  above SMEM 135's; on a tie the higher revision wins
  (`GetBoardMatchDtb`). XrBoot scored the same fields: ChipInfo
  `GetChipId` +0x18 and `GetChipVersion` +0x08, PlatformInfo
  `GetPlatformInfo` +0x08, SMEM `SmemGetAddr` +0x10 (no `This`).
  Foundry, PMIC, DDR size, OEM ID and the variant version also count
  in ABL; they are equal or absent in these trees.
- Merge: ABL's libufdt (`ufdt_overlay_apply` 0x51F30) first lets the
  overlay's root properties replace the base's where the base has
  them (r22's `model`, `compatible`, `qcom,board-id`), adds the base's
  highest phandle to the overlay's (XrBoot refuses an overlay
  that this would take past 0xFFFFFFFE), resolves `__local_fixups__` and
  `__fixups__` against the base's `__symbols__`, then merges each
  fragment: properties replaced in place, new ones and new nodes
  appended. A fragment whose target is missing is skipped (an error
  print and on), the overlay's `__symbols__` are never added. libfdt
  differs in all three and puts new nodes first, and its flat
  searches made r22 take 2.8 s on the headset. `Overlay.c` parses the
  base and the overlays into nodes once, merges as libufdt does and
  writes the tree once. Since the directory flow went it leaves the
  root properties alone and drops a fragment with an unknown label
  instead of failing.
- Paths (`target-path`, `__symbols__` values, fixup locations) go
  through `ufdt_get_node_by_path_len` 0x56D90: names compare whole,
  unit address included; a path without a leading `/` starts with an
  `/aliases` property of that tree, whose value is walked from the
  root with its NUL (one ending in `/` finds nothing), and the rest
  from there. None of our trees use one.
- Gunyah's overlay (1444 bytes): `/hypervisor` for `/`,
  `status = "disabled"` for `/soc/qcom,wdt@17410000` (not in this
  tree, so skipped), `always-on` for `&arch_timer` and the
  `/firmware/qcom_scm` properties. The boot info page was 0x804F2000,
  the overlay right behind it at 0x804F2080 with 0xF80 bytes (the
  rest of the page) as its `linux_aarch64[0].dtbo_size`. ABL ignores
  the size; XrBoot skips an overlay whose header claims more.
- With the headset's own `anorakp` and r22 the merge gave ABL's tree
  node for node and property for property, in the same order, but
  for this boot's resource manager IDs, `/memory` `reg` and what
  XrBoot left out (`kaslr_region`, `/ddr-regions`).
  With the kernel tree's pair the differences above remained (two
  `qcom,iommu-group`, three phandles) plus the order of `qcom,vidc`
  and `qcom,cvp` in `/soc` and of `__symbols__`, which is the kernel
  tree's own. All 48 pairs of the kernel build gave libfdt's tree.

ABL's dynamic command-line options come from: `CcicCheckActive`
(SEC CCIC protocol `BFAB1BE9-…`, +0x10, `(INT32 *Active)`), the sales
code in `param` (the last MiB, `sec_param_data` +0x1D0, 4 bytes) and
the board revision (SMEM 135 byte 16).

## /init (`initramfs/init.c`, no libc)

- Loads the modules in the order libmodprobe gives `modules.load`
  (hard deps reversed, soft pre/post deps), computed at build time.
  It equals the order of a normal boot's first stage.
- Passes each module its `module.option` words from
  `/proc/cmdline` the way the kernel reads them for built-in code
  (and `Hacks.c` for XrBoot's options): split as `next_arg` splits
  them, up to `--`, with or without a value, a leading quote kept
  (`"m.a=b c"` gives `"a=b c"`), a key with a quote in it skipped, and
  no bare `m.--` (the module would stop at it).
- `/init --option NAME` prints NAME's last value before `--`, read
  the same way (quotes dropped as the kernel drops them), and fails
  without one. `rc` takes `rd.galaxyxr.rootimg=` and
  `rd.galaxyxr.keymint=` from it, so it reads them as XrBoot does: an
  entry's quoted `"rd.galaxyxr.keymint=…"` counts, one after `--`
  doesn't.
  libmodprobe and kmod pass them too, each a little differently
  (neither stops at `--`). ABL's command line has options for
  `msm_drm`, `sec_debug`, `softdog`, `common_muic`, the PD and battery
  drivers and a few more.
- Waits up to 30 s, busy, for `PARTNAME=logfs` in sysfs (no
  devtmpfs), mknods and mounts it (vfat is built in) and writes the
  kernel log to `kernel.log` (`xrboot.log` is XrBoot's), at
  most free space - 128 KiB (the
  tail if it must cut), then reboots. With these modules a reboot is
  warm, so the log is also in the next boot's `/proc/last_kmsg`.
- With `/bin/busybox` in the initramfs it execs `busybox init`
  instead, without waiting for logfs (fds 0-2 are closed, "unable to open an initial console",
  hence `/dev/null` in the cpio); `rc` and `inittab` set up the USB
  shell ([SHELL.md](SHELL.md)).

The lists are the kernel tree's (`Documentation/galaxyxr/samsung-build`),
taken as Qualcomm's `build.config.msm.common` takes them:
`modules.list.anorak` becomes `vendor_boot`'s `modules.load`, the first
stage (113 here; 5 of its names aren't built), and every other module
goes to `vendor_dlkm`, the second stage (290, in `modules.order`), both
without `modules.vendor_blocklist.anorak` (of it only `llcc_perfmon` is
built) and the second without `wlan`, which `rc` loads after giving
cnss the MAC. Until history 19 they came from the headset's
`vendor_boot` ramdisk: its `modules.load` is the same first stage, and
`modules.load.recovery` gave 223 for the second, without audio, camera,
video, EVA, HDMI, `autofs4` and nftables, which Ubuntu's udev loaded
anyway. Only 167 of today's 336 had a modalias, 248 with their
dependencies: `rpmh_regulator`, the watchdogs, `s2dos05`/`s2dos07` and
the charger have device-tree matches but no `MODULE_DEVICE_TABLE`, so
hotplug loading alone would leave them out.

With busybox, `/init` loads the first stage; `rc` mounts `/vendor` and
then runs `/init /toolsfv/modules.late` for the second, as Android
loads `vendor_dlkm`. Without busybox only the first stage loads.
Started like that (not as PID 1),
`/init` loads just the list it is given, with the same options. Some
drivers compare a firmware file with their chip at probe: before
`/vendor` the touchkey (`abov_tk_t396`) gave up and never bound (no
`sec_touchkey`), and the pogo PD controller (`pdic_s2mm006`) skipped
its check. With the firmware there the PD controller finds the chip's
version (41) and skips the flash, as on Android.

`msm_drm` crashed in the stock kernel's run 8 only because `/init`
passed no options:
without `msm_drm.dsi_display0`/`dsi_display1` (ABL's boot panels) both
DSI displays request `dsi_prop` firmware, both callbacks bind at once
and the second `ss_panel_init` adds a list entry twice. With them it
takes the boot display path (`boot_disp_en=1`), binds
`XR2_SONY_ECX344A` and `_SUB` and keeps UEFI's continuous splash:
`card0` (DSI-1, DP-1, Virtual-1) and `card1` (DSI-2), both panels
connected, 3552x3840 at 90 Hz.

## /data in our boot

Layers, as Android sets them up (`fstab.qcom` in the vendor ramdisk):

- `userdata` (`sda36`): dm-default-key `aes-xts-plain64`, `allow_discards
  sector_size:4096 iv_large_sectors`, over the whole partition; the
  64-byte key is vold's metadata key in `/metadata` (ext4,
  `vold/metadata_encryption/key`). No f2fs superblock is visible
  without it.
- f2fs with file encryption v2 (`aes-256-xts:aes-256-cts`,
  `inlinecrypt_optimized`, no hardware-wrapped keys). The system key
  (`/data/unencrypted/key`) covers `/data/local/tmp`;
  `/data/unencrypted/ref` holds its key identifier.

vold key directories: `secdiscardable` (16 KiB), `keymaster_key_blob`
(the TA's blob + SHA-256 of it, which Samsung's HAL appends and
checks), `encrypted_key` (12-byte nonce, AES-256-GCM of the key,
16-byte tag), `version`, and Samsung's `rot` (16 bytes; vold's
`checkRotStr` compares it, the TA enforces the binding itself). The
application ID is SHA-512 of "Android secdiscardable SHA512" padded
with zeros to 128 bytes, then `secdiscardable`. Decrypt: begin
(DECRYPT, the blob, GCM, MAC length 128, no padding, the nonce, the
application ID), update with ciphertext and tag, finish.

KeyMint is Samsung's TA `skeymast` (`libskeymint_cli.so`, symbols
kept), loaded from `/vendor/firmware_mnt/image` (`apnhlos`, vfat):

- Distinguished name `alt.<64 hex>.skeymast`, 77 bytes. The kernel's
  `qseecom_start_app` (`smcinvoke_kernel.c`) passes a 64-byte buffer
  to `IQSEEComCompatAppLoader.loadFromBuffer` and fails with
  `SMCI_OBJECT_ERROR_SIZE_OUT`, and this kernel has no
  `/dev/qseecom`. The kernel tree's `user_qsee`
  (`drivers/soc/qcom/user_qsee.c`, `CONFIG_QCOM_USER_QSEE`,
  `/dev/qsee`, from `../dev/qsee_cli`, which still serves the stock
  kernel) does the same with 256 bytes: client env
  (`get_client_env_object`), loader UID 122, `lookupTA` or
  `loadFromBuffer` with the image from
  `firmware_request_from_smcinvoke`, then `sendRequest`. Objects made
  in kernel context must be invoked from it (a userspace ioctl on
  them oopses) and released before the process's files go away.
- Requests: `[u64 length][DER]` in 102528-byte in and out buffers.
  `KM_INDATA ::= SEQUENCE { ver 3, km_ver 100, cmd, pid INTEGER,
  int0 [0], long0 [1], long1 [2] INTEGER OPTIONAL, bin0 [3], bin1 [4],
  bin2 [5], key [6] OCTET STRING OPTIONAL, par [8], ak_par [9] SET OF
  KM_PARAM OPTIONAL, sk_bin [10] IMPLICIT SEQUENCE OF OCTET STRING
  OPTIONAL }`; `KM_OUTDATA` (`ver, cmd, pid, err`, `int0 [0]`, `long0
  [1]`, `bin0 [2]`, `bin1 [3]`, `par [4]`, `log [5]` = the TA's log
  lines); `KM_PARAM ::= SEQUENCE { tag INTEGER, i [0] INTEGER OPTIONAL
  (enum, uint, bool, date), b [1] OCTET STRING OPTIONAL (bytes) }`.
  Commands: 3 characteristics, 8 begin (int0 purpose, key, par;
  long0 = handle), 9 update and 10 finish (long0 handle, bin0 input,
  finish bin1 signature; output bin0), 15 configure.
- Every connection must configure first (bin0 build type, par:
  0x30000325/0x300002C1 os version 140000, 0x30000326/0x300002C2
  patch 202602, 0x30000332/0x300002CE vendor patch 20260205, from
  vbmeta's `com.android.build.system.os_version`,
  `.system.security_patch` and `.vendor.security_patch`). XrBoot
  reads them at boot and passes
  `rd.galaxyxr.keymint=140000,202602,20260205`, `rc` hands them to
  `unlock_data` (`-v`, `-p`, `-V`, required). They
  used to be the build's: in AOSP's KeyMint a key blob from a newer
  patch level than the configured one is `INVALID_KEY_BLOB`
  (`CheckVersionInfo`), so after an Android update `/data` would have
  stayed locked until a rebuild. Its log shows the TA's root of trust (locked,
  green, verified boot key and hash). Begin needs Samsung's tag
  0x60000320, the current time in milliseconds.

`initramfs/unlock_data.c` does it on the headset: `metadata KEYDIR DEVICE
NAME` creates `/dev/mapper/NAME` (`-r` read-only), `fbe KEYDIR
MOUNTPOINT` adds the key with `FS_IOC_ADD_ENCRYPTION_KEY` and prints
its identifier. Run 10's boot: identifier equal to vold's `ref`,
`/data/local/tmp` readable, the Ubuntu images' ext4 magic intact.

## Ubuntu from our boot

The new_world image (`../dev/galaxy_xr_new_world`) boots with
systemd as PID 1 straight from `rc`, without Android. First done on
the stock kernel (history 7, runs 13-19); our kernel's differences
are in the next section.

- No devtmpfs in this kernel, and systemd needs `/dev` to be a mount
  point: `rc` mounts a tmpfs on `/dev` before `mdev -s`, so it can be
  moved into the image with its nodes and `/dev/pts`.
- `pivot_root` refuses the initramfs (rootfs has no parent mount).
  `rc` moves `/sys` (with configfs and the gadget), `/dev`, `/data`,
  `/vendor_dlkm`, efs and `/proc` into the image, binds `/vendor` (with
  `/vendor/firmware_mnt`) and `/run` and sends SIGQUIT to busybox init. Its restart action, run as PID 1, is
  `switch_root /newroot /usr/lib/systemd/systemd`. The restart first
  runs the shutdown action, so `rc stop` skips `umount -a -r` when
  `/tmp/switch_root` exists.
- Kernel threads share PID 1's root (`CLONE_FS`), so after the switch
  firmware loads resolve in the image: `firmware_class.path` is
  `/run/firmware`, links into `/vendor`, which is why both go along.
- `/dev/watchdog` is softdog (a module); the image's systemd pets
  it (`RuntimeWatchdogSec=10s`).
- f2fs mounts read-write with `noatime,inlinecrypt` and the defaults
  otherwise (not Android's `fsync_mode=nobarrier`, `reserve_root`).
- On shutdown `/data` can't be remounted read-only or unmounted: the
  loop device holds the image. systemd 261 moves it to
  `/run/shutdown/mounts`, enters its exitrd and there unmounts
  `/oldroot/run` (taking `/data` along, hence ENOENT on that path
  later) and `/oldroot`, then detaches the loop, which releases
  `/data`: `userdata` is removed before the reboot (both shutdowns on
  2026-10-31). Android mounts it fine afterwards. Android logs
  `F2FS-fs: Node block address is NULL` on normal boots too.
- The image's own services still expect new_world's `/.oldroot`:
  `qca-bt-bridge` reads `/.oldroot/vendor/firmware` and the BT
  address in `/.oldroot/mnt/vendor/efs`. Not provided: only
  `/vendor`, `/vendor_dlkm` and `/data`.
- Wi-Fi, as Android's `init.target.rc` and `macloader.rc` do it:
  `1 > /sys/kernel/cnss/recovery` (without it any WLAN failure
  panics: `subsys-restart: Resetting the SoC wlan crashed`), the MAC
  from efs `wifi/.mac.info` to `/sys/wifi/mac_addr` (Samsung's cnss
  waits 10 s for it, then the firmware's default MAC gets another DHCP
  lease), `insmod qca_cld3_kiwi_v2.ko` (cnss defers it), then
  `1 > /sys/kernel/cnss/fs_ready` starts the cold boot calibration:
  about 7 s, then mission mode and `wlan0`. Calibration loads firmware
  across the switch, so `/vendor` and `/run` are bound, not moved: a
  moved `/vendor` made the first `kiwi/amss20.bin` load fail (run 15).
- Calibration, read-only at Android's paths: `efs` at
  `/mnt/vendor/efs` (display, camera, BT and Wi-Fi addresses),
  `sec_efs` at `/efs` (IPD, amplifiers) and `persist` at
  `/mnt/vendor/persist` (the sensors registry with the IMU factory
  calibration).
- The panels are high-brightness OLEDs, so nothing static may stay on
  them. `rc` switches every active CRTC off at 5.1 s (`panels_off`:
  the first opener is DRM master, legacy `SETCRTC` without fb and
  mode). `msm_drm`'s last close doesn't: with the splash still up it
  only flushes and returns. The image's KWin then takes both cards and
  leaves the panels off; new_world's Ubuntu finds them off too.
- Still missing: sound, Bluetooth, the remote processors (offline;
  Android boots ADSP through `/sys/kernel/boot_adsp/boot`).

`super` (`sda29`) is non-A/B: LP metadata 10.0 at 12 KiB, slot 0,
`odm`, `product`, `system`, `system_ext`, `vendor` and `vendor_dlkm`,
each one linear extent, all ext4. Android stacks dm-verity on top;
`initramfs/map_super.c` maps them read-only without it.

Firmware: Android's ueventd looks in `/etc/firmware`, `/odm/firmware`,
`/vendor/firmware`, `/firmware/image` and `/vendor/firmware_mnt/image`;
only the two vendor ones exist. They share `a740v3_zap.*`, and
`firmware_class.path` makes the `apnhlos` copy win, also on Android.
`rc` links the entries of both, `apnhlos` first, into `/run/firmware`,
which `firmware_class.path` names. It used to add
`/lib/firmware/RELEASE` → `/vendor/firmware` to the image instead,
and the camera's `CAMERA_ICP.b09` got `ELOOP` on every `/lib/firmware`
path: `cam_icp_subdev_open` loads the `.mdt` and its segments
(`qcom_mdt_load`) inside the subdevice's `open()`, lookups nested in a
path walk count their symlinks against it (`set_nameidata`, at most
40 per syscall; mainline does the same), and each file took 4 (`/lib`
→ `usr/lib` on three of the kernel's tries, then the release link).
Through `/run/firmware` each takes one.
Drivers that load firmware at probe (`/init`'s module pass) fail
before `/vendor` is mounted unless the kernel parks the request in the
sysfs fallback: the touch key and USB-C PD firmware update checks
fail, the rest (GPU, Wi-Fi chip, amplifiers, CVP) asks later, when it
is there.

Modules: `vendor_dlkm` has 262, its `modules.dep` names them
`/vendor/lib/modules/…` (a symlink in `vendor`). 221 are also in the
vendor_boot set that `/init` loads; the rest is the audio stack,
`camera`, `msm_video`, `msm-eva`, `hdmi_dlkm`, `mmrm_test_module`,
`stub_dlkm` and the Wi-Fi drivers (`qca_cld3_kiwi_v2`,
`qca_cld3_qca6490`). `msm_drm` is in both. Android's `modules.blocklist`
is the same in both (64 names; present here: `llcc_perfmon`,
`mmrm_test_module`). In run 14 udev loaded 14 of them, without errors;
`msm_video` booted its firmware. `modprobe qca_cld3_kiwi_v2` loads,
then cnss defers the driver for cold boot calibration (Android's
`cnss-daemon` and the Wi-Fi HAL writing `ON` to `/dev/wlan`).

## Our kernel through the EFI stub

The payload boots a kernel through its EFI stub from the `XRBOOT`
partition, first in the bundle's `--efi-stub` mode, now as the boot
manager. Both the stock GKI kernel and a `galaxyxr_defconfig` build of
the Samsung kernel tree have one; the stock kernel hangs without
ABL's uH setup.

- `XRBOOT`: `pad` on LUN 4 (`sde45`, 223 MiB), FAT16 with 4 KiB
  sectors and clusters like logfs, labelled `XRBOOT` (`LINUXBOOT`
  until 2026-10-31). In the PIT
  each of LUNs 1-5 ends with a `PAD` remainder record without an
  image: `sdb4` 15.4 MiB, `sdc3` 15.7 MiB, `sdd4` 30.5 MiB, `sde45`
  223 MiB, `sdf2` 24.7 MiB. The PIT lays the LUNs out smaller than
  this headset's (LUN 4: 384 of 512 MiB), the pads take the rest. They
  were zeros and no LUN is write-protected (`lun_write_protect` 0 on
  all six). `XRBOOT` was on `sdd4` first, which neither a normal
  boot nor Android wrote to; it is zeros again. UEFI's FAT driver binds
  to a pad after `ConnectController`; the boot manager connects the
  partitions in turn and takes the first FAT volume labelled
  `XRBOOT`, whatever its GPT name.
  On a second headset, shipped with I610UEU1AYIA, the GPT is the same
  but `sde45` was not blank: about 58 MiB of images between 33 and
  210 MiB into it, left by the factory binary I610FAU1AYI1
  (2025-09-03), which laid LUN 4 out differently (a `devinfo` record,
  a `logfs` FAT with XBL boot logs, a `uefivarstore` table, `qupfw`,
  firmware volumes and other signed ELFs). `xrboot --make-xrboot`
  erases such a pad, `--install` only formats a blank one.
- Handover: the DTB as the FDT configuration table (the stock UEFI
  installs none), the initrd through `LoadFile2` on the
  `LINUX_EFI_INITRD_MEDIA_GUID` device path, the command line as
  `LoadOptions`, then `LoadImage`/`StartImage`. The stub does the rest.
  `efi=noruntime,novamap`: no runtime services, no
  `SetVirtualAddressMap`. 5.10 prints "installing virtual address map"
  either way.
- Of ABL's steps only the KeyMint root of trust and milestone (for
  `/data`) and the device tree with the hypervisor's overlays: no uH
  calls, no RTIC kernel base, no UART handover, no `kaslr_region`
  record. No "normal booting" event, so DisplayDxe switches the
  panels off at ExitBootServices.
- Memory: the stub kernel takes RAM from the UEFI memory map only.
  That map lacks about 1 GiB of ABL's `/memory`, among it Samsung's
  debug region at 0x800000000-0x800B00000. `sec_log_buf` and the other
  SEC debug drivers reach their reserved regions there through
  `phys_to_virt` (not `no-map`), which faults when the RAM isn't in
  the linear map, and `CONFIG_PANIC_TIMEOUT=-1` reboots at once: runs
  1 and 2 reset a few seconds after the stub with no log. The payload
  now wraps `GetMemoryMap` while the stub runs and adds the parts of
  the RAM partitions (what ABL builds `/memory` from) that the map
  doesn't cover, as `EfiLoaderData`. The DT's reserved regions carve
  them up as under ABL. UEFI's reserved ranges inside the partitions
  become `EfiLoaderData` too, with write-back attributes, as they are
  in `/memory`: otherwise the kernel leaves them unmapped. One of them
  is "Display Reserved" (0xBFC00000, the DT's `splash_region`), which
  `msm_drm` gives back to the page allocator when it finds no splash.
  The stub doesn't see GOP either: arm64 unmaps the GOP framebuffer
  (`screen_info`), and it lies in that region.
- Run 3: `5.10.240-galaxyxr+`, 14.0 of 15.7 GiB available, `/init` at
  0.26 s, the stock first-stage list (113 modules, `sec_log_buf` built
  in) without a failure, `linuxboot.log` at 0.45 s. With `sec_log_buf`
  built in, the next boot's `last_kmsg` has that kernel's log and the
  payload's UEFI lines. The only warnings: Samsung's factory sensor
  drivers (`ak09970`, `adsp_factory`) create sysfs `name` attributes
  writable without a store function.
- Run 4, the USB shell (`build_efi_stub.py --recovery-modules
  --busybox`): the kernel's builds of the stock recovery list (335,
  `msm_drm` left out so the panels stay off) load without a failure by
  4.2 s, `rc` brings up NCM on `a600000.dwc3` and mounts `vendor` and
  `vendor_dlkm`; the shell answers about 20 s after `reboot`.
- Run 5, Ubuntu (`--qsee-source --ubuntu`): the payload replays the
  KeyMint root of trust (the one ABL step the stub path keeps, `/data`
  needs it); `user_qsee.ko` is built against this kernel. The initrd
  carries all 403 modules but `msm_drm`; `rc` copies them into
  `/usr/lib/modules`, loads Wi-Fi from `wlan.ko` and mounts devtmpfs on
  `/dev`. ssh about 17 s after `reboot`, systemd `running` with no
  failed unit, Wi-Fi up; user and PID namespaces, cgroup v2 (cpuset,
  cpu, io, memory, pids) and POSIX ACLs work.
- Run 6, the two stages: the first 113 modules by 0.50 s, `/vendor` at
  0.62 s, the other 222 by 4.43 s, USB at 4.46 s, systemd at 5.9 s.
  The touchkey probes and `sec_touchkey` is there.
- Run 7, with `msm_drm` (runs 4 to 6 left it out): at 4.33 s it
  releases the splash region and the first page used from it faults
  in `clear_page` (not in the linear map); gh-watchdog bite, normal
  boot. With the reserved ranges mapped and GOP hidden: `card0`
  (DSI-1, DP-1, Virtual-1) and `card1` (DSI-2), both panels connected
  and off (DisplayDxe switched them off at ExitBootServices); KWin
  takes the cards and leaves them off.
- Run 8: only `vendor` mapped from `super`. `vendor_dlkm` holds the
  stock kernel's modules, ours are in the initrd; the stock path
  mapped and mounted both.
- Run 9: `LINUXBOOT` on `sde45`, the files copied from `sdd4`, which
  was then zeroed: the same boot, no failed unit, both DRM cards. The
  boot wrote to neither pad.

## Boot manager (`BootManager.c`)

- Entries: up to 32 `.conf` files in `\loader\entries`, the name
  without `.conf` (printable ASCII, under 64) is the id. Unknown keys
  are ignored; a bad value, more than 4 `initrd`, options over 2047
  characters, not exactly one of `linux` and `efi`, a `linux` without
  `devicetree` or with an odd number of quotes in its options drops
  the entry with a log line. Paths are made absolute and get
  backslashes. The quotes because this kernel's `next_arg`
  (`lib/cmdline.c`, also in the EFI stub) reads `args[i - 1]` with an
  unsigned `i` of 0 for a last lone `"`, 4 GiB away.
- Order: entries with a `sort-key` first (by it), then the newer
  `version`, then the newer id. Versions and ids compare like
  systemd's `strverscmp_improved` (the UAPI version format): a `~`
  segment is older than anything, then `-`, `^` and `.` segments, a
  number is newer than letters, numbers compare by value, other
  characters only separate. 3484 pairs agree with `systemd-analyze
  compare-versions` (systemd 261). `default` is a `*`/`?` pattern,
  case-insensitive; if it matches nothing (a removed entry), the
  first entry is the default.
- One-shot: `\loader\oneshot` is read (63 bytes, first line) and
  deleted; only a `Delete` returning Success makes it count, so it can
  never run twice. A failing one-shot entry falls through to the
  default.
- Menu (`Menu.c`): `MenuKeysHeld` reads ConIn the launcher's way
  (`Reset`, five 20 ms samples, masks OR-ed); exactly VolDown+Power
  (0x82), the one combination the launcher leaves to the payload, or
  the one-shot `menu` opens it. EDK2's LaffStd 8x19 glyphs (`Font.c`,
  printable ASCII) at 4x: 32x76 px cells, 37 columns by 15 rows in a
  1200x1140 region, drawn into one buffer and blitted into both eyes,
  GOP `Blt` on the left panel 324 px right of the centre,
  `SecondaryBlt` on the right one 324 px left of it, 40 px below the
  centre. It waits for the keys to be released before reading
  presses (Power alone is still held after a power-key start) and
  after the choice, then `Reset`s ConIn so ABL reads no key; the
  screens are black when it ends. The items are the titles, with the
  version where titles repeat (as systemd-boot does), then Android.
  The choice replaces the one-shot entry; Android returns to ABL.
  Opened by the keys it has no timeout; the one-shot's 60 s stop at
  the first key. After 2 min without a key it blanks both panels
  (nothing static may stay on the OLEDs) and the next key only
  redraws.
- A `linux` entry: the kernel (`.lzma` through EDK2's LZMA decoder,
  `Lzma.c`), the initrds concatenated with each padded to 4 bytes, the
  entry's `devicetree` and its `options` as the command line, plus the
  panel, board and KeyMint options that the entry doesn't set
  ([XRBOOT_HACKS.md](XRBOOT_HACKS.md)), then `BootLinux`
  (`EfiStub.c`). The `devicetree` file (FDT magic and size checked)
  first gets the entry's `devicetree-overlay` files, in their order:
  a missing file, an unknown label or a missing target fails the
  entry. Then it gets Gunyah's overlays, or stays as it is when they
  can't be applied. An option counts as set when the kernel
  would read its key from the command line: XrBoot splits and
  reads it as `next_arg` does (a quoted value is one word, a leading
  quote is dropped, `-` and `_` alike in the key, nothing after `--`
  or `"--"`) and puts its options before `--`. If they don't fit in
  2047 characters the entry fails: without `dsi_display0`/`1`
  `msm_drm` takes the path that crashed in run 8. An `.lzma` under 13
  bytes (its header) is refused before the decoder, and the buffer is
  zeroed first: `LzmaUefiDecompress` ignores `LzmaDecode`'s status,
  so an end marker before the header's size returns Success. There
  are no defaults on the partition: until history 13, entries got
  `\dtb` and `\cmdline`, and `\Image.lzma` with `\initrd` booted
  without an entry.
- An `efi` entry: `LoadImage` with `FileDevicePath (XRBOOT handle,
  path)`, so DxeCore reads the file and sets the child's
  `DeviceHandle` and `FilePath`; `options` become its UTF-16
  `LoadOptions` (no `\cmdline`). That needs EndOfDxe, which the boot
  manager signals before its first entry (see Risks): before it,
  `CoreLoadImageCommon` 0x65dc gets Access Denied for any file path
  (history 11), and until history 23 the entries were loaded from a
  buffer with `DeviceHandle` and `FilePath` set by hand.
- Root of trust, once per boot: `vbmeta`'s public key gives the
  key digest (SHA-256 of the key) and the RoT digest (SHA-256 of the
  key and a zero byte), `com.android.build.boot.security_patch` the
  patch level ((16·Y − 32000) | D << 11 | M), and the KeyMint levels
  for `rd.galaxyxr.keymint=` (`major * 10000 + minor * 100 + sub`,
  YYYYMM, YYYYMMDD; an option only with all three). Each chain partition
  descriptor names a partition whose vbmeta is at offset 0 or behind
  the AVB footer (the last 64 bytes: offset at 20, size at 28). Here
  that is `dtbo` (footer, 2112 bytes at 0xA34000). The VBH is SHA-256
  over the top-level vbmeta (header + authentication + auxiliary
  blocks, 5632 bytes) followed by the chained ones, equal to
  `androidboot.vbmeta.digest`. Without it the kernel boots without
  the KeyMint replay.
- `BootLinux` sends the root of trust after the kernel's `LoadImage`
  succeeded, right before `StartImage`, so a kernel that doesn't load
  doesn't spend the milestone. The milestone only follows `SET_ROT`,
  `SET_BOOT_STATE` and `SET_VBH` all answering 0, and
  `SetRootOfTrust` returns that result (a failure is logged and the
  kernel still boots, as without vbmeta).
- It is sent once per run: a kernel whose EFI stub returns (it can
  fail after `LoadImage`: relocation, initrd, FDT, ExitBootServices)
  leaves the TA set, and the next entries boot with the same digests.
  ABL can't follow: a failed `KeyMasterSetRotAndBootState` in
  LinuxLoader `LoadImageAndAuth` makes the boot RED ("Unbootable
  entering fastboot mode") and `SetDdiBootAuthStateByte (1)` 0x5e890
  writes `boot_auth_state` = 1 into the `btd` partition (last block
  but one, `SaveDDIData` 0x5dd80; nothing in ABL sets it back). So
  once `SET_ROT` was sent the payload never returns: the boot manager
  writes the one-shot `android` and `XrBootEntryPoint` resets
  (`ResetSystem` without data keeps the reason), and the next boot
  goes to ABL with a fresh TA.

AZJ2 removes `SimpleTextInOutSerial`, which mirrored ConOut output
into the firmware RAM log. XrBoot and the launcher were changed
to use Qualcomm's `SerialPort Lib` directly, which is available on
both AZCI and AZJ2.

AYIA's `uefi` has 100 modules, 94 of them the same bytes as in AZCI,
`UsbConfigDxe` among them. The SEC core, `DisplayDxe`, `Ebl`,
`SecEnvDxe`, `SubPmic` and `SvcLed` differ, and AZCI adds `Fan`.

`scripts/test_boot_manager.c` compiles `Files.c`, `Sha256.c`,
`Vbmeta.c`, `BootManager.c`, `Hacks.c`, `DeviceTree.c` and `Overlay.c`
against MdePkg's headers and EDK2's libfdt (`scripts/test_fdt_lib.c`)
with a fake FAT volume (a temporary directory), fake partitions,
protocols, `LoadImage` and `BootLinux`, and checks pool, page and file
handle leaks: SHA-256 vectors, patterns, versions, the selection,
stale default and one-shot cases (with the one-shot `android` written
after a root of trust), the menu's items and choices, bad entries,
initrd concatenation, `efi` device path and load options, the panel
and board options, device tree choice and merging on trees that `dtc`
compiles, and the root of trust from this headset's `vbmeta.img` and
`dtbo.img` against `vbmeta.digest`. Clean under ASan and UBSan (with
leak detection, the boots that `longjmp` out of the fake `BootLinux`
leave their buffers).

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

- `toolsfv` (2 MiB, type `97745ABA-…`): FV image at offset 0. Stock
  content: zeros up to 0x90000, a Samsung signer block, leftover
  bytes from flashing; no FV. This headset's stock toolsfv and logfs
  are in `original_images/azci/` (not in git). The PIT flashes it from
  `quest.fv`, which the AZCI, AZD8 and AZJ2 tars carry: a full Odin
  flash puts the stock toolsfv back. The tars have no image for logfs,
  param or the pads.
- `logfs` (64 MiB): FAT12 with 4 KiB sectors and clusters, a 5 MiB
  filesystem (the 59 MiB after it are zeros). Holds `quest_param`,
  the UEFI log ring and our payload files.
- `param` (10 MiB): Samsung param data; the quest_param copy is at
  0x800000.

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
          ├ FILE FREEFORM (marker: RAW + VERSION + UI)
          └ FILE DRIVER (0x07)
            ├ DXE_DEPEX (TRUE)
            ├ PE32
            └ UI
```

Reading the mount line in `/proc/last_kmsg` (this boot's part starts
at its last `Format: Log Type - Time(microsec)` line):
- `Invalid Parameter`: outer FV rejected.
- `Unknown section type - 14`, then `Not Found`: inner FV mounted and
  parsed. `FvParserGetFileInfo` prints this for the marker's VERSION
  section; no stock log has it.
- `Decompress ... Failed`: outer LZMA rejected.
- `Not Found` alone: the inner FV was not parsed by QcomBds.
- `Success`: only when the inner FV is named `C4BE3B58-…`. This also
  sets `QuestFVFlashed` = 1.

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
  (UEFIExtract's reports and GUID lists of the stock `uefi` and
  `imagefv`, in `testdata/azci/`).
- Cross-checks with EDK2 `VolInfo`, `LzmaCompress -d`, `uefiextract`.
- PE32 of each driver: the full PE check of `tefi.py` (see tefi.py
  internals), plus subsystem EFI_BOOT_SERVICE_DRIVER. It accepts all
  102 PE32 images of the stock `uefi.fv`. A bad driver PE fails at
  Dispatch, after 0x41 is set and before the launcher clears it.
- Prints the tree, the expected QcomBds log lines and findings:
  BRICK (assert or hang at mount), ERROR, WARN.

`scripts/test_check_toolsfv.py`: 26 images (3 good, 23 broken). Each
broken one must be caught, each good one must predict its mount line
(`Not Found` or `Success`). Run it after changing the checker.

Reversing: `firmware/azci/UEFI/modules/DxeCore.efi.i64`,
`ResetRuntimeDxe.efi.i64`, `SecurityStubDxe.efi.i64`,
`FvSimpleFileSystem.efi.i64`, `ArmCpuDxe.efi.i64`, `Fat.efi.i64`
(EDK2 EnhancedFat: rename, flush), `UFSDxe.efi.i64` (flush),
`firmware/azci/UEFI/uefi.elf.i64` (PE/COFF loader).

## Trigger: `logfs:\quest_param`

| Off  | Field                | Armed |
|------|----------------------|-------|
| 0x00 | Version              | 1     |
| 0x28 | CurrStep             | 3     |
| 0x30 | HlosRemainedCount    | 0     |
| 0x34 | QuefiRemainedCount   | 1     |
| 0x38 | SuefiRemainedCount   | 0     |
| 0x3C | DdrscanRemainedCount | 0     |
| 0xE8 | ParamImportRequest   | 0     |

The other bytes (factory results) are kept. Step 3 with Quefi != 0
(`QuestScheduleNextTest` 0x185ec, asm 0x18720 → 0x18820): prints
"quefi will start", decrements Quefi, saves logfs and calls
`SetResetReason(0x41)`, which also sets `mQuestResetReason`: the same
boot dispatches. So Quefi N gives N quest boots in a row. CurrStep 1
is reset to 0 on retail ("wrong step at user binary"). States used by
`tefi.py`: disarmed (step 0, counts 0), armed (step 3, Quefi 1 to 3:
`--install` arms 1, the launcher 3), consumed (step 3, counts 0: what
the last quest boot leaves; nothing scheduled).

Reasons 0x02 (bootloader) and 0x15 (download) skip quest before the
scheduler: no decrement, ABL handles them. 0x54 (`reboot
erase_param_quest`) erases the quest data. Every other reason is
overwritten by 0x41 before the launcher runs; QcomBds logs it first
(`[QUEST] Current Reset Reason Value : 0x%x`, 0x14 for a `reboot`).

`quest_load_param_quest_data` first copies 0x1E8 bytes from
`param`@0x800000; if that copy has ParamImportRequest != 0 it is
written over `logfs:\quest_param`. Then the logfs file (up to 0x1E8
bytes) overrides it. `QuestSavePonReasons` then writes the struct to
both, before scheduling. The scheduler's own save
(`quest_save_param_quest_data` 0x1952c) writes only logfs. So the
copies are identical on a normal boot, but after a quest boot param
still holds the armed copy (Quefi 1) until the next boot syncs it.
That is harmless while logfs reads work (ImportRequest 0, logfs
wins). The count save goes through `WriteFile`, which returns
`Close`'s status and can hide a failed write; if the save is lost,
the next boot schedules another quest boot.

## Launcher internals (`ToolsFvPkg/LauncherDxe`)

The quest_param count is decremented before Dispatch, and the
launcher or ABL clears the reason. That makes one quest boot per count
only if the boot gets that far: a hang or crash earlier
(`BdsConnectAllDrivers` connects every controller first, other
drivers may dispatch before ours) leaves 0x41 in the PMIC, and a
forced reset re-enters quest despite the count. ABL keys can't help
before ABL.

1. `EFI_RESETREASON_PROTOCOL` (`A022155A-4828-4535-A499-11F15240B91B`,
   ResetRuntimeDxe): `GetResetReason` (+0x08) reads the PMIC spare
   reg (value >> 1), `ClearResetReason` (+0x10) writes 0 under mask
   0xFE. Requires Revision >= 0x10002 (as ABL) and both pointers.
   Clears only quest reasons 0x41/42/43/45/47, then reads back and
   requires 0. Print image base, a marker (`counter 0x…`, CNTPCT),
   reason before/after and the clear status. Another reason or any
   failure: return, no filesystem work (ABL clears it).
2. Keys: SimpleTextInputEx on `gST->ConsoleInHandle`, 5 reads 20 ms
   apart, each followed by `Reset`, the masks OR'ed, a final `Reset`.
3. The reason before quest: the RAM log (GUID HOB
   `90A49AFD-422F-08AE-9611-E788D3804845` → InfoBlk, buffer +0x38,
   size +0x40) is searched backwards from the marker for QcomBds's
   `[QUEST] Current Reset Reason Value : 0x`, then from the end of
   the buffer down to the marker (wrap). 1 to 8 hex digits, ended
   inside the buffer, else none.
4. `misc`: block 0 of the single non-removable partition of that
   name; the BCB command is its first 32 bytes up to a NUL or 0xFF,
   unprintable bytes shown as `?`.
5. Print keys, command and reason. A failed key or `misc` read, a
   command, or VolUp or VolDown held (except exactly VolDown+Power):
   print `cancelled`, write the reason back, return.
6. Open logfs: the single non-removable SimpleFS handle whose
   `gEfiPartitionRecordGuid` (`FE2555BE-D716-4686-B9D0-79DB5921B70D`)
   entry is named `logfs`, as in QcomBds `OpenFile` 0x38a8.
7. `logfs:\payload.efi`: open read-only, 1..4 MiB, read whole, print
   size and CRC32, `LoadImage` from the buffer with no device path.
   Missing or any failure: printed, reason written back, nothing
   starts, nothing re-armed.
8. Re-arm: quest_param must be Version 1, step 3, Hlos, Suefi,
   Ddrscan and ParamImportRequest 0; Quefi (+0x34) is set to 3,
   flushed, and all 0x1E8 bytes are compared through a new open. A
   failure is only printed (the count then runs out). Print base,
   size and `starting`, close logfs, `StartImage`.
9. Print the payload's status, free its exit data, write the reason
   back, return. If `StartImage` fails and the payload still has the
   same LoadedImage, its entry point never ran (DxeCore unloads a
   payload that ran and failed; `CoreValidateHandle` rejects the
   stale handle): unload it and print `StartImage failed (...)
   before the entry point`.

The reason goes back through the PMIC PwrOn protocol
(`9BA45B66-EFA4-441C-A3E4-ED2224786BE2`, `SetSpareReg` +0x28) with
(0, 3, reason << 1, 0xFE), as `SetResetReason` does. Not for none
found, 0, values over 0x7F or quest reasons: ABL then reads 0.

On logfs the launcher writes only the 4 bytes of Quefi. Lines
prefixed `toolsfv: ` go through `SerialPort Lib` (skipped if unavailable;
PrintLib turns `\n` into CRLF) and land in the RAM log, i.e. `/proc/last_kmsg`
of the following Linux boot; the quest boot's `UefiLog_QUEFI.txt` has
no room (see UEFI logs). The FAT driver (stock EDK2 EnhancedFat)
flushes its cache and calls `BlockIo->FlushBlocks` after every Flush
and SetInfo (`FatCleanupVolume` → `FatVolumeFlushCache`); UFSDxe
`UFSFlushBlocks` 0x166C sends SYNCHRONIZE CACHE(10) (opcode 0x35) and
returns Device Error on failure, which FAT passes back.

`LoadImage` from a buffer: DxeCore `CoreLoadImageCommon` is stock,
`Security2StubAuthenticate` → `Defer3rdPartyImageLoad` returns
success for a NULL path, no Security2 handlers. `StartImage` nests
fine (DXE lock taken in `CoreStartImageLocked`, dropped around the
entry point). `CoreExit` copies the exit data into a new pool buffer
(`AllocatePool` + `CopyMem`) before the image is unloaded.

Every boot: the payload is re-armed before it starts, so it runs
again after any reset. A crash (the scheduler's fault handler, dump,
`panic … die`, watchdog bite, warm reset) or a hang (UEFI watchdog off
in quest mode, needs a power cut; both history 6) repeats until VolUp
is held at power-on. A payload that returns also stays armed: ABL
boots, and the next boot runs it again. Skips and a missing or
unloadable payload don't re-arm, so 3 of them in a row end in a
normal boot.

If the launcher never runs, ABL reads 0x41, clears it and falls back
to a normal boot (no EM token), and nothing re-arms. `BootReason:
0x41` in `/proc/last_kmsg` means the launcher didn't run.

`gRT->ResetSystem` (`maybe_LibResetSystem` in ResetRuntimeDxe): no
ResetData keeps the reason, `L"RESET_PARAM"` + a byte sets that
reason, any other ResetData clears it; then PSCI SYSTEM_RESET (or
SYSTEM_OFF for shutdown). Hard disable, if ever needed: zero
LBA 0 of toolsfv (BlockIo handle with `gEfiPartitionTypeGuid`
`6848DE61-EB61-4DEF-9A8E-3817CBEB8F1C` == `97745ABA-…`).

`scripts/test_launcher_dxe.c` runs the built launcher natively on the
headset (AArch64 Linux) with fake Boot Services, ResetReason, PwrOn
`SetSpareReg`, ConIn (one key per press, re-armed by `Reset`), `misc`
BlockIo, a HOB list with the RAM log and shared-library loader, SimpleFS/File
(only the 4 bytes of Quefi may be written) and LoadImage/StartImage;
`mrs CurrentEL` and CNTPCT are emulated. 72 scenarios: the key masks,
BCB commands, the reason search (missing, wrapped, cut at the end of
the buffer), quest_param guards and failed or lost writes, payload and
image errors, the real `HelloPayload.efi`, StartImage failing before
the entry point, a resident driver, no ConOut and unavailable serial
services. It compares the log and checks the reason written back, that ConIn is left
re-armed and closed, all handles closed before StartImage and no
pool, page, image or handle leaks.

## tefi.py internals

- Partitions by GPT label (exactly one, expected size; toolsfv type
  GUID). Runs in a private mount namespace: its temporary mounts are
  invisible to udisks and other sessions and vanish if it dies.
  Exclusive opens; caches dropped around every mount.
- Own FAT12 parser (boot sector, both FAT copies, root directory with
  LFN checksums and NT case flags, cluster chains). The raw cluster
  of quest_param must equal the file read through the mount.
- toolsfv must hold the launcher: the LZMA section of the image is
  decoded and must contain the tools FV name and the launcher's file
  GUID `5CB166DE-B0E1-4448-B043-7A0D34AB99B8`.
- PE check, at least what EDK2 BasePeCoffLib checks: AArch64 PE32+
  app or BS driver, executable, relocatable, ≤ 4 MiB file and ≤ 16 MiB
  image; optional header size matching ≤ 16 data directories; section
  table and SizeOfHeaders inside the file; power-of-two alignments,
  SizeOfImage aligned; sections after the headers, aligned,
  non-overlapping, inside the image, raw data inside the file; entry
  point 4-byte aligned in an executable section; no imports or TLS;
  every directory inside section data; relocation blocks well formed,
  only ABSOLUTE/DIR64 with targets inside section data; debug entries
  inside the image, CodeView names NUL-terminated.
- Quest states: install arms one quest boot from disarmed, consumed
  or armed (Quefi 1 to 3, as the launcher leaves it); uninstall
  disarms from any of them. The logfs file must be one of these
  states. The param copy must be one of them too, with Version
  1 and ParamImportRequest 0 (else it would override logfs); it may
  differ from logfs (stale armed copy after a quest boot).
- At least 64 KiB of logfs stays free (headroom: the firmware writes
  its own logs there).
- Backup before writing: the whole logfs partition, both quest_param
  copies and the payload files, fsynced and read back, every new
  directory fsynced into its parent. Backup directories are created
  exclusively (`-2`, `-3`, ... within the same second) and their
  files with `O_EXCL`. Each backup holds 64 MiB: keep `tefi.py` on
  the root filesystem, not the 256 MiB `/tmp` tmpfs.
- One vfat mount writes everything: removes `payload.efi`, writes the
  new one, rewrites quest_param in place (its old content must still
  be there).
- After writing, the whole partition must equal the old one except
  the payload's directory slots (removed ones only marked deleted),
  its FAT entries (freed clusters 0, the new chain from free
  clusters) and data clusters, which must hold the file, and the
  quest_param bytes plus the timestamps of its directory entry
  (+0x0D..0x11, +0x16..0x19; Linux keeps ctime in the creation
  fields) and its archive bit. `fsck.fat -n` notes unchanged, its
  cluster count equal to the FAT's; re-read through a fresh read-only
  mount; param copy untouched. Any failure from the write on says
  logfs WAS WRITTEN and prints the `--restore` command.
- `--restore` writes a backup's whole partition back after checking
  it against its SHA256SUMS and backs up the current content first.
  It never arms: an armed backup is written back disarmed, so the
  command printed after a failed write over an armed payload works.
- `fsck.fat -n` always exits 1 on logfs: dirty bit set (boot sector
  0x25) and the label only in the root directory. Exactly these notes
  are accepted. Linux leaves an already-dirty flag alone.

`scripts/test_tefi.py` runs 51 checks on loop devices over a copy of
logfs (normalized to disarmed), a param image and the launcher image:
14 malformed PE images, missing launcher, dry run, install, replace,
the states after simulated quest boots (re-armed, cancelled, param
copy behind), a count beyond the launcher's, uninstall, the
free-space reserve, a mounted device, ParamImportRequest and unknown
quest states, the partition diff on tampered images, a failure after
a write over an armed payload and its suggested restore, restore,
backups in the same second, launcher lines of this boot only.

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
  falls back to the param copy.
- `/proc/last_kmsg` (2 MiB) holds the tail of the previous boot's
  firmware log, the previous kernel's log, then this boot's
  XBL/UEFI/ABL log, which starts at its last `Format: Log Type -
  Time(microsec)` line (XBL's first line). `tefi.py --status` only
  looks after it. After a crash it also holds the crashed boot's
  firmware log and the warm-reset XBL log before this boot's; a
  boot ended by a power cut leaves nothing.

## Risks

- The mount runs every boot, before ABL. A toolsfv that crashes the
  parser, decompressor or DxeCore FwVol stops every boot before
  Android and download mode, so it can't be rewritten anymore.
  Run `scripts/check_toolsfv.py` on every image before flashing.
- A crash or hang between `SetResetReason(0x41)` and the clear
  (connect-all, other drivers, the launcher's entry) → quest again
  after every reset. Keep the launcher tiny; no recovery path is
  known for that window except full power loss (unverified).
- Image auth: SecurityStubDxe registers no handlers (both handler
  counts are never written). `Security2StubAuthenticate` only calls
  `Defer3rdPartyImageLoad`, which allows a NULL path and any file on
  an FV2 handle, other paths only after EndOfDxe (`mEndOfDxe`, set
  by its `EndOfDxe` 0x18b4). Only DxeCore and SecurityStubDxe
  reference the Security arch GUIDs. `CoreDispatcher` and
  `CoreStartImage` are stock EDK2.
- EndOfDxe listeners, in all modules of the uefi and abl FVs: that
  callback, and DxeCore's `InstallMemoryAttributesTableOnEndOfDxe`
  0x83a0 (rebuilds the memory attributes table, as ReadyToBoot did;
  runtime drivers loaded later get no image record). DxeCore's
  `DisableNullDetectionAtTheEndOfDxe` isn't registered
  (`PcdNullPointerDetectionPropertyMask` 0); ABL references none of
  these GUIDs. Both callbacks can run again (a nested XrBoot signals
  it once more). Only SecurityStubDxe listens for
  DxeSmmReadyToLock, and dead-loops if an image loaded between
  EndOfDxe and it: never install it. XrBoot signals the event group
  itself, not QcomBds's `SignalEndOfDxe`, which also sets
  `mPlatformBdsStage` 7 (compared by `PlatformBdsMountSystemPartition`
  and `PlatformBdsSecuritySetup`); its two measure-boot event groups
  have no listeners.
- QcomBds's `XnWrapperLib`, armed at ReadyToBoot (the quest path
  signals it before Dispatch), wraps `AllocatePages`: EfiLoaderCode,
  BootServicesCode and RuntimeServicesCode pages get XN cleared.
  DxeCore's `PcdDxeNxMemoryProtectionPolicy` and
  `PcdImageProtectionPolicy` are 0.
- FP/SIMD is on in DXE (QcomBds `DebugPrint` saves q0-q7 too), so
  PrintLib varargs are fine.
- Recovery from Android: `adb reboot erase_param_quest` (0x54) →
  ClearResetReason + quest data erased, no Dispatch.
- Flashing and FAT updates are not power-loss atomic.
- The payload runs on every boot: one that crashes, hangs or reboots
  repeats until VolUp is held at power-on.

## Build environment

- `tools/edk2`: git submodule pinned to `edk2-stable202608`,
  shallow, with nested submodules `BaseTools/.../brotli`,
  `MdePkg/.../mipisyst`, `MdeModulePkg/.../brotli`. BaseTools built
  with host gcc.
- Toolchain `CLANGDWARF` (no AArch64 gcc here). clang and lld must be
  the same LLVM version: RELEASE uses LTO, older lld can't read newer
  bitcode ("Invalid record"). `CLANGDWARF_BIN` defaults to
  `/usr/lib/llvm/23/bin/`.
- Builds are reproducible (byte-identical images).
- `make` runs this build: GenFds makes the toolsfv FV from
  `ToolsFvPkg/ToolsFvPkg.fdf`
  (`build/edk2/RELEASE_CLANGDWARF/FV/TOOLSFV.Fv`), `make` pads it to
  2 MiB. By hand, from the project root:

```
export WORKSPACE=$PWD PACKAGES_PATH=$PWD:$PWD/tools/edk2
export EDK_TOOLS_PATH=$PWD/tools/edk2/BaseTools CONF_PATH=$PWD/tools/edk2/Conf
export CLANGDWARF_BIN=/usr/lib/llvm/23/bin/
source tools/edk2/edksetup.sh
build -a AARCH64 -t CLANGDWARF -b RELEASE -p ToolsFvPkg/ToolsFvPkg.dsc
```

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

## USB host (UsbProbe)

Tested with `ToolsFvPkg/Payloads/UsbProbe` on 2026-11-04. The USB-C
port doesn't charge the headset (it has an external battery).

- PD controller: S2MM006 on I2C instance 11, address 0x33, 16-bit
  register offsets (as `Ccic.efi`). UEFI never sets its role
  (`Ccic.efi` only reads FW_ID). Linux resets it at shutdown, so it
  usually comes up sink-only (CC_CTRL1 0x80), which can't see a USB
  device: both sides pull CC down. A PC shows as attached at once.
  Once it kept Linux's 0x8E (dual role, try sink) and the attach.
- After switching to 0x8E, an attached device makes it request VBUS
  (CC_STATUS2 bit 2) in ~400 ms. CC_STATUS1 reads 0x02 (attach, no
  role yet) from ~70 ms.
- VBUS: UsbPwrCtrl is Unsupported here. Like Linux: TLMM GPIO 174
  (discharge) and 108 (OTG buck) high, 1 ms, 107 (OTG switch) high.
  Off in reverse, then 174 low for 120 ms.
- Host: UsbConfigDxe locks core 0 to device mode. Clear `ModeLocked`
  (core record RVA 0x14378 + 0xE0), then `StartController(0, host)`:
  xHCI at `Pci(0x80,0x0)`, and the firmware connects mass storage,
  partitions and FAT by itself.
- Times from the probe start: two sticks' volumes at 352 and 672 ms
  (290 and 610 ms after host start), ~20 and ~37 MB/s; nothing
  1.04 s; PC 23 ms. RayNeo glasses (full-speed HID) enumerated 580 ms
  after host start, a MediaTek Wi-Fi adapter (SuperSpeed, xHCI
  port 1) connected after 116 ms. Only FAT mounts: of a stick with an
  Ubuntu ISO, just its ESP.
- The firmware's USB bus driver drops audio devices: the Rokid Max
  (audio + HID + CDC) fails on its 9-byte isochronous endpoint
  descriptor (`UsbCreateDesc: met mal-format descriptor`, then
  `UsbEnumNewDevRootHub: dropping audio device on port 0`). Same for
  the DualSense (high-speed audio + HID), which connected only
  0.92 s after host start. Firmware USB messages show up in
  `/proc/last_kmsg`.
