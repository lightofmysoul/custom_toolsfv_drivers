#!/usr/bin/env python3
import argparse
import fcntl
import hashlib
import os
import pathlib
import sys

import tefi


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description="Write an image to the toolsfv partition (run on the headset as root)")
    parser.add_argument("image", type=pathlib.Path)
    parser.add_argument("--image-sha256", required=True, help="expected sha256 of the image")
    parser.add_argument("--current-sha256", required=True, help="expected sha256 of the partition before writing")
    args = parser.parse_args()

    if os.geteuid() != 0:
        raise tefi.Abort("run as root")
    device = tefi.partition(tefi.TOOLSFV, None)
    size = tefi.TOOLSFV[1]

    image = args.image.read_bytes()
    if len(image) != size or sha256(image) != args.image_sha256.lower():
        raise tefi.Abort(f"{args.image}: {len(image):#x} bytes, sha256 {sha256(image)}, expected "
                       f"{size:#x} bytes, {args.image_sha256}")

    try:
        fd = os.open(device, os.O_RDWR | os.O_EXCL | os.O_CLOEXEC)
    except OSError as error:
        raise tefi.Abort(f"{device} is in use: {error}")
    try:
        current = sha256(os.pread(fd, size, 0))
        print(f"{device}: current sha256 {current}", flush=True)
        if current != args.current_sha256.lower():
            raise tefi.Abort(f"current content is not the expected {args.current_sha256}, nothing written")
        try:
            if os.pwrite(fd, image, 0) != size:
                raise tefi.Abort("short write")
            os.fsync(fd)
            fcntl.ioctl(fd, tefi.BLKFLSBUF, 0)
            written = sha256(os.pread(fd, size, 0))
        except (tefi.Abort, OSError) as error:
            raise tefi.Abort(f"{error}\n!!! {device} WAS WRITTEN, content unknown. Do not reboot.")
    finally:
        os.close(fd)

    try:
        check = sha256(tefi.pread(device, 0, size))
    except (tefi.Abort, OSError) as error:
        raise tefi.Abort(f"{error}\n!!! {device} WAS WRITTEN, content unknown. Do not reboot.")
    if written != sha256(image) or check != sha256(image):
        raise tefi.Abort(f"read-back {written} / {check} != image {sha256(image)}\n"
                       f"!!! {device} WAS WRITTEN with a mismatch. Do not reboot.")
    print(f"{device}: wrote {args.image}, read back sha256 {check}")


if __name__ == "__main__":
    try:
        main()
    except tefi.Abort as error:
        print(f"ABORT: {error}", file=sys.stderr)
        sys.exit(1)
