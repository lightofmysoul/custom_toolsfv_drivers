# XrBoot

XrBoot is a UEFI application that acts as a
[BLS](https://uapi-group.org/specifications/specs/boot_loader_specification/)-compatible
bootloader, which can boot Linux kernels from a FAT partition with
the `XRBOOT` label on internal storage or on a USB drive.

It supports a graphical menu, one-shot boots and a fallback to Android
when there is nothing to load.

It also simulates some [hacks](XRBOOT_HACKS.md) that are needed to
boot an Androidified Linux kernel.

Hold VolDown+Power to display the menu at boot.
(Don't hold for long or the headset reboots)

## Configuration

XrBoot reads its configuration from the FAT partition with
the `XRBOOT` label.

A Linux kernel must come with device trees and overlays
for the Galaxy XR. XrBoot does not read the device trees
stored on the headset, so you need to provide them with
the `devicetree` option.

There are several Galaxy XR revisions and XrBoot will choose the correct
device tree for the current headset.

It also populates several nodes in the final device tree, mainly
because Linux runs under the Gunyah hypervisor.

### Files

Entries are BLS Type #1, and `loader/loader.conf` follows systemd-boot's
format.

To let XrBoot load a kernel, add configuration to `loader/entries/<entry_name>.conf`

Example:

```
  title      Ubuntu 26.10
  version    5.10.240-2-lightofmysoul-galaxyxr
  sort-key   ubuntu
  options    rd.galaxyxr.rootimg=/data/local/tmp/new-world/images/ubuntu-26.10-20261019.ext4
  options    root=UUID=f09d60f5-a325-48f9-9def-f36712ef9d79
  linux      /ubuntu/5.10.240-2-lightofmysoul-galaxyxr/linux
  initrd     /ubuntu/5.10.240-2-lightofmysoul-galaxyxr/initrd
  devicetree /ubuntu/5.10.240-2-lightofmysoul-galaxyxr/dtbs
```

A [unified kernel image](https://uapi-group.org/specifications/specs/unified_kernel_image/)
is also supported.

```
  title      Ubuntu 26.10
  options    root=UUID=f09d60f5-a325-48f9-9def-f36712ef9d79
  uki        /ubuntu/5.10.240-12-lightofmysoul-galaxyxr/uki.efi
```

XrBoot tells the image which headset this is:

| Board revision | `compatible` |
|---|---|
| up to 24 | `samsung,xrvst2-rev22` |
| 25 and up | `samsung,xrvst2-rev25` |

XrBoot adds a few custom things:

 - Unlike in the BLS specification, the `devicetree` entry option can be pointed to
   a directory with `.dtb`/`.dtbo` files.
 - You can create a `loader/oneshot` file with an entry name, `menu` or `android`,
   and XrBoot will boot this only once.
 - Additional logging can be enabled in `loader/loader.conf`. Set `xrboot-log` to `yes`
   to log to `logfs:\xrboot.log`.

## Installation

The `xrboot` binary provides an easy way to install and run XrBoot on
your headset.

Just copy `build/xrboot` to the headset and run it as root:

```
./xrboot --status
./xrboot --install
```

Mount the `XRBOOT` partition somewhere, put a Linux kernel there
with a proper [configuration](#configuration) and reboot.
