#!/bin/sh
set -eu

if [ $# -ne 3 ]; then
  echo "usage: sanitized.sh REPOSITORY IMAGE_DIRECTORY OUTPUT" >&2
  exit 2
fi

repository=$1
images=$2
output=$3
dosfs=$repository/tools/dosfstools/src
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
version=$(git -C "$repository" describe --tags --always --dirty 2>/dev/null || echo unknown)
flags="-std=c23 -O1 -g -fno-omit-frame-pointer -fsanitize=${SANITIZE:-address,undefined} -fno-sanitize-recover=all \
       -D_GNU_SOURCE"

sed -e 's/@PACKAGE_VERSION@/4.2/' -e 's/@RELEASE_DATE@/2021-01-31/' -e 's/@configure_input@//' \
    "$dosfs/version.h.in" > "$work/version.h"
for source in boot charconv check common device_info fat file fsck.fat io lfn mkfs.fat blkdev/blkdev \
              blkdev/linux_version; do
  name=${source##*/}
  case $name in
    mkfs.fat) main=-Dmain=mkfs_fat_main ;;
    fsck.fat) main=-Dmain=fsck_fat_main ;;
    *) main= ;;
  esac
  gcc $flags -w $main -DHAVE_ENDIAN_H -DHAVE_DECL_GETMNTENT=1 -DHAVE_DECL_GETMNTINFO=0 -DHAVE_VASPRINTF -I "$work" -I "$dosfs/blkdev" \
      -c "$dosfs/$source.c" -o "$work/$name.o"
done

gcc $flags -Wall -Wextra -Werror -DINSTALLER_VERSION="\"$version\"" --embed-dir="$images" -o "$work/xrboot" \
    "$repository"/installer/*.c "$work"/*.o
printf 'sha256 %s\n' "$(sha256sum < "$work/xrboot" | cut -c1-64)" | cat "$work/xrboot" - > "$output"
chmod +x "$output"
