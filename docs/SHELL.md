# Linux shell over USB

One boot of the stock kernel with the vendor modules and busybox, no ABL,
Android or Ubuntu: a root shell over the USB cable about 30 s after
`reboot`, handy for looking around the hardware. `reboot` in the shell
goes back to the normal system. Nothing outside RAM is written except
logfs (the application). The same boot can also
start [Ubuntu](#ubuntu) from `/data`.

## Needs

- The launcher in `toolsfv` (see the [README](../README.md)).
- This machine: a NetworkManager profile for the headset's USB network,
  10.66.0.1/24 (the headset takes 10.66.0.2, the same link and MACs as
  the Ubuntu setup), and `socat` or OpenBSD `nc`.
- Four files from this headset's normal system in `build/linux/` (not
  in git, the device tree holds identifiers):

  ```
  sudo cat /sys/firmware/fdt > abl.dtb
  sudo dd if=/dev/disk/by-partlabel/vendor_boot of=vendor_boot.img
  sudo dd if=/dev/disk/by-partlabel/vbmeta of=vbmeta.img
  sudo grep -o 'androidboot.vbmeta.digest = "[0-9a-f]*"' /proc/bootconfig | cut -d'"' -f2 > vbmeta.digest
  ```

- Internet access the first time: `build_busybox.py` downloads
  Bootlin's aarch64 musl toolchain and the busybox 1.38.0 release into
  `build/` and checks them against their SHA-256. The same toolchain
  builds `map_super`, `panels_off` and `unlock_data` (`--musl-cc` for
  another).
- For `/data`: `../dev/qsee_cli/user_qsee_patched.ko`, built by its
  `build.sh` (the `user_smc` kernel tree setup).

## Build and launch

```
scripts/build_busybox.py
scripts/build_linuxboot.py --recovery-modules --busybox build/busybox/busybox \
    --vendor-ramdisk build/linux/vendor_boot.img \
    --qsee-module ../dev/qsee_cli/user_qsee_patched.ko
```

Leave out `--qsee-module` for a boot that doesn't touch `/data`. Copy
`build/linux/LinuxBootPayload.efi` (about 350 KB; logfs has about
700 KB free) to the headset and, next to `tefi.py`:

```
sudo ./tefi.py --install LinuxBootPayload.efi
sudo reboot
```

It runs once, on the next boot. If `vendor_boot` changed since the
build, it boots normally instead.

## Connect

```
socat -,raw,echo=0 tcp:10.66.0.2:2324      # interactive, with a terminal
nc -N 10.66.0.2 2323 <<< 'dmesg | tail'    # one command, no terminal
telnet 10.66.0.2                           # port 23
```

Run `touch /tmp/stay` within 5 minutes, or the headset reboots into the
normal system by itself (so a boot without USB doesn't leave it stuck).

## Inside

- A busybox root shell (`busybox --list`, 110 applets). PID 1 is
  busybox init, the root filesystem is the initramfs in RAM.
- `/sys`, `/proc`, `/tmp` and `/dev` from `mdev -s` (no udev, no
  `/dev/disk/by-*`). UFS is `/dev/sda`…`sdf`; to find a partition:
  `grep -l PARTNAME=logfs /sys/class/block/*/uevent` → `sde16`.
- The 337 modules recovery loads (`lsmod`), with the options from the
  kernel command line, as on Android: `/init` the 114 of a normal
  boot's first stage, the startup script the rest once `/vendor` is
  mounted. The display driver takes over
  UEFI's splash (`/dev/dri/card0`, `card1`), then the startup script
  switches both panels off (`panels_off`): the OLEDs stay black instead
  of burning in the splash. No Android services.
- `/vendor` and `/vendor_dlkm` (read-only, mapped from `super` by
  `map_super`) and `apnhlos` at `/vendor/firmware_mnt`, right after
  the first stage. The startup script then answers the firmware
  requests that first-stage drivers made before that from these two
  directories, as Android's ueventd would, and turns the sysfs fallback
  off; the drivers loaded after it find `/vendor/firmware` through
  `/lib/firmware`.
- `/data`, read-only, right after: the startup script loads
  `user_qsee.ko`, mounts `metadata` at `/metadata`, has `unlock_data`
  decrypt vold's metadata
  key with KeyMint and map `userdata` read-only
  (`/dev/mapper/userdata`), mounts f2fs and adds the system key, so
  `/data/local/tmp` is readable. Its steps are in `dmesg` as
  `toolsfv rc:` lines.
- `dmesg` has the whole boot.
- Writes to partitions are real, the same care as anywhere else.

## Leave

`reboot`: a warm reset into the normal system, and this session's
kernel log ends up in its `/proc/last_kmsg`. If 10.66.0.2 never answers,
the headset reboots after 5 minutes; then look at `/proc/last_kmsg`
there. A hang needs a forced power-off.

## Ubuntu

`--ubuntu` boots the [new_world](../../dev/galaxy_xr_new_world)
Ubuntu image instead of staying in the shell:

```
scripts/build_linuxboot.py --recovery-modules --busybox build/busybox/busybox \
    --qsee-module ../dev/qsee_cli/user_qsee_patched.ko --ubuntu
```

`rc` maps and mounts `/data` read-write, runs new_world's `e2fsck -f
-y` on `/data/local/tmp/new-world/default.ext4` (or `--ubuntu
IMAGE`), mounts it and hands over to its systemd. sshd answers on
10.66.0.2 about 20 s after `reboot`; `reboot` there goes back to the
normal system. If a step fails before the switch, the shell stays
(`toolsfv rc: ubuntu:` lines in `dmesg`).

Ubuntu gets all of the RAM, the USB network, `/data`, `/vendor` (with
`/vendor/firmware_mnt`), `/vendor_dlkm` and, read-only at Android's
paths, the calibration partitions: `efs` (`/mnt/vendor/efs`),
`sec_efs` (`/efs`) and `persist` (`/mnt/vendor/persist`); nothing
else of Android. For the kernel:

- firmware: `firmware_class.path` is `/vendor/firmware_mnt/image` (the
  kernel command line, as on Android), then the standard
  `/lib/firmware/$(uname -r)`, a symlink to `/vendor/firmware` that the
  boot adds to the image;
- modules: `/lib/modules/$(uname -r)` is a tmpfs with links to the
  `vendor_dlkm` modules, without Android's blocklist, indexed by the
  image's `depmod`. `modprobe` works and udev loads what matches the
  hardware (the audio stack, camera, video, EVA);
- devices: the kernel has no devtmpfs, and its tmpfs has no POSIX ACLs,
  which logind needs to give the desktop session the GPU and input
  devices. So `/dev` is the image's own directory, as in new_world,
  emptied at each boot and filled with a copy of the boot's `/dev`;
  the image's udev rules add the nodes of later devices.

Wi-Fi comes up as on Android: `rc` gives cnss the MAC from efs, loads
`qca_cld3_kiwi_v2` and starts the cold boot calibration (about 7 s);
the image's NetworkManager connects about 25 s after `reboot`. The
two panels are DRM connectors (DSI-1 on `card0`, DSI-2 on `card1`),
switched off before the handover; the desktop leaves them off. Not
yet: Bluetooth and sound. This boot
writes to `/data`: the image and f2fs's own metadata.

## How it works

The LinuxBoot application loads the kernel from `boot` and does ABL's
pre-boot steps, then starts it with our initramfs: `/init`, busybox,
`/toolsfv/rc`, `/etc/inittab` and the `vendor_boot` ramdisk. `/init`
loads the first-stage modules and starts busybox init.
`rc` mounts, runs `mdev -s`, mounts `/vendor`, has `/init` load the
other modules, sets up an NCM gadget (04e8:6860) and 10.66.0.2;
`inittab` starts the three shell servers. Details in
[RESEARCH.md](RESEARCH.md).
