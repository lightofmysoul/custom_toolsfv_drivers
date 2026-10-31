EDK2           := $(CURDIR)/tools/edk2
EDK2_BIN       := $(EDK2)/BaseTools/Source/C/bin
FV             := build/edk2/RELEASE_CLANGDWARF/FV/TOOLSFV.Fv
IMAGE          := build/toolsfv_launcher.img
PARTITION_SIZE := 2097152
LIBFDT         := $(EDK2)/MdePkg/Library/BaseFdtLib/libfdt/libfdt
LINUXBOOT      := ToolsFvPkg/Payloads/LinuxBoot
TESTDATA       := testdata/azci

export CLANGDWARF_BIN ?= /usr/lib/llvm/23/bin/
export PYTHONDONTWRITEBYTECODE := 1

.PHONY: all edk2 check test

all: $(IMAGE)

$(EDK2_BIN)/GenFv:
	$(MAKE) -C $(EDK2)/BaseTools

edk2: | $(EDK2_BIN)/GenFv
	WORKSPACE=$(CURDIR) PACKAGES_PATH=$(CURDIR):$(EDK2) EDK_TOOLS_PATH=$(EDK2)/BaseTools CONF_PATH=$(EDK2)/Conf \
		bash -c '. $(EDK2)/edksetup.sh >/dev/null && build -q -a AARCH64 -t CLANGDWARF -b RELEASE -p ToolsFvPkg/ToolsFvPkg.dsc'

$(IMAGE): edk2
	@test $$(stat -c %s $(FV)) -le $(PARTITION_SIZE) || { echo "$(FV) does not fit the partition"; exit 1; }
	cp $(FV) $@
	truncate -s $(PARTITION_SIZE) $@

check: $(IMAGE)
	scripts/check_toolsfv.py $<
	sha256sum $<

build/test_boot_manager: scripts/test_boot_manager.c scripts/test_fdt_lib.c $(wildcard $(LINUXBOOT)/*.[ch])
	mkdir -p build
	gcc $(CFLAGS) -Wno-discarded-qualifiers -fshort-wchar -DEFIAPI= -I $(EDK2)/MdePkg/Include \
		-I $(EDK2)/MdePkg/Include/X64 -I $(LINUXBOOT) -I $(LIBFDT) -o $@ \
		scripts/test_boot_manager.c scripts/test_fdt_lib.c $(LIBFDT)/fdt*.c

test: build/test_boot_manager | $(EDK2_BIN)/GenFv
	build/test_boot_manager $(TESTDATA)/vbmeta.img $(TESTDATA)/dtbo.img $(TESTDATA)/vbmeta.digest
	scripts/test_check_toolsfv.py
