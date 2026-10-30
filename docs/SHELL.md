# Linux shell over USB

One boot of our kernel with the vendor modules and busybox, no ABL,
Android or Ubuntu: a root shell over the USB cable about 20 s after
`reboot`, handy for looking around the hardware. `reboot` in the shell
boots as before. Nothing outside RAM is written except logfs and the
one-shot on `LINUXBOOT`. The same boot can also start
[Ubuntu](#ubuntu) from `/data`.

## Needs

- The launcher in `toolsfv` and `LinuxBootPayload.efi` installed (see
  the [README](../README.md)).
- This machine: a NetworkManager profile for the headset's USB network,
  10.66.0.1/24 (the headset takes 10.66.0.2, the same link and MACs as
  the Ubuntu setup), and `socat` or OpenBSD `nc`.
- A `galaxyxr_defconfig` build of `../opensource_drops/samsung_kernel`
  in its `out/galaxyxr` (`--kernel-tree`, `--kernel-out`).
- Three files from this headset's normal system in `build/linux/` (not
  in git, the device tree holds identifiers):

  ```
  sudo cat /sys/firmware/fdt > abl.dtb
  sudo dd if=/dev/disk/by-partlabel/vendor_boot of=vendor_boot.img
  sudo dd if=/dev/disk/by-partlabel/vbmeta of=vbmeta.img
  ```

- Internet access the first time: `build_busybox.py` downloads
  Bootlin's aarch64 musl toolchain and the busybox 1.38.0 release into
  `build/` and checks them against their SHA-256. The same toolchain
  builds `map_super`, `panels_off` and `unlock_data` (`--musl-cc` for
  another).
- For `/data`: `../dev/qsee_cli` with `user_qsee.c` and its Makefile,
  which the build compiles against this kernel.

## Build and launch

```
scripts/build_busybox.py
scripts/build_efi_stub.py --recovery-modules --busybox build/busybox/busybox \
    --vendor-ramdisk build/linux/vendor_boot.img \
    --qsee-source ../dev/qsee_cli --output build/linux/shell
```

Leave out `--qsee-source` for a boot that doesn't touch `/data`. Copy
`Image.lzma` and `initrd` from `build/linux/shell` to `\shell\` on
`LINUXBOOT` (`/dev/sde45`; its `\dtb` and `\cmdline` are the same as
the build's, copy them too if it has none) with an entry
`\loader\entries\shell.conf`:

```
title   USB shell
linux   /shell/Image.lzma
initrd  /shell/initrd
```

and boot it once: `shell` in `\loader\oneshot`, or the menu
(VolDown+Power).

## Connect

```
socat -,raw,echo=0 tcp:10.66.0.2:2324      # interactive, with a terminal
nc -N 10.66.0.2 2323 <<< 'dmesg | tail'    # one command, no terminal
telnet 10.66.0.2                           # port 23
```

Run `touch /tmp/stay` within 5 minutes, or the headset reboots by
itself (so a boot without USB doesn't leave it stuck).

## Inside

- A busybox root shell (`busybox --list`, 110 applets). PID 1 is
  busybox init, the root filesystem is the initramfs in RAM.
- `/sys`, `/proc`, `/tmp` and devtmpfs on `/dev` (no udev, no
  `/dev/disk/by-*`). UFS is `/dev/sda`…`sdf`; to find a partition:
  `grep -l PARTNAME=logfs /sys/class/block/*/uevent` → `sde16`.
- This kernel's builds of the 336 modules recovery loads (`lsmod`),
  with the options from the kernel command line, as on Android:
  `/init` the 113 of a normal boot's first stage, the startup script
  the rest once `/vendor` is mounted. The display driver brings up
  `/dev/dri/card0` and `card1` with both panels off (UEFI switches
  them off when the EFI stub leaves boot services), and the startup
  script keeps them off (`panels_off`): the OLEDs must not burn in a
  static picture. No Android services.
- `/vendor` (read-only, mapped from `super` by `map_super`) and
  `apnhlos` at `/vendor/firmware_mnt`, right after the first stage.
  The startup script then answers the firmware requests that
  first-stage drivers made before that from these two directories, as
  Android's ueventd would, and turns the sysfs fallback off; the
  drivers loaded after it find `/vendor/firmware` through
  `/lib/firmware`. `vendor_dlkm` isn't mapped: it holds the stock
  kernel's modules.
- `/data`, read-only, right after: the startup script loads
  `user_qsee.ko`, mounts `metadata` at `/metadata`, has `unlock_data`
  decrypt vold's metadata key with KeyMint and map `userdata`
  read-only (`/dev/mapper/userdata`), mounts f2fs and adds the system
  key, so `/data/local/tmp` is readable. Its steps are in `dmesg` as
  `toolsfv rc:` lines.
- `dmesg` has the whole boot.
- Writes to partitions are real, the same care as anywhere else.

## Leave

`reboot`: a warm reset into the default entry (or Android), and this
session's kernel log ends up in its `/proc/last_kmsg`. If 10.66.0.2
never answers, the headset reboots after 5 minutes; then look at
`/proc/last_kmsg` there. A hang needs a forced power-off.

## Ubuntu

`--ubuntu` boots the [new_world](../../dev/galaxy_xr_new_world)
Ubuntu image instead of staying in the shell:

```
scripts/build_efi_stub.py --recovery-modules --busybox build/busybox/busybox \
    --vendor-ramdisk build/linux/vendor_boot.img \
    --qsee-source ../dev/qsee_cli --ubuntu
```

Its four files in `build/linux/efi_stub` go into the root of
`LINUXBOOT`, which boots them as the default (`\Image.lzma` with
`\initrd`, or an entry for them). `rc` maps and mounts `/data`
read-write, runs new_world's `e2fsck -f -y` on
`/data/local/tmp/new-world/default.ext4` (or `--ubuntu IMAGE`),
mounts it and hands over to its systemd. sshd answers on 10.66.0.2
about 20 s after `reboot`. If a step fails before the switch, the
shell stays (`toolsfv rc: ubuntu:` lines in `dmesg`).

Ubuntu gets all of the RAM, the USB network, `/data`, `/vendor` (with
`/vendor/firmware_mnt`) and, read-only at Android's paths, the
calibration partitions: `efs` (`/mnt/vendor/efs`), `sec_efs` (`/efs`)
and `persist` (`/mnt/vendor/persist`); nothing else of Android. For
the kernel:

- firmware: `firmware_class.path` is `/vendor/firmware_mnt/image` (the
  kernel command line, as on Android), then the standard
  `/lib/firmware/$(uname -r)`, a symlink to `/vendor/firmware` that the
  boot adds to the image;
- modules: `/lib/modules/$(uname -r)` is a tmpfs with this kernel's
  modules from the initrd, without Android's blocklist, indexed by the
  image's `depmod`. `modprobe` works and udev loads what matches the
  hardware;
- devices: devtmpfs, moved into the image.

Wi-Fi comes up as on Android: `rc` gives cnss the MAC from efs, loads
`wlan.ko` and starts the cold boot calibration (about 7 s); then the
image's NetworkManager connects. The two panels are DRM connectors
(DSI-1 on `card0`, DSI-2 on `card1`), off before the handover; the
desktop leaves them off. Not yet: Bluetooth and sound. This boot
writes to `/data`: the image and f2fs's own metadata.

## How it works

The LinuxBoot boot manager starts our kernel through its EFI stub,
after sending KeyMint the root of trust from `vbmeta`, with our
initramfs: `/init`, busybox, `/toolsfv/rc`, `/etc/inittab` and the
kernel's modules. `/init` loads the first-stage modules and starts
busybox init. `rc` mounts, mounts `/vendor`, has `/init` load the
other modules, sets up an NCM gadget (04e8:6860) and 10.66.0.2;
`inittab` starts the three shell servers. Details in
[RESEARCH.md](RESEARCH.md).
