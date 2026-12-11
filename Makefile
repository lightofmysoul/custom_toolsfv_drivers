EDK2           := $(CURDIR)/tools/edk2
EDK2_BIN       := $(EDK2)/BaseTools/Source/C/bin
FV             := build/edk2/RELEASE_CLANGDWARF/FV/TOOLSFV.Fv
IMAGE          := build/toolsfv_launcher.img
PARTITION_SIZE := 2097152
LIBFDT         := $(EDK2)/MdePkg/Library/BaseFdtLib/libfdt/libfdt
XRBOOT         := ToolsFvPkg/Payloads/XrBoot
TESTDATA       := testdata/azci
PAYLOAD        := build/edk2/RELEASE_CLANGDWARF/AARCH64/XrBootPayload.efi
INSTALLER      := build/xrboot
INSTALLER_VERSION := $(shell git describe --tags --always --dirty 2>/dev/null || echo unknown)
SYSROOT        := build/musl
LIBC           := $(SYSROOT)/usr/lib/libc.a
LLVM_PROJECT   := build/llvm-project
LLVM_COMMIT    := 7a941dfb2877a0b8cf30323fefa85ad019e0b0f5
BUILTINS_SRC   := $(LLVM_PROJECT)/compiler-rt/lib/builtins
BUILTINS       := build/builtins/libbuiltins.a
BUILTINS_OBJ   := $(addprefix build/builtins/,addtf3.o subtf3.o multf3.o divtf3.o comparetf2.o extenddftf2.o \
                  extendsftf2.o trunctfdf2.o trunctfsf2.o fixtfsi.o fixunstfsi.o floatsitf.o floatunsitf.o \
                  aarch64/fp_mode.o)
AARCH64_CC      = $(CLANGDWARF_BIN)clang --target=aarch64-linux-musl --sysroot=$(SYSROOT)
INSTALLER_SRC  := $(addprefix installer/,xrboot.c device.c dosfs.c fat.c hash.c install.c mount.c quest.c state.c util.c)
DOSFSTOOLS     := tools/dosfstools/src
DOSFS_OBJ      := $(addprefix build/dosfstools/,boot.o charconv.o check.o common.o device_info.o fat.o file.o \
                  fsck.fat.o io.o lfn.o mkfs.fat.o blkdev/blkdev.o blkdev/linux_version.o)
DOSFS_CFLAGS   := -std=c23 -O2 -Wall -Wextra -Wno-sign-compare -Wno-missing-field-initializers -Wno-unused-parameter \
                  -D_GNU_SOURCE -DHAVE_ENDIAN_H -DHAVE_DECL_GETMNTENT=1 -DHAVE_DECL_GETMNTINFO=0 -DHAVE_VASPRINTF \
                  -I build/dosfstools -I $(DOSFSTOOLS)/blkdev

export CLANGDWARF_BIN ?= /usr/lib/llvm/23/bin/
XRBOOT_USB ?= TRUE
export PYTHONDONTWRITEBYTECODE := 1

.PHONY: all edk2 check test

all: $(IMAGE) $(INSTALLER)

$(EDK2_BIN)/GenFv:
	$(MAKE) -C $(EDK2)/BaseTools

edk2: | $(EDK2_BIN)/GenFv
	WORKSPACE=$(CURDIR) PACKAGES_PATH=$(CURDIR):$(EDK2) EDK_TOOLS_PATH=$(EDK2)/BaseTools CONF_PATH=$(EDK2)/Conf \
		bash -c '. $(EDK2)/edksetup.sh >/dev/null && build -q -a AARCH64 -t CLANGDWARF -b RELEASE -p ToolsFvPkg/ToolsFvPkg.dsc -D XRBOOT_USB=$(XRBOOT_USB)'

$(IMAGE): edk2
	@test $$(stat -c %s $(FV)) -le $(PARTITION_SIZE) || { echo "$(FV) does not fit the partition"; exit 1; }
	cp $(FV) $@
	truncate -s $(PARTITION_SIZE) $@

check: $(IMAGE)
	scripts/check_toolsfv.py $<
	sha256sum $<

$(LIBC): tools/musl/configure
	rm -rf build/musl-build $(SYSROOT)
	mkdir -p build/musl-build
	cd build/musl-build && $(CURDIR)/tools/musl/configure --target=aarch64-linux-musl --prefix=/usr --disable-shared \
		CC="$(CLANGDWARF_BIN)clang --target=aarch64-linux-musl" AR=$(CLANGDWARF_BIN)llvm-ar \
		RANLIB=$(CLANGDWARF_BIN)llvm-ranlib > /dev/null
	$(MAKE) -C build/musl-build install DESTDIR=$(CURDIR)/$(SYSROOT) > /dev/null

$(BUILTINS_SRC)/README.txt:
	rm -rf $(LLVM_PROJECT)
	git init -q $(LLVM_PROJECT)
	git -C $(LLVM_PROJECT) sparse-checkout set compiler-rt/lib/builtins
	git -C $(LLVM_PROJECT) fetch -q --depth 1 --filter=blob:none https://github.com/llvm/llvm-project $(LLVM_COMMIT)
	git -C $(LLVM_PROJECT) -c advice.detachedHead=false checkout -q FETCH_HEAD

build/builtins/%.o: | $(BUILTINS_SRC)/README.txt $(LIBC)
	mkdir -p $(@D)
	$(AARCH64_CC) -std=c11 -O2 -fno-builtin -fvisibility=hidden -c -o $@ $(BUILTINS_SRC)/$*.c

$(BUILTINS): $(BUILTINS_OBJ)
	$(CLANGDWARF_BIN)llvm-ar rcs $@ $^

build/dosfstools/version.h: $(DOSFSTOOLS)/version.h.in
	mkdir -p $(@D)
	sed -e 's/@PACKAGE_VERSION@/4.2/' -e 's/@RELEASE_DATE@/2021-01-31/' -e 's/@configure_input@//' $< > $@

build/dosfstools/%.o: $(DOSFSTOOLS)/%.c build/dosfstools/version.h | $(LIBC)
	mkdir -p $(@D)
	$(AARCH64_CC) $(DOSFS_CFLAGS) -c -o $@ $<

build/dosfstools/mkfs.fat.o: DOSFS_CFLAGS += -Dmain=mkfs_fat_main
build/dosfstools/fsck.fat.o: DOSFS_CFLAGS += -Dmain=fsck_fat_main

$(INSTALLER): $(IMAGE) installer/xrboot.h $(INSTALLER_SRC) $(DOSFS_OBJ) $(BUILTINS) $(LIBC)
	scripts/check_toolsfv.py $(IMAGE) > build/toolsfv_check.txt || { cat build/toolsfv_check.txt; exit 1; }
	$(AARCH64_CC) -std=c23 -O2 -static -nostdlib -fuse-ld=lld -s -Wall -Wextra -Werror -D_GNU_SOURCE \
		-DINSTALLER_VERSION='"$(INSTALLER_VERSION)"' \
		--embed-dir=$(dir $(IMAGE)) --embed-dir=$(dir $(PAYLOAD)) -o $@.unsigned $(SYSROOT)/usr/lib/crt1.o \
		$(SYSROOT)/usr/lib/crti.o $(INSTALLER_SRC) $(DOSFS_OBJ) $(LIBC) $(BUILTINS) $(SYSROOT)/usr/lib/crtn.o
	printf 'sha256 %s\n' $$(sha256sum < $@.unsigned | cut -c1-64) | cat $@.unsigned - > $@
	chmod +x $@
	rm $@.unsigned
	sha256sum $@

build/test_boot_manager: scripts/test_boot_manager.c scripts/test_fdt_lib.c $(wildcard $(XRBOOT)/*.[ch])
	mkdir -p build
	gcc $(CFLAGS) -Wno-discarded-qualifiers -fshort-wchar -DEFIAPI= -I $(EDK2)/MdePkg/Include \
		-I $(EDK2)/MdePkg/Include/X64 -I $(XRBOOT) -I $(LIBFDT) -o $@ \
		scripts/test_boot_manager.c scripts/test_fdt_lib.c $(LIBFDT)/fdt*.c

build/test_xrboot_units: installer/tests/test_units.c installer/xrboot.h $(addprefix installer/,quest.c fat.c hash.c util.c)
	mkdir -p build
	gcc -std=c23 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all -Wall -Wextra \
		-Werror -D_GNU_SOURCE -I installer -o $@ $(filter %.c,$^)

build/test_xrboot_log: Makefile scripts/test_xrboot_log.c $(XRBOOT)/Log.c $(XRBOOT)/XrBoot.h \
                     $(EDK2)/MdePkg/Library/BasePrintLib/PrintLib.c $(EDK2)/MdePkg/Library/BasePrintLib/PrintLibInternal.c
	mkdir -p build
	gcc -std=c11 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all \
		-Wall -Wextra -Werror -Wno-unused-parameter -Wno-implicit-fallthrough -fshort-wchar \
		-DEFIAPI= -DNO_MSABI_VA_FUNCS -DMDEPKG_NDEBUG \
		-D_PCD_GET_MODE_32_PcdMaximumAsciiStringLength=0 -D_PCD_GET_MODE_32_PcdMaximumUnicodeStringLength=0 \
		-I $(EDK2)/MdePkg/Include -I $(EDK2)/MdePkg/Include/X64 -I $(XRBOOT) -o $@ \
		scripts/test_xrboot_log.c $(EDK2)/MdePkg/Library/BasePrintLib/PrintLib.c \
		$(EDK2)/MdePkg/Library/BasePrintLib/PrintLibInternal.c

test: build/test_boot_manager build/test_xrboot_units build/test_xrboot_log | $(EDK2_BIN)/GenFv
	build/test_boot_manager $(TESTDATA)/vbmeta.img $(TESTDATA)/dtbo.img $(TESTDATA)/vbmeta.digest
	build/test_xrboot_units
	build/test_xrboot_log
	scripts/test_check_toolsfv.py
