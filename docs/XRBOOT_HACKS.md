# XrBoot hacks

What XrBoot does only to stand in for ABL: for the Samsung kernel
(5.10 with Qualcomm's downstream drivers), which expects what ABL
leaves it on Android, and for TrustZone. A kernel that takes everything
from its device tree and the UEFI memory map would need none of the
kernel ones. Details and history in [RESEARCH.md](RESEARCH.md).

## Command line

Every option ABL sets on Android (`SecUpdateKernelCmdline` 0x431F0
and `GetDisplayCmdline`). Not listed: our own options, such as
`rd.galaxyxr.rootimg=` for the initramfs and `rd.galaxyxr.keymint=`
([Root of trust](#root-of-trust)), and the kernel's own options that
don't come from ABL (the kernel tree's `debian/cmdline`). Keep the
tables in sync with `Hacks.c` and `debian/cmdline`.
"Reader" is the part of our kernel that parses the option: built-in
code, or one of the modules it loads. Values that differ per unit
aren't listed.

Implemented, set by XrBoot at boot unless the entry has the key,
compared as the kernel does (`Hacks.c`; for the panel ones see
[Panel options](#panel-options)). An entry without room for them in
2047 characters fails:

| Option | Reader | Source | Goes when |
|---|---|---|---|
| `msm_drm.dsi_display0`, `msm_drm.dsi_display1` | `msm_drm.ko` (`dsi_display.c`) | UEFI's `DisplayPanelConfiguration` | the driver starts Samsung's panel layer from `qcom,dsi-default-panel` |
| `msm_drm.lcd_id`, `msm_drm.lcd_id1` | `msm_drm.ko` (`ss_dsi_panel_common.c`) | the same | the panel driver reads the IDs from the panels |
| `sec_common_fn.lcd_id`, `sec_common_fn.lcd_id1` | `sec_common_fn.ko` (`sec_input.c`) | the same | the touch input drivers get them from the panel driver |
| `msm_drm.window_color` | none (`window_color=` is a built-in `__setup`, `msm_drm` a module) | the same, when UEFI sets it (not here) | |
| `sec_qc_hw_param.revision` | `sec_qc_hw_param.ko` | the board revision, SMEM item 135 byte 16 | the driver reads SMEM itself |
| `common_muic.muic_param_pdic_info` | `common_muic.ko` | the USB-C controller's state, SEC CCIC protocol `CcicCheckActive` | the driver asks the controller's driver |
| `sec-battery.sales_code` | `sec-battery.ko` | the region code in `param` (the last MiB, +0x1D0) | the driver gets it from `param` itself |

Static: set by ABL and parsed by our kernel, but the same in every one
of our boots (normal ones, no UART jig, never `recovery` or a charger
boot). The kernel tree's `debian/cmdline` keeps those that change
something; the kernel package installs it as
`/usr/lib/linux-image-RELEASE/cmdline` and
crappy_mini_initramfs's `build_initramfs.py` writes it into its entries:

| Option | Reader | ABL's source | Ours |
|---|---|---|---|
| `console=null` | printk | `ttyMSM0,115200,n8` with the UART jig | kept |
| `common_muic.muic_param_pmic_info=3` | `common_muic.ko` | always | kept: unset, the driver takes `pmic_info` |
| `pdic_notifier_module.pdic_param_lpcharge=0` | `pdic_notifier_module.ko` | 1 in a charger boot | unset, the driver takes `lpcharge`, 0 |
| `softdog.soft_margin=100`, `softdog.soft_panic=1` | `softdog.ko` | always | systemd sets the timeout (`RuntimeWatchdogSec=10s`); an expiry reboots either way (`panic=-1`) |
| `usb_notify_layer.usb_restrict=0` | `usb_notify_layer.ko` | 1 when it boots `recovery` outside the factory binary mode (`IsUsbRestricted`) | the default |
| `sec_qc_user_reset.boot_recovery=0` | `sec_qc_user_reset.ko` | 1 when it boots `recovery` | the default |
| `sec_debug.debug_level`, `enable`, `enable_user` | `sec_debug.ko` | the debug level in `param`: LOW `0x4f4c`, 0, 0; MID `0x494d`, 1, 0; HIGH `0x4948`, 1, 1 | LOW kept; at LOW only `force_upload` turns the debug features on |
| `sec_debug.force_upload` | `sec_debug.ko` | `0x5` if `param` forces it on, `0x0` if off, otherwise `0x5` but at LOW | the default, 0 |
| `sec_debug.dump_sink`, `sec_debug.reboot_multicmd` | `sec_debug.ko` | `param` | the defaults, 0 and 1 |

The `sec_debug` ones are Samsung's debug settings: fixing them means
picking a level instead of following `param`. Without LOW, `enable`
(unset 1) decides, and a panic goes into Samsung's upload mode.

Not needed: set by ABL, but nothing in our boots needs them.

| Option | Why |
|---|---|
| `nfc_sec.nfc_param_lpcharge` | no NFC driver |
| `msm_rtb.enable` | `msm_rtb` not configured |
| `sec_sysup.edtbo_ver` | `sec_sysup` not configured, and its parameter is `edtbo` |
| `frpc-adsprpc.signoff` | the module has no parameters |
| `cpufreq_limit.lpcharge`, `sec-battery.lpcharge`, `max77705_charger.lpcharge`, `max77705-fuelgauge.lpcharge`, `p9320_charger.lpcharge`, `s2miw04_charger.lpcharge`, `cps4038_charger.lpcharge`, `msm_drm.secdp_param_lpcharge`, `sec_qc_debug.boot_mode`, `sec_qc_user_reset.boot_mode` | only in a charger boot, which XrBoot doesn't do |
| `androidboot.*`, `kernel.sec_debug.ap_serial` (the chip's unique ID) | bootconfig, for Android's userspace; our kernel gets no bootconfig |

## Panel options

Each `linux` entry boots with the options that UEFI's display driver
leaves for ABL: `msm_drm.dsi_display0` and `dsi_display1` (the panel
nodes it brought up, `XR2_SONY_ECX344A:` and `XR2_SONY_ECX344A_SUB:`
here), Samsung's `msm_drm.lcd_id`, `lcd_id1`, `sec_common_fn.lcd_id`
and `lcd_id1` (the ID it read from each panel) and, when set,
`msm_drm.window_color`.

- Source: the volatile variable `DisplayPanelConfiguration`
  (`gQcomTokenSpaceGuid`, at most 256 bytes) that DisplayDxe rebuilds
  on every GOP `SetMode`: `UpdatePanelConfigurationVariable` 0x1E338 →
  `BuildPanelConfiguration` 0x1E454 → `AppendDsiDisplayParam` 0x1D454,
  then Samsung's `update_cmdline` 0x28F94 adds the IDs
  (`update_cmdline_ddi_id` 0x291F0, three bytes as six hex digits).
- ABL: `GetDisplayCmdline` 0x2F400 reads it and `UpdateCmdLine` appends
  it as one parameter. XrBoot (`Hacks.c`) adds its options after
  the entry's (before `--`), except those whose key the entry already
  has, and logs only how many. It ignores a variable that isn't
  printable or leaves a quote open.
- Why: without `dsi_display0`/`1` the driver takes the panel from the
  display node's `qcom,dsi-default-panel`, which the board's tree
  already points at its own panels, but Samsung's panel layer
  (`samsung_panel_initialize`, everything behind the `samsung,*`
  properties) only starts on the command-line path
  (`dsi_display.c:6380`) and only gets the panel ID from `lcd_id`.
- Proper: the driver starts Samsung's panel layer from the device tree
  and reads the ID from the panel.

## Device tree

XrBoot adds Gunyah's overlays to the kernel's device tree, which any
OS on this hypervisor needs. The tree is the `devicetree` file of the
entry with its `devicetree-overlay` files applied, or the tree inside
a UKI. Both go through the same code in `DeviceTree.c`: the file when
the entry is loaded, the UKI's tree when systemd-stub passes it to
XrBoot's `EFI_DT_FIXUP_PROTOCOL`. If Gunyah's overlays cannot be
applied, the kernel gets the tree without them.

Gunyah writes its overlay for Qualcomm's downstream tree. For Gunyah's
overlays, XrBoot works around three mismatches. `Overlay.c` skips a
fragment it cannot apply, and `OverlayFixup.c` names the two nodes
that are found another way:

- The watchdog. One fragment disables `/soc/qcom,wdt@17410000`, which
  the 5.10 tree does not have. XrBoot skips a fragment whose target is
  missing and logs that, as ABL's libufdt does.
- The timer. One fragment sets `always-on` on the node labelled
  `arch_timer`. A mainline tree is built without `__symbols__`, so the
  label cannot be resolved there. XrBoot then applies the fragment to
  the node whose `compatible` is `arm,armv8-timer` and logs that. In a
  tree without such a node it drops the fragment, logs that and
  applies the rest of the overlay.
- SCM. Another fragment targets `/firmware/qcom_scm`, and mainline
  names that node `/firmware/scm`. When only the mainline node exists,
  XrBoot merges the fragment into it and adds just the properties the
  node lacks, `interrupts` and `qcom,max-queues`; the node's own
  `compatible` stays. The kernel needs `interrupts`: it is the
  interrupt of the SCM wait queue, which the driver first asks the
  firmware for (`QCOM_SCM_WAITQ_GET_INFO`), and this firmware does not
  answer that call. The workaround can go when the firmware does.

## Memory map and GOP

While the EFI stub runs, `MemoryMap.c` wraps `GetMemoryMap` and
`Gop.c` uninstalls the GOP protocol:

- RAM that the RAM partitions have but the UEFI map lacks (about 1 GiB,
  among it Samsung's debug region at 0x800000000) is added as
  `EfiLoaderData`, and UEFI's reserved ranges inside the partitions are
  reported as `EfiLoaderData` with write-back attributes, as ABL's
  `/memory` has them. Samsung's SEC debug drivers reach their regions
  through `phys_to_virt`, and `msm_drm` gives the splash region back to
  the page allocator: both fault outside the linear map.
- XrBoot uninstalls the GOP protocol before it starts the kernel, so
  the kernel finds no firmware framebuffer. With GOP present, arm64
  removes its framebuffer from the linear map, and that framebuffer
  is inside the splash region. The uninstall also stops the firmware's
  text console (`GraphicsConsoleDxe`), which draws through GOP. If the
  kernel returns instead of booting, XrBoot installs GOP again and
  reconnects the console, so the next entry or ABL finds the display
  as it was.
- Proper: a complete UEFI memory map, and drivers that map their
  regions instead of relying on the linear map.

## Root of trust

Before the first kernel starts, XrBoot sends KeyMint the root of
trust as ABL does (`Vbmeta.c`, `Platform.c`): the key digest from
`vbmeta`, the boot state, the patch levels, the VBH, then the
milestone. KeyMint binds `/data`'s keys to them, so without it `/data`
stays locked. This one is TrustZone's protocol, not the kernel's: any
OS on this headset needs it.

Android's KeyMint HAL also configures the TA with the OS version and
the system and vendor patch levels, from system properties. XrBoot
reads the same values from `vbmeta` (`com.android.build.system.os_version`,
`.system.security_patch`, `.vendor.security_patch`) and adds
`rd.galaxyxr.keymint=140000,202602,20260205` to `linux` entries; `rc`
gives them to `unlock_data`. A key blob from a newer patch level than the
configured one doesn't load, so they follow Android's updates.
