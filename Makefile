# NanoBoot top-level Makefile
#
#   make O=build/arm64 qemu_arm64_dev_defconfig
#   make O=build/arm64 [menuconfig]
#   make O=build/arm64
#
O ?= build
Q ?= @
KCONFIG_CONF ?= kconfig-conf
KCONFIG_MCONF ?= kconfig-mconf
HOSTCC ?= cc
srctree := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

-include $(srctree)/local.mk

export KCONFIG_CONFIG := $(abspath $(O))/.config
TOOLS := $(srctree)/tools/bin

# ---------------------------------------------------------------- config
ifeq ($(filter %config help clean distclean tools,$(MAKECMDGOALS)),)
ifeq ($(wildcard $(KCONFIG_CONFIG)),)
$(error No configuration in $(O). Run: make O=$(O) <board>_defconfig   (see 'make help'))
endif
include $(KCONFIG_CONFIG)
endif

unq = $(patsubst "%",%,$(1))

ifeq ($(CONFIG_ARM64),y)
ARCH := arm64
CROSS_COMPILE ?= aarch64-linux-gnu-
ARCH_CFLAGS := -march=armv8-a -mgeneral-regs-only -mstrict-align -mcmodel=small
endif
ifeq ($(CONFIG_ARM),y)
ARCH := arm
CROSS_COMPILE ?= arm-none-eabi-
ARCH_CFLAGS := -march=armv7-a -mfloat-abi=soft -mthumb -mno-unaligned-access
endif
ifeq ($(CONFIG_RISCV),y)
ARCH := riscv
CROSS_COMPILE ?= riscv64-unknown-elf-
ARCH_CFLAGS := -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany -mno-relax
endif

CC := $(CROSS_COMPILE)gcc
LD := $(CROSS_COMPILE)ld
OBJCOPY := $(CROSS_COMPILE)objcopy
OBJDUMP := $(CROSS_COMPILE)objdump
SIZE := $(CROSS_COMPILE)size

BOARD := $(call unq,$(CONFIG_BOARD_DIR))
GEN := $(O)/include/generated

# $(shell) does not see variables exported by make itself (PATH from local.mk)
CC_INC := $(shell PATH="$(PATH)" $(CC) -print-file-name=include 2>/dev/null)
CFLAGS := -std=gnu11 -Os -g -Wall -Wextra -Wno-unused-parameter -Werror=implicit-function-declaration \
	-ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -fno-common \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fno-delete-null-pointer-checks -fno-isolate-erroneous-paths-dereference \
	-ffunction-sections -fdata-sections -nostdinc -isystem $(CC_INC) \
	$(ARCH_CFLAGS) -I$(srctree)/include -I$(srctree)/arch/$(ARCH) -I$(srctree)/board/$(BOARD) \
	-I$(GEN) -include $(GEN)/config.h $(EXTRA_CFLAGS)
ASFLAGS := $(CFLAGS) -D__ASSEMBLY__
LDFLAGS := -nostdlib --gc-sections -z noexecstack --no-warn-rwx-segments
LIBGCC := $(shell PATH="$(PATH)" $(CC) $(ARCH_CFLAGS) -print-libgcc-file-name 2>/dev/null)

# ---------------------------------------------------------------- objects
# Objects common to SPL and main stage
core-y := arch/$(ARCH)/start.o arch/$(ARCH)/arch.o board/$(BOARD)/board.o \
	lib/string.o lib/printf.o lib/crc32.o lib/sha256.o common/nbimg.o common/nv.o
core-$(CONFIG_SIGNATURE) += lib/rsa.o $(GEN)/pubkey.o
core-$(CONFIG_OTP_FLASH_EMUL) += drivers/otp_flash.o
core-$(CONFIG_PCI) += drivers/pci.o
core-$(CONFIG_WATCHDOG) += drivers/wdt.o
core-$(CONFIG_WDT_I6300ESB) += drivers/wdt_i6300esb.o
core-$(CONFIG_WDT_SP805) += drivers/wdt_sp805.o
core-$(CONFIG_CFI_FLASH) += drivers/cfi_flash.o
ifeq ($(CONFIG_RISCV),y)
core-y += drivers/serial_ns16550.o
else
core-y += drivers/serial_pl011.o
endif

spl-y := $(core-y) spl/spl.o

main-y := $(core-y) common/main.o common/env.o common/bootflow.o common/boot.o \
	common/image.o lib/fdt.o common/blk.o
main-$(CONFIG_FIT) += common/fit.o
main-$(CONFIG_GZIP) += lib/inflate.o
main-$(CONFIG_SHELL) += common/shell.o common/cmds.o
main-$(CONFIG_RECOVERY) += common/ymodem.o common/recovery.o
main-$(CONFIG_VIRTIO_MMIO) += drivers/virtio_mmio.o
main-$(CONFIG_VIRTIO_BLK) += drivers/virtio_blk.o
main-$(CONFIG_VIRTIO_NET) += drivers/virtio_net.o
main-$(CONFIG_SDHCI) += drivers/sdhci.o
main-$(CONFIG_PARTITIONS) += fs/part.o
main-$(CONFIG_FS_FAT) += fs/fat.o
main-$(CONFIG_FS_EXT4) += fs/ext4.o
main-$(CONFIG_NET) += net/net.o

SPL_OBJS := $(addprefix $(O)/spl/,$(spl-y:$(GEN)/%=gen/%))
MAIN_OBJS := $(addprefix $(O)/main/,$(main-y:$(GEN)/%=gen/%))

# ---------------------------------------------------------------- targets
.PHONY: all clean distclean help defconfig menuconfig savedefconfig olddefconfig size tools FORCE
all: $(O)/spl.bin $(O)/nanoboot.img size

help:
	@echo "NanoBoot build"
	@echo "  make O=<dir> <name>_defconfig   configure (configs/: $(notdir $(wildcard $(srctree)/configs/*_defconfig)))"
	@echo "  make O=<dir> menuconfig         change the configuration"
	@echo "  make O=<dir>                    build spl.bin, nanoboot.bin, nanoboot.img"
	@echo "  make O=<dir> savedefconfig      write minimal config to <dir>/defconfig"
	@echo "  make tools                      build the host tools in tools/bin/"
	@echo "  CROSS_COMPILE=<prefix>          toolchain prefix (default depends on arch)"

# Kconfig front ends from the 'kconfig-frontends' package (the Linux kernel's conf/mconf)
KCONF_CHECK = command -v $(1) >/dev/null || { echo "*** $(1) not found: install kconfig-frontends (apt install kconfig-frontends-nox)"; exit 1; }
%_defconfig: FORCE
	$(Q)mkdir -p $(O)
	$(Q)$(call KCONF_CHECK,$(KCONFIG_CONF))
	$(Q)cd $(srctree) && $(KCONFIG_CONF) --defconfig=configs/$@ Kconfig >/dev/null
# make O=<dir> defconfig DEFCONFIG=<file>: configure from any defconfig file
defconfig: FORCE
	$(Q)mkdir -p $(O)
	$(Q)$(call KCONF_CHECK,$(KCONFIG_CONF))
	$(Q)cd $(srctree) && $(KCONFIG_CONF) --defconfig=$(abspath $(DEFCONFIG)) Kconfig >/dev/null
menuconfig: FORCE
	$(Q)$(call KCONF_CHECK,$(KCONFIG_MCONF))
	$(Q)cd $(srctree) && $(KCONFIG_MCONF) Kconfig
savedefconfig: FORCE
	$(Q)cd $(srctree) && $(KCONFIG_CONF) --savedefconfig=$(abspath $(O))/defconfig Kconfig
olddefconfig: FORCE
	$(Q)cd $(srctree) && $(KCONFIG_CONF) --olddefconfig Kconfig >/dev/null

# config.h: every "CONFIG_X=value" line of .config becomes "#define CONFIG_X value" (y -> 1)
$(GEN)/config.h: $(KCONFIG_CONFIG) $(srctree)/Kconfig
	$(Q)mkdir -p $(GEN)
	$(Q)awk '/^CONFIG_[A-Za-z0-9_]+=/ { i = index($$0, "="); v = substr($$0, i + 1); if (v == "y") v = "1"; \
		print "#define " substr($$0, 1, i - 1) " " v }' $(KCONFIG_CONFIG) > $@

# host tools (C, need OpenSSL and libfdt): tools/bin/
HOSTTOOLS := $(TOOLS)/.built
$(HOSTTOOLS): $(wildcard $(srctree)/tools/*.c $(srctree)/tools/*.h) $(srctree)/tools/Makefile
	$(Q)$(MAKE) --no-print-directory -C $(srctree)/tools HOSTCC="$(HOSTCC)"
	$(Q)touch $@
tools: $(HOSTTOOLS)

KEY := $(call unq,$(CONFIG_RSA_KEY))
KEYPATH := $(if $(filter /%,$(KEY)),$(KEY),$(srctree)/$(KEY))
$(GEN)/pubkey.c: $(KEYPATH) $(HOSTTOOLS) $(GEN)/config.h
	$(Q)$(TOOLS)/nbkey c $(KEYPATH) > $@
$(srctree)/keys/dev.pem:
	@echo "  KEYGEN  $@ (development key - do NOT ship)"
	$(Q)mkdir -p $(dir $@) && openssl genrsa -out $@ 2048 2>/dev/null

define rules
$(O)/$(1)/%.o: $(srctree)/%.c $(GEN)/config.h
	@mkdir -p $$(dir $$@)
	@echo "  CC[$(1)] $$*.c"
	$(Q)$(CC) $(CFLAGS) $(2) -MMD -MP -c $$< -o $$@
$(O)/$(1)/%.o: $(srctree)/%.S $(GEN)/config.h
	@mkdir -p $$(dir $$@)
	@echo "  AS[$(1)] $$*.S"
	$(Q)$(CC) $(ASFLAGS) $(2) -MMD -MP -c $$< -o $$@
$(O)/$(1)/gen/%.o: $(GEN)/%.c $(GEN)/config.h
	@mkdir -p $$(dir $$@)
	$(Q)$(CC) $(CFLAGS) $(2) -c $$< -o $$@
$(O)/$(1)/link.lds: $(srctree)/arch/link.lds.S $(GEN)/config.h
	@mkdir -p $$(dir $$@)
	$(Q)$(CC) -E -P -x assembler-with-cpp $(CFLAGS) $(2) -D__ASSEMBLY__ $$< -o $$@
endef
$(eval $(call rules,spl,-DSPL_BUILD))
$(eval $(call rules,main,))

# ---- test payload: a fake "kernel" with a real Linux image header (see test/)
ifeq ($(CONFIG_ARM),y)
PAYLOAD_BASE := $(shell printf '0x%x' $$(( $(CONFIG_RAM_BASE) + 0x2000000 )))
else
PAYLOAD_BASE := $(shell printf '0x%x' $$(( $(CONFIG_RAM_BASE) + 0x200000 )))
endif
payload-y := test/payload/start.o test/payload/payload.o lib/string.o lib/printf.o lib/crc32.o lib/fdt.o
ifneq ($(CONFIG_RISCV),y)
payload-y += drivers/serial_pl011.o
endif
PAYLOAD_OBJS := $(addprefix $(O)/main/payload/,$(payload-y))
$(eval $(call rules,main/payload,-DPAYLOAD_BUILD -DPAYLOAD_BASE=$(PAYLOAD_BASE)))
$(O)/payload.elf: $(PAYLOAD_OBJS) $(O)/main/payload/link.lds
	@echo "  LD      $@"
	$(Q)$(LD) $(LDFLAGS) -T $(O)/main/payload/link.lds $(PAYLOAD_OBJS) $(LIBGCC) -o $@
.PHONY: payload
payload: $(O)/payload.bin
	@echo "  PAYLOAD $(O)/payload.bin (load/entry $(PAYLOAD_BASE))"

$(O)/spl.elf: $(SPL_OBJS) $(O)/spl/link.lds
	@echo "  LD      $@"
	$(Q)$(LD) $(LDFLAGS) -T $(O)/spl/link.lds -Map $(O)/spl.map $(SPL_OBJS) $(LIBGCC) -o $@
$(O)/nanoboot.elf: $(MAIN_OBJS) $(O)/main/link.lds
	@echo "  LD      $@"
	$(Q)$(LD) $(LDFLAGS) -T $(O)/main/link.lds -Map $(O)/nanoboot.map $(MAIN_OBJS) $(LIBGCC) -o $@
$(O)/%.bin: $(O)/%.elf
	$(Q)$(OBJCOPY) -O binary $< $@

SIGN := $(if $(CONFIG_SIGNATURE),--key $(KEYPATH),)
$(O)/nanoboot.img: $(O)/nanoboot.bin $(HOSTTOOLS)
	@echo "  NBIMG   $@"
	$(Q)$(TOOLS)/nbimage create --type main --load $(CONFIG_TEXT_BASE) \
		--entry $(CONFIG_TEXT_BASE) $(SIGN) -o $@ $<

size: $(O)/spl.bin $(O)/nanoboot.bin
	@printf "  SIZE    spl.bin %d bytes, nanoboot.bin %d bytes\n" \
		`stat -c %s $(O)/spl.bin` `stat -c %s $(O)/nanoboot.bin`

clean:
	rm -rf $(O)/spl $(O)/main $(O)/include $(O)/*.elf $(O)/*.bin $(O)/*.img $(O)/*.map
distclean:
	rm -rf $(O)

-include $(SPL_OBJS:.o=.d) $(MAIN_OBJS:.o=.d)
