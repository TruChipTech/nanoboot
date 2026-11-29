# NanoBoot

A small, fast, verified-boot bootloader for embedded Linux on **ARM (ARMv7-A)**,
**ARM64 (ARMv8-A)** and **RISC-V (RV64)**.

NanoBoot is written from scratch in freestanding C (no libc, no heap, no
third-party code in the binary). A two-stage design keeps the first stage at a
few KiB so it can run from on-chip SRAM, and the complete production
bootloader stays far below 64 KiB.

| Build (QEMU `virt`)      | SPL (`spl.bin`) | Main stage (`nanoboot.bin`) |
|--------------------------|-----------------|-----------------------------|
| arm, production          | 7.1 KiB         | 27.6 KiB                    |
| arm, development         | 5.4 KiB         | 35.8 KiB                    |
| arm64, production        | 13.5 KiB        | 41.9 KiB                    |
| arm64, development       | 10.9 KiB        | 53.5 KiB                    |
| riscv64, production      | 9.0 KiB         | 35.9 KiB                    |
| riscv64, development     | 6.4 KiB         | 47.9 KiB                    |

> **Test status.** Everything described as implemented below is exercised by an
> automated test-suite that boots NanoBoot in QEMU on all three architectures
> (see [Testing](#testing)), including booting an unmodified Debian 6.12 kernel
> to user space. NanoBoot has **not yet been run on physical hardware**; the
> [real hardware](#running-on-real-hardware) section explains what a board port
> needs and how to verify it.

---

## Contents

1. [Features](#features)
2. [Quick start (QEMU)](#quick-start-qemu)
3. [How it boots](#how-it-boots)
4. [Building and configuring](#building-and-configuring)
5. [Images and host tools](#images-and-host-tools)
6. [Boot sources, A/B updates and fallback](#boot-sources-ab-updates-and-fallback)
7. [Security and chain of trust](#security-and-chain-of-trust)
8. [Watchdog, falcon mode and recovery](#watchdog-falcon-mode-and-recovery)
9. [Shell reference](#shell-reference)
10. [Testing](#testing)
11. [Running on real hardware](#running-on-real-hardware)
12. [Limitations](#limitations)
13. [Source layout](#source-layout)

---

## Features

Legend: **yes** = implemented and covered by the QEMU test-suite, *partial* =
see note, **no** = not implemented.

| Area | Feature | Status | Notes |
|------|---------|--------|-------|
| Core | Two stages (SPL + main) | yes | SPL executes in place from flash, uses 64 KiB of SRAM |
| Core | Falcon mode (SPL boots the kernel directly) | yes | signed container, automatic fallback to the main stage |
| Core | Device tree: runtime patching | yes | `/chosen` bootargs, initrd, memory reservations |
| Core | Device tree: one image for several board revisions | yes | FIT configuration picked by `compatible` / `board_rev` |
| Core | FIT images (`.itb`) | yes | kernel + fdt + ramdisk, sha256/crc32 hashes, gzip kernels |
| Storage | CFI NOR flash (raw partitions) | yes | read / erase / program |
| Storage | SD card via SDHCI | yes | PIO mode, SDSC/SDHC, 4-bit bus |
| Storage | eMMC via SDHCI | *partial* | init sequence implemented, untested (QEMU 8.2 has no eMMC model) |
| Storage | virtio-blk | yes | legacy and modern virtio-mmio |
| Storage | MBR and GPT partition tables | yes | |
| Storage | FAT12/16/32, read-only | yes | long file names |
| Storage | ext2/ext4, read-only | yes | extents and classic block maps |
| Storage | SPI NOR / SPI NAND / UFS | **no** | see [Limitations](#limitations) |
| Storage | A/B slot switching with boot counting | yes | U-Boot compatible environment (`fw_setenv`) |
| Security | Verified boot, RSA-2048/3072/4096 + SHA-256 | yes | SPL -> main stage -> (OpenSBI) -> kernel/fdt/ramdisk |
| Security | ECDSA signatures | **no** | |
| Security | Root key hash in OTP fuses | yes | fuse driver interface + flash-backed emulation for QEMU |
| Security | Anti-rollback counter in OTP | yes | |
| Security | Locked environment, no shell in production | yes | optional password-locked shell |
| Reliability | Hardware watchdog, armed before OS hand-off | yes | i6300esb (QEMU); SP805 driver included, untested |
| Reliability | Automatic fallback to golden recovery image | yes | active slot -> other slot -> recovery image -> recovery mode |
| Reliability | Serial recovery (YMODEM) | yes | signature policy applies |
| Reliability | USB DFU | **no** | |
| Dev tools | Shell: `md`, `mw`, `boot`, `reset`, `printenv`, ... | yes | |
| Dev tools | Network boot: DHCP + TFTP | yes | virtio-net; compile-time option |
| Dev tools | Kconfig / `menuconfig` build system | yes | standard `kconfig-conf` / `kconfig-mconf` front ends |

### Development and production builds

Every board has two defconfigs that implement this split:

| Feature | `*_dev_defconfig` | `*_prod_defconfig` |
|---------|-------------------|--------------------|
| Interactive shell | enabled | not compiled in (`CONFIG_SHELL_PASSWORD_SHA256` can lock it instead) |
| Network (TFTP/DHCP) | enabled | not compiled in |
| Falcon mode | optional (`CONFIG_FALCON`) | enabled |
| Signature verification | warn only (`CONFIG_VERIFY_WARN`) | enforced (`CONFIG_VERIFY_ENFORCE`) |
| Watchdog | disabled | enabled |
| Environment | read/write | locked down (`CONFIG_ENV_LOCKDOWN`) |
| Unconfirmed-boot counter | disabled | enabled |

---

## Quick start (QEMU)

### 1. Prerequisites

Debian/Ubuntu package names:

```sh
sudo apt install make gcc libssl-dev libfdt-dev kconfig-frontends-nox \
     openssl device-tree-compiler u-boot-tools \
     qemu-system-arm qemu-system-misc \
     gcc-arm-none-eabi gcc-aarch64-linux-gnu gcc-riscv64-unknown-elf
# only for the test-suite:
sudo apt install mtools dosfstools e2fsprogs gdisk fdisk
```

The RISC-V examples use the OpenSBI binary that QEMU installs
(`/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin`).

Any bare-metal or Linux GCC works; select it with `CROSS_COMPILE=`:

| Architecture | Default `CROSS_COMPILE` | QEMU binary |
|--------------|-------------------------|-------------|
| arm          | `arm-none-eabi-`        | `qemu-system-arm` |
| arm64        | `aarch64-linux-gnu-`    | `qemu-system-aarch64` |
| riscv64      | `riscv64-unknown-elf-`  | `qemu-system-riscv64` |

(Developed with GCC 13 and QEMU 8.2.)

### 2. One-command demo

```sh
scripts/qemu-demo.sh arm64        # or: arm, riscv64   (second argument: dev | prod)
```

This configures and builds NanoBoot, wraps the bundled test "kernel" into a
signed FIT, assembles a boot-flash image and starts QEMU on your terminal:

```
NanoBoot SPL 1.0.0 (arm64, EL1)
Secure: main stage signature OK

NanoBoot 1.0.0 (arm64, EL1)
Secure: key 'dev' rsa2048, OTP key hash not programmed
Secure: signatures checked (warn only), rollback floor 0
Env: defaults (flash empty)
Hit any key to stop autoboot: 2 1 0
Boot: slot a from flash:slot_a
FIT: configuration 'conf-1', kernel 'kernel' (5064 bytes), rollback index 0
Secure: FIT configuration signature OK
FDT: from firmware, 1048576 bytes
Starting kernel at 40200000 (fdt 4d000000, slot a) ...

PAYLOAD[default]: running in EL1, args 4d000000 0 0
PAYLOAD: fdt ok, 1048576 bytes, model 'linux,dummy-virt'
PAYLOAD: bootargs 'console=ttyAMA0 earlycon nanoboot.slot=a'
```

Press a key during the countdown to get the `nanoboot>` shell. Leave QEMU with
`Ctrl-A X`.

### 3. The same thing step by step

```sh
# configure + build (output in build/arm64)
make O=build/arm64 qemu_arm64_dev_defconfig
make O=build/arm64 -j8                 # -> spl.bin, nanoboot.bin, nanoboot.img
make O=build/arm64 payload             # -> payload.bin, the test "kernel"

# a signed FIT image
tools/mkfit.sh --arch arm64 --kernel build/arm64/payload.bin --load 0x40200000 \
               --key keys/dev.pem -o build/arm64/demo.itb

# boot flash image: SPL, main stage and the FIT in slot A
tools/bin/mkflash --board board/qemu-virt/board.h --size 64M -o build/arm64/flash.img \
               spl=build/arm64/spl.bin nanoboot=build/arm64/nanoboot.img \
               slot_a=build/arm64/demo.itb

# run
qemu-system-aarch64 -M virt -cpu cortex-a53 -m 512M -nographic \
    -drive if=pflash,unit=0,format=raw,file=build/arm64/flash.img \
    -device i6300esb -action watchdog=reset
```

Per-architecture differences:

| | arm | arm64 | riscv64 |
|---|-----|-------|---------|
| defconfig | `qemu_arm_dev_defconfig` | `qemu_arm64_dev_defconfig` | `qemu_riscv64_dev_defconfig` |
| QEMU | `qemu-system-arm -M virt -cpu cortex-a15` | `qemu-system-aarch64 -M virt -cpu cortex-a53` | `qemu-system-riscv64 -M virt -bios none` |
| Flash image size | `64M` | `64M` | `32M` |
| Test kernel load address | `0x42000000` | `0x40200000` | `0x80200000` |
| Extra flash content | - | - | `sbi=` OpenSBI container (below) |

RISC-V needs an SBI implementation underneath Linux. NanoBoot loads OpenSBI
(`fw_dynamic`) from the `sbi` flash partition, verifies it like every other
stage and enters the kernel through it in S-mode:

```sh
tools/bin/nbimage create --type firmware --load 0x80000000 --key keys/dev.pem \
    -o build/riscv64/sbi.img /usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin
tools/bin/mkflash --board board/qemu-virt/board.h --size 32M -o build/riscv64/flash.img \
    spl=build/riscv64/spl.bin nanoboot=build/riscv64/nanoboot.img \
    sbi=build/riscv64/sbi.img slot_a=build/riscv64/demo.itb
qemu-system-riscv64 -M virt -bios none -m 512M -nographic \
    -drive if=pflash,unit=0,format=raw,file=build/riscv64/flash.img \
    -device i6300esb -action watchdog=reset
```

`-bios none` makes QEMU start in M-mode at the flash, as a real SoC would.
Useful additional QEMU options:

| Purpose | Options |
|---------|---------|
| Disk (`virtio0`) | `-drive if=none,id=nbdisk,format=raw,file=disk.img -device virtio-blk-device,drive=nbdisk` |
| SD card (`mmc0`, size must be a power of two) | `-device sdhci-pci -drive if=none,id=nbsd,format=raw,file=sd.img -device sd-card,drive=nbsd` |
| Network with built-in DHCP/TFTP server | `-netdev user,id=n0,tftp=/srv/tftp,bootfile=image.itb -device virtio-net-device,netdev=n0` |
| Watchdog | `-device i6300esb -action watchdog=reset` |
| ARM: start in EL2 / HYP | `-M virt,virtualization=on` |
| Serial on a socket (for YMODEM) | `-serial unix:/tmp/nb.sock,server=on,wait=off` |

### 4. Booting a real Linux kernel in QEMU

One command fetches a Debian 13 kernel (6.12), packs it with an initrd into a
signed FIT, stores that on an ext4 virtio disk and boots it to a root shell on
the serial console:

```sh
scripts/qemu-linux.sh arm64            # or arm, riscv64; add "prod" for the production build
```

```
NanoBoot 1.0.0 (arm64, EL1)
Secure: signatures ENFORCED, rollback floor 0
Boot: slot a from virtio0:0:/boot/linux.itb
Secure: FIT configuration signature OK
Starting kernel at 40200000 (fdt 4d000000, slot a) ...
[    0.000000] Linux version 6.12.117+deb13-arm64 ...
NanoBoot: Linux user space is up (aarch64, 2 cpu)
~ # uname -a
Linux (none) 6.12.117+deb13-arm64 #1 SMP Debian 6.12.117-1 aarch64 GNU/Linux
```

`reboot -f` resets through PSCI (ARM) or SBI (RISC-V) back into the SPL,
`poweroff -f` leaves QEMU. `INSTALLER=1 scripts/qemu-linux.sh arm64` starts the
unmodified Debian installer instead of the shell. The shell initrd is the
installer initrd with a replacement `/init` appended
(`scripts/linux-shell-initrd.sh`).

In the production build the environment is locked, so a `boot_a` variable in
the flash is ignored on purpose; the script compiles the boot source in with
`CONFIG_BOOT_SLOT_A="virtio0:0:/boot/linux.itb"`.

The same steps by hand, for a dev build:

```sh
test/fetch_linux.sh arm64        # Debian installer kernel + initrd -> build/linux/arm64/
tools/mkfit.sh --arch arm64 --kernel build/linux/arm64/kernel --gzip --load 0x40200000 \
               --ramdisk build/linux/arm64/initrd.gz --key keys/dev.pem -o linux.itb

# put it on an ext4 disk (no root needed) and point slot A at the file
mkdir -p rootfs/boot && cp linux.itb rootfs/boot/
truncate -s 192M disk.img && mke2fs -q -t ext4 -d rootfs disk.img
tools/bin/mkflash --board board/qemu-virt/board.h --size 64M -o flash.img \
    spl=build/arm64/spl.bin nanoboot=build/arm64/nanoboot.img \
    --env boot_a=virtio0:0:/boot/linux.itb

qemu-system-aarch64 -M virt -cpu cortex-a53 -m 1G -smp 2 -nographic \
    -drive if=pflash,unit=0,format=raw,file=flash.img \
    -drive if=none,id=nbdisk,format=raw,file=disk.img -device virtio-blk-device,drive=nbdisk
```

Without an `fdt` in the FIT, NanoBoot passes on the device tree it received
from the previous stage (here: the one QEMU generates), which is what you want
on the `virt` machine. Kernel load addresses: arm64 `RAM + 0x200000`, riscv64
`RAM + 0x200000`, arm zImage e.g. `RAM + 0x04000000` (no `--gzip`: a zImage
unpacks itself).

---

## How it boots

```
        reset
          |
   +------v-------+   executes in place from flash, data/stack in SRAM
   |     SPL      |   - console, DRAM init (board hook), watchdog on
   |   5-14 KiB   |   - falcon mode? ------------------------------+
   +------+-------+   - verify + load the main stage               |
          |                                                        |
   +------v-------+   runs from DRAM                               |
   |  main stage  |   - environment, security state, boot policy   |
   |  28-55 KiB   |   - load FIT from flash / SD / eMMC / disk /   |
   +------+-------+     TFTP, verify, patch device tree            |
          |           - shell / recovery mode if nothing boots     |
          |                                                        |
   +------v-------+   RISC-V only: OpenSBI (M-mode), loaded and    |
   |  (OpenSBI)   |   verified by NanoBoot                         |
   +------+-------+                                                |
          |<-------------------------------------------------------+
   +------v-------+
   |    Linux     |   arm: r0=0 r1=~0 r2=fdt   arm64: x0=fdt   riscv: a0=hart a1=fdt
   +--------------+
```

Privilege levels: the code runs at whatever level it is entered in. ARM64:
EL1/EL2 are used as they are; if entered in EL3 the kernel is started in EL2
(or EL1 if the CPU has no EL2). ARM: SVC or HYP. RISC-V: M-mode throughout,
the kernel is entered in S-mode via OpenSBI; secondary harts are parked and
handed to OpenSBI together with the boot hart.

### Boot flash layout (QEMU `virt`, `board/qemu-virt/board.h`)

| Partition  | Offset       | Size    | Content |
|------------|--------------|---------|---------|
| `spl`      | `0x0000000`  | 256 KiB | `spl.bin` (reset vector) |
| `nanoboot` | `0x0040000`  | 256 KiB | `nanoboot.img` (main stage container) |
| `env`      | `0x0080000`  | 256 KiB | environment, copy 1 |
| `env2`     | `0x00c0000`  | 256 KiB | environment, copy 2 |
| `otp`      | `0x0100000`  | 256 KiB | emulated OTP fuses |
| `sbi`      | `0x0140000`  | 768 KiB | OpenSBI container (RISC-V) |
| `falcon`   | `0x0200000`  | 6 MiB   | falcon container (kernel + device tree) |
| `slot_a`   | `0x0800000`  | 8 MiB   | FIT image, slot A |
| `slot_b`   | `0x1000000`  | 8 MiB   | FIT image, slot B |
| `recovery` | `0x1800000`  | 8 MiB   | golden recovery FIT |

Flash base: `0x00000000` (arm, arm64), `0x20000000` (riscv64).

### Memory map (offsets from the DRAM base, all in Kconfig)

| Region | Offset | Kconfig | Use |
|--------|--------|---------|-----|
| kernel area | `0x00000000` | - | kernel load addresses (OpenSBI at 0 on RISC-V) |
| image staging | `0x06000000` | `LOAD_ADDR`, `LOAD_MAX_SIZE` (112 MiB) | the FIT as loaded from storage / network |
| OS device tree | `0x0d000000` | `FDT_ADDR`, `FDT_MAX_SIZE` | patched tree handed to the kernel |
| NV boot state | `0x0df00000` | `NV_ADDR` | warm-reset persistent counter (reserved in the device tree) |
| SPL RAM | `0x0e000000` | `SPL_RAM_BASE` | SPL data + stack ("on-chip SRAM") |
| main stage | `0x0e100000` | `TEXT_BASE` | code, data, stack |

DRAM base is `0x40000000` (arm, arm64) or `0x80000000` (riscv64). The layout
needs 256 MiB of RAM; all values can be changed in `menuconfig`.

---

## Building and configuring

```sh
make O=build/x qemu_riscv64_prod_defconfig   # start from a defconfig in configs/
make O=build/x menuconfig                    # optional: change options
make O=build/x -j8                           # build
make O=build/x savedefconfig                 # minimal config -> build/x/defconfig
make help
```

Outputs in the build directory:

| File | What |
|------|------|
| `spl.bin` | first stage, goes to the start of the boot flash |
| `nanoboot.bin` | main stage, raw |
| `nanoboot.img` | main stage in a signed container - this is what the SPL loads |
| `spl.elf`, `nanoboot.elf`, `*.map` | for debugging (`gdb-multiarch`, `qemu -s -S`) |
| `payload.bin` | test kernel (`make payload`) |

Important options (`Kconfig`):

| Option | Meaning |
|--------|---------|
| `ARM` / `ARM64` / `RISCV` | architecture |
| `VERIFY_NONE` / `VERIFY_WARN` / `VERIFY_ENFORCE` | signature policy |
| `RSA_KEY` | PEM key whose public half is compiled in (default `keys/dev.pem`, generated on first build) |
| `FALCON`, `FALCON_ABORT_MS` | SPL direct kernel boot; time to wait for a key that skips it |
| `AB_UPDATE`, `BOOTLIMIT`, `BOOTCOUNT_NV` | slot switching and boot counting |
| `BOOT_SLOT_A`, `BOOT_SLOT_B`, `BOOT_RECOVERY`, `BOOTARGS` | default boot sources and kernel command line |
| `WATCHDOG`, `WDT_TIMEOUT`, `WDT_BOOT_ENABLE` | watchdog |
| `OTP`, `ANTI_ROLLBACK`, `ENV_LOCKDOWN` | fuses, rollback protection, locked environment |
| `SHELL`, `SHELL_PASSWORD_SHA256`, `BOOTDELAY`, `SILENT` | console behaviour |
| `NET`, `FS_FAT`, `FS_EXT4`, `SDHCI`, `VIRTIO_BLK`, `GZIP`, ... | drivers and features, each can be switched off |
| `RAM_BASE`, `TEXT_BASE`, `SPL_TEXT_BASE`, `SPL_RAM_BASE`, `LOAD_ADDR`, ... | memory layout |

`local.mk` in the source root, if present, is included by the Makefile for
machine-local settings (for example extending `PATH` to a toolchain).

---

## Images and host tools

The host tools are small C programs in `tools/` (OpenSSL for RSA and SHA-256,
libfdt for FIT editing) plus one shell script. The build compiles them into
`tools/bin/` on first use; `make tools` or `make -C tools` builds them alone.
Each prints its usage when run without arguments. There is no Python anywhere
in the build, the tools or the tests.

| Tool | Purpose |
|------|---------|
| `mkfit.sh` | build a FIT from kernel / device trees / ramdisk and sign it |
| `bin/nbsign` | sign the configurations of an existing FIT |
| `bin/nbimage` | create or inspect NanoBoot containers: main stage, OpenSBI (`firmware`), `falcon` |
| `bin/nbkey` | `hash <pem>`: key hash for the OTP fuses; `c <pem>`: C source (used by the build) |
| `bin/mkflash` | assemble / update a boot-flash image, pre-load environment and fuses |
| `bin/ymodem_send` | YMODEM sender for recovery mode and `loady` (serial port or QEMU socket) |

### FIT images

```sh
tools/mkfit.sh --arch arm64 --kernel Image --gzip --load 0x40200000 \
    --dtb board-revA.dtb:acme,board-a --dtb board-revB.dtb:acme,board-b \
    --ramdisk initramfs.cpio.gz --key keys/prod.pem --rollback 7 -o image.itb
```

* One configuration per `--dtb` (`conf-1`, `conf-2`, ...). NanoBoot selects the
  configuration whose `compatible` equals the `board_rev` environment variable
  or the board's own compatible string, else the FIT's `default`. `fit_conf`
  in the environment forces a configuration by name.
* The kernel must be an uncompressed `Image` (optionally stored gzip-compressed
  with `--gzip`) or a self-extracting `zImage`. The ramdisk is passed through
  untouched and used in place unless `--ramdisk-load` is given.
* FITs made directly with `mkimage` work as well, as long as the image data is
  embedded (no `-E`), then sign them with `bin/nbsign`.

**Signature format.** `bin/nbsign` adds `/configurations/<conf>/signature` with
`algo`, `key-name-hint` and `value`. The RSA PKCS#1 v1.5 / SHA-256 signature
covers the configuration name, its `rollback-index` and, for each of kernel,
fdt and ramdisk: image name, `type`, `compression`, `load`, `entry` and the
SHA-256 of the data. Signed images therefore cannot be re-combined, and load
addresses cannot be altered. This is NanoBoot's own scheme; signatures made
with `mkimage -k` (U-Boot's region hashing) are not understood.

### Keys

```sh
openssl genrsa -out keys/prod.pem 4096     # keep this file secret and off the build host if possible
make O=build/prod menuconfig                # Security -> RSA key = keys/prod.pem
tools/bin/nbkey hash keys/prod.pem           # value to burn into the OTP fuses
```

`keys/dev.pem` is generated automatically for development and must never be
used in a product.

### Flash images

```sh
tools/bin/mkflash --board board/qemu-virt/board.h --size 64M -o flash.img \
    spl=spl.bin nanoboot=nanoboot.img slot_a=a.itb slot_b=b.itb recovery=golden.itb \
    --env slot=a --env bootargs_a="root=/dev/vda2 ro" \
    --otp-key keys/prod.pem --otp-rollback 3 --otp-secure
tools/bin/mkflash --board board/qemu-virt/board.h --size 64M -o flash.img --update slot_b=new.itb
```

Partition offsets are parsed from the board header, so the tool always matches
the bootloader.

---

## Boot sources, A/B updates and fallback

### Where images come from

A boot source is a string:

| Form | Meaning |
|------|---------|
| `flash:<partition>` | FIT stored raw in a boot-flash partition |
| `<dev>:<part>` | FIT stored raw in a disk partition (`part` 0 = whole device) |
| `<dev>:<part>:<path>` | FIT file on a FAT or ext4 file system |

Devices: `virtio0`, `virtio1` (virtio-blk), `mmc0` (SD/eMMC). Examples:
`flash:slot_a`, `mmc0:2`, `mmc0:1:/boot/image.itb`, `virtio0:0:/boot/linux.itb`.

### Environment variables

| Variable | Default | Meaning |
|----------|---------|---------|
| `boot_a`, `boot_b`, `boot_recovery` | `flash:slot_a`, `flash:slot_b`, `flash:recovery` | boot source of each slot |
| `slot` | `a` | active slot |
| `upgrade_available` | unset | `1` marks the active slot as "on trial" |
| `bootcount`, `bootlimit` | 0, `CONFIG_BOOTLIMIT` (3) | trial boot counter and its limit |
| `bootargs` | `CONFIG_BOOTARGS` | kernel command line; `nanoboot.slot=<slot>` is appended |
| `bootargs_a`, `bootargs_b`, `bootargs_recovery` | unset | per-slot command line (e.g. a different `root=`) |
| `falcon` | `1` if built with `CONFIG_FALCON` | enables falcon mode in the SPL |
| `board_rev`, `fit_conf` | unset | FIT configuration selection |
| `bootdelay` | `CONFIG_BOOTDELAY` | autoboot countdown (shell builds), `-1` = never autoboot |
| `loadaddr` | `CONFIG_LOAD_ADDR` | staging address |
| `ipaddr`, `netmask`, `gatewayip`, `serverip`, `bootfile` | from DHCP | network settings |

The environment is stored redundantly in the `env`/`env2` flash sectors in
**U-Boot's format** (CRC32 + active/obsolete flag), written alternately so a
power cut never loses both copies. Linux can therefore read and change it with
the standard `fw_printenv`/`fw_setenv` tools (libubootenv / u-boot-tools). For
the QEMU layout `/etc/fw_env.config` would be:

```
# device     offset    env size  sector size
/dev/mtd0    0x80000   0x2000    0x40000
/dev/mtd0    0xc0000   0x2000    0x40000
```

With `CONFIG_ENV_LOCKDOWN` (production) only the boot-state variables `slot`,
`bootcount`, `upgrade_available` and `falcon` are taken from flash. Everything
else - command line, boot sources, limits - comes from the compiled-in defaults
and cannot be changed by whoever can write the flash.

### A/B update flow

1. The running system (slot A) writes the new image to slot B.
2. It runs `fw_setenv slot b`, `fw_setenv upgrade_available 1`, `fw_setenv bootcount 0` and reboots.
3. NanoBoot sees a trial: it increments `bootcount`, saves it and boots slot B.
4. The new system comes up and confirms: `fw_setenv upgrade_available 0`
   (and clears the NV counter, see below). Slot B is now permanent.
5. If the new system never confirms (hang -> watchdog, crash, power cycling),
   `bootcount` exceeds `bootlimit`: NanoBoot switches `slot` back to A, clears
   the trial and boots the old system.

### Fallback chain and the NV counter

Independently of updates, `CONFIG_BOOTCOUNT_NV` counts hand-offs to the OS that
were never confirmed, in a register that survives a warm reset. After
`bootlimit` unconfirmed boots the next *stage* is used:

```
stage 0: active slot  ->  stage 1: other slot  ->  stage 2: golden recovery image  ->  recovery mode
```

An image that cannot be loaded or fails verification falls through to the next
stage immediately. **The OS must clear the counter once it is healthy**,
otherwise ordinary reboots count as failures. On the QEMU board the register is
two words of reserved RAM at `CONFIG_NV_ADDR` (`devmem 0x4df00000 32 0`,
`devmem 0x4df00004 32 0`; `0x8df0...` on RISC-V); a real board should override
`board_nv_read()`/`board_nv_write()` with an RTC backup or PMIC scratch
register. A cold power-up starts again at stage 0.

---

## Security and chain of trust

```
boot ROM (SoC)  --verifies-->  SPL  --verifies-->  main stage  --verifies-->  FIT (kernel, fdt, ramdisk)
                               |                                  \--verifies-->  OpenSBI (RISC-V)
                               \--verifies-->  falcon container (falcon mode)
```

* The RSA public key is compiled into the SPL and the main stage. At start-up
  its SHA-256 is compared with the **key hash in the OTP fuses**. A mismatch
  means nothing signed with that key is accepted. On an unfused device the
  built-in key is trusted (unless the secure fuse is blown).
* Every stage is hashed with SHA-256; a hash mismatch (corruption) is always
  fatal for that image, in every build.
* The signature policy is `VERIFY_WARN` (development: report and continue) or
  `VERIFY_ENFORCE` (production: refuse). Blowing the **secure-boot fuse**
  (`otp secure`, `mkflash --otp-secure`) enforces signatures even on a
  development build.
* **Anti-rollback:** each signed FIT configuration and falcon container carries
  a `rollback-index`. Images below the fuse counter are refused. When a
  confirmed (non-trial) active slot with a higher, correctly signed index is
  booted, the counter is raised - up to 128 steps with the emulated fuses.
* **Production lock-down:** no shell and no network code in the binary, locked
  environment, recovery mode only accepts signed images.

The step "boot ROM verifies the SPL" is the SoC's job (its secure-boot
mechanism) and outside NanoBoot. The OTP layer is three small functions
(`otp_read_key_hash`, `otp_read_rollback`, `otp_secure_enabled` plus their
`burn` counterparts in `drivers/otp_flash.c`); on real silicon they are
replaced by the SoC's fuse controller. The flash-backed emulation only programs
bits 1 -> 0 and never erases, but it is an emulation: anyone who can erase the
flash externally can reset it.

---

## Watchdog, falcon mode and recovery

### Watchdog

With `CONFIG_WATCHDOG` the SPL arms the watchdog as early as possible
(`WDT_BOOT_ENABLE`), long operations kick it, and it is re-armed with
`WDT_TIMEOUT` seconds immediately before the jump into the kernel. The kernel's
watchdog driver has to take over within that time; if the kernel hangs the
board resets and the boot counters do their work. The cause of the last reset
is reported (`Reset cause: WATCHDOG`). Entering the shell or recovery mode
stops the watchdog.

### Falcon mode

The SPL boots a prepared container from the `falcon` partition and never loads
the main stage: reset -> SPL -> kernel. Conditions: built with `CONFIG_FALCON`,
`falcon=1` in the environment, no update on trial, fewer than `bootlimit`
unconfirmed boots, valid hash, valid signature (when enforced), rollback index
not below the fuses, and no key pressed on the console. Otherwise the SPL
silently continues to the main stage and the normal boot policy applies.

The container holds the kernel and a **fully prepared device tree** (command
line already in `/chosen`). Two ways to create it:

```sh
# on the build host (signed - required when signatures are enforced)
tools/bin/nbimage create --type falcon --load 0x40200000 --dtb board.dtb \
    --dtb-load 0x4d000000 --rollback 7 --key keys/prod.pem -o falcon.img Image
tools/bin/mkflash ... falcon=falcon.img --env falcon=1
```

```
# on the target, development builds: snapshot what the active slot would boot
nanoboot> falcon save
nanoboot> falcon on
```

Host-made device trees should reserve the NV page
(`/memreserve/ <CONFIG_NV_ADDR> 0x1000;`) and leave some free space
(`dtc -p 0x4000`), which OpenSBI needs on RISC-V. Ramdisks are not supported in
falcon mode. `CONFIG_FALCON_ABORT_MS` makes the SPL wait for a key so falcon
can be skipped by hand.

### Recovery mode

If no source is bootable (or `r` is held on the console at reset, or
`recovery` is typed in the shell) NanoBoot waits for a FIT image over the
serial line with YMODEM, verifies it under the normal signature and rollback
policy, writes it to slot A, resets the boot state and reboots:

```sh
tools/bin/ymodem_send --port /dev/ttyUSB0 image.itb      # real board
tools/bin/ymodem_send --socket /tmp/nb.sock image.itb    # QEMU -serial unix:/tmp/nb.sock,server=on,wait=off
sb --ymodem image.itb < /dev/ttyUSB0 > /dev/ttyUSB0     # lrzsz works too
```

Slot A must be a raw location (`flash:...` or `dev:part`) for this; files on
the read-only file systems cannot be written.

---

## Shell reference

Development builds only. Numbers are hexadecimal unless noted.

| Command | Description |
|---------|-------------|
| `help`, `version` | |
| `boot [a\|b\|recovery\|<source>]` | run the boot policy, or boot one slot / source |
| `bootfit [addr]`, `fitinfo [addr]` | boot / describe the FIT in memory (default `loadaddr`) |
| `slot [a\|b]` | show boot state / select the active slot |
| `confirm` | mark the boot good: clears `upgrade_available`, `bootcount`, NV counter |
| `falcon [save [source]\|clear\|on\|off]` | falcon container management |
| `printenv [name]`, `setenv <name> [value]`, `saveenv` | environment |
| `md <addr> [words]`, `mw <addr> <value> [count]` | memory display / write (32-bit) |
| `load <source> [addr]` | load an image or file into memory |
| `ls <dev:part> [/dir]`, `blk` | list files / block devices and partitions |
| `flash info \| erase <part> \| write <part> <addr> [len]` | boot flash |
| `dhcp`, `tftp [file] [addr]` | network (`CONFIG_NET`) |
| `loady [addr]` | receive a file with YMODEM |
| `recovery` | enter recovery mode |
| `otp [key\|secure\|rollback <n>]` | show fuses / **irreversibly** burn key hash, secure fuse, counter |
| `wdt start <s>\|stop\|kick` | watchdog (`CONFIG_WATCHDOG`) |
| `reset`, `poweroff` | |

Typical bring-up session:

```
nanoboot> dhcp
nanoboot> tftp image.itb
nanoboot> fitinfo
nanoboot> bootfit                      # try it from RAM
nanoboot> flash write slot_b 46000000  # happy? store it (length of the last download)
nanoboot> slot b
nanoboot> reset
```

---

## Testing

```sh
test/run_tests.sh                      # all architectures, ~7 minutes
test/run_tests.sh --arch riscv64 -k falcon -v
test/run_tests.sh --list
test/fetch_linux.sh                    # optional: enables the linux_boot test
```

The suite builds the needed configurations, generates keys, FITs, disk and
flash images, runs QEMU with the serial console on a socket and checks the
console output. Transcripts are kept in `build/test/logs/`. The stand-in
"kernel" (`test/payload/`) carries the genuine Linux image header of each
architecture and reports the registers, privilege level, device tree, command
line and initrd checksum it was started with; it can hang, reboot or confirm
the boot on request.

| Test | What it proves |
|------|----------------|
| `size_budget` | SPL < 16 KiB, production main stage < 64 KiB, development < 128 KiB |
| `shell_basics` | `help`, `md`/`mw`, `flash info`, `otp`, environment saved redundantly and kept over reset |
| `fit_boot_flash` | signed FIT from flash; boot protocol registers; firmware device tree with patched `bootargs` |
| `fit_dtb_ramdisk_config_select` | FIT with two device trees + ramdisk; configuration chosen by compatible and by `board_rev`; initrd CRC |
| `fit_gzip_kernel` | gzip kernel unpacked; damaged stream rejected cleanly with fallback |
| `storage_filesystems` | virtio-blk (legacy + modern), GPT, FAT32, ext4 (1 KiB blocks, multi-block directories), SD card over SDHCI, MBR, FAT16 long names, raw partitions; 5 MiB files read back bit-exact |
| `network_boot` | DHCP, TFTP (3 MiB file, error reporting), boot of the downloaded FIT |
| `verify_warn_mode` | development policy: unsigned / wrong key warn, corrupted data never runs |
| `verify_enforced` | production policy: unsigned, wrong key and modified metadata refused; fallback to the golden image |
| `secure_chain_spl` | SPL rejects corrupted and unsigned main stage; unsigned OpenSBI refused (RISC-V) |
| `otp_root_of_trust` | key hash match / mismatch, secure fuse forces enforcement, burning fuses from the shell |
| `anti_rollback` | old index refused, counter raised by a confirmed newer image and really persistent |
| `ab_trial_rollback` | hanging update -> watchdog resets -> persistent rollback; successful trial |
| `fallback_chain` | slot A hangs, slot B hangs -> golden recovery image |
| `falcon_mode` | signed falcon boot without the main stage; unsigned, pending update, hang and rollback cases |
| `falcon_save_from_shell` | `falcon save` on the target; key press skips falcon |
| `recovery_ymodem` | empty device -> recovery mode, unsigned upload rejected, signed upload installed and persistent, `r` at reset |
| `loady_and_flash_write` | YMODEM download, `flash write`, slot switch |
| `env_lockdown` | hostile flash environment ignored in production, honoured in development |
| `shell_password` | password-locked shell |
| `rsa4096` | the whole chain with a 4096-bit key |
| `privilege_levels` | ARM HYP / ARM64 EL2, ARM64 entered in EL3, RISC-V with 4 harts, 256 MiB RAM |
| `linux_boot` | Debian 6.12 kernel + initrd in a signed FIT on ext4, SMP, booted to a root shell; commands run, then Linux reboots the machine and it comes up again |

Result of the last full run on the development machine (GCC 13.2/13.3,
QEMU 8.2.2): **69 tests, 69 passed** (23 per architecture).

Not covered by tests, stated plainly: physical hardware, the eMMC
initialisation path, the SP805 watchdog driver, navigating the `menuconfig`
UI (it starts and renders; options were only changed through defconfigs), and using `fw_setenv` from a running Linux (the on-flash format is
U-Boot's, the tool itself was not run).

---

## Running on real hardware

NanoBoot currently ships one board, the QEMU `virt` machine. A port consists of
one directory and a few drivers; no core code needs to change.

### 1. What a board port contains

```
board/<name>/board.h     addresses, clocks, flash partition offsets (PART_*_OFF), env size
board/<name>/board.c     the hooks below
configs/<name>_dev_defconfig, configs/<name>_prod_defconfig
Kconfig                  a BOARD_<NAME> entry, BOARD_DIR and the memory-layout defaults
```

| Hook (`include/nanoboot.h`) | Purpose |
|-----------------------------|---------|
| `board_early_init()` | clocks, pin-mux, anything needed before the console |
| `board_dram_init()` | DDR controller / PHY training (SPL) |
| `board_fw_fdt()` | where the hardware device tree is, if a previous stage provides one |
| `board_reset()`, `board_poweroff()` | |
| `board_compatible()` | string used for FIT configuration matching |
| `board_flash_parts[]` | boot-flash partition table |
| `board_nv_read()`, `board_nv_write()` | optional: real NV register for the boot counter |

Drivers to provide if the SoC differs from what is there:

| Interface | Existing implementations | To add one |
|-----------|--------------------------|------------|
| console: `serial_init/putc/tstc/getc` | PL011, 16550 | new file in `drivers/`, select it in the `Makefile` |
| boot flash: `flash_ptr`, `flash_erase/program` | memory-mapped CFI NOR | see the note on boot media below |
| block device: `struct blk_dev` (`read`, `write`) | virtio-blk, SDHCI | register with `blk_register()` from `storage_init()` |
| watchdog: `struct wdt_ops` | i6300esb, SP805 | add to the list in `drivers/wdt.c` |
| fuses: `otp_*()` | flash emulation | implement against the SoC fuse controller |
| timer: `arch_timer_ticks/hz` | ARM generic timer, RISC-V CLINT | in `arch/` or the board |

The SDHCI driver finds its controller on PCI; for a memory-mapped SDHCI only
the base address lookup in `sdhci_probe()` changes.

**Boot medium.** The SPL as shipped expects the main stage in *memory-mapped*
flash (parallel NOR, or SPI NOR behind an XIP/memory-mapped controller) and
reads it through `flash_ptr()`. If your boot ROM instead loads the SPL from
SD/eMMC/SPI into SRAM, set `SPL_TEXT_BASE` to that SRAM address and give the
SPL a way to read the main stage from the same medium (a minimal read-only
driver behind `flash_ptr`-style access); this part is board work that is not
done yet.

### 2. Architecture notes

* **ARM64.** On most SoCs TF-A runs first and starts the bootloader as BL33 in
  EL2: build NanoBoot's *main stage* for the BL33 load address (`TEXT_BASE`),
  or use SPL + main stage if TF-A hands over early. PSCI (CPU bring-up, reset)
  is then provided by TF-A. NanoBoot can also start in EL3 and drop to EL2, but
  it does not install a secure monitor or configure the GIC for the non-secure
  world, so without TF-A Linux has no PSCI (single core, no reset).
* **ARM (v7-A).** Entry in SVC or HYP mode with MMU and caches off; the kernel
  is entered in the same mode.
* **RISC-V.** Entry in M-mode with `a0` = hart id, `a1` = device tree. Put an
  OpenSBI `fw_dynamic.bin` built for your platform into the `sbi` partition
  (`nbimage create --type firmware --load <FW_TEXT_START>`). Set
  `BOARD_CLINT_BASE`, `BOARD_TIMER_HZ` and `BOARD_MAX_HARTS`. Hart 0 is the
  boot hart.
* The device tree handed to Linux comes from the FIT (recommended on real
  boards) or from the previous stage.

### 3. Build and flash

```sh
make O=build/myboard myboard_prod_defconfig
make O=build/myboard -j8 CROSS_COMPILE=aarch64-none-elf-

tools/mkfit.sh --arch arm64 --kernel Image --gzip --load <addr> --dtb myboard.dtb \
               --key keys/prod.pem --rollback 1 -o image.itb
tools/bin/mkflash --board board/myboard/board.h --size <flash size> -o flash.img \
               spl=build/myboard/spl.bin nanoboot=build/myboard/nanoboot.img \
               slot_a=image.itb slot_b=image.itb recovery=image.itb
```

Write `flash.img` with whatever programs the boot device: an external
programmer (`flashrom -p <programmer> -w flash.img`), JTAG
(`openocd ... -c "flash write_image erase flash.img <flash base> bin"`), or the
SoC vendor's download tool. To update single partitions later use the offsets
from the board header, the shell (`tftp` / `loady` + `flash write`), recovery
mode, or Linux MTD tools.

### 4. Verifying a new board

Work through these in order with a development build and a serial terminal
(115200 8N1); each step has a counterpart in the QEMU test-suite, whose log in
`build/test/logs/` shows the expected output.

1. **SPL banner** `NanoBoot SPL ... (arch, level)` - reset vector, SRAM, UART and clocks work.
2. **Main stage banner** and `Env:` line - DRAM works, the main stage was verified and copied.
3. **Shell**: `md`/`mw` on a DRAM address, `flash info`, `setenv x 1; saveenv; reset; printenv x` - flash erase/program and the redundant environment.
4. **Storage**: `blk`, `ls mmc0:1`, `load mmc0:1:/boot/image.itb` - block driver, partition table, file system.
5. **Boot** a known-good kernel FIT: `bootfit` after `tftp`/`loady`, then from its final location with `boot a`. If the kernel is silent, boot `payload.bin` first (rebuild with your UART) to see exactly which registers, device tree and command line arrive.
6. **Watchdog**: `wdt start 5` and wait for the reset and `Reset cause: WATCHDOG`; then boot a kernel without watchdog driver and watch the fallback.
7. **A/B**: from Linux `fw_setenv slot b; fw_setenv upgrade_available 1; reboot`, once with and once without confirming.
8. **Security** (production build): unsigned and wrongly signed FITs must be refused; `otp` shows the fuse state. Burn fuses (`otp key`, `otp secure`, or the SoC tool) only when everything else works - it cannot be undone.
9. **Recovery**: erase the slots, check that recovery mode appears and accepts a signed image over YMODEM.
10. **Falcon**: `falcon save`, `falcon on`, reset; measure boot time with the SPL banner as the reference point.

Debugging in QEMU or over JTAG: `qemu-system-... -s -S`, then
`gdb-multiarch build/x/spl.elf -ex "target remote :1234"` (load
`nanoboot.elf` symbols for the main stage).

---

## Limitations

* **No physical hardware has been tested yet**; only the QEMU `virt` board exists.
* **Not implemented:** SPI NOR, SPI/raw NAND, UFS, USB (DFU), ECDSA, FIT
  external data, U-Boot's FIT signature format, compression other than gzip
  for the kernel, IPv6, symbolic links and inline data on ext4, writing to
  file systems.
* **The SPL loads the main stage from memory-mapped flash only** (see boot medium above).
* **MMU and data cache stay off.** This is irrelevant in QEMU but on real
  Cortex-A cores hashing and unpacking a large kernel is noticeably slower than
  it could be; an identity-mapped MMU setup is the first optimisation to add
  for a real board. Falcon mode with a small, uncompressed kernel is least affected.
* **ARM64 EL3 start** hands over to EL2/EL1 without a secure monitor (no PSCI
  for Linux). Use TF-A on real boards.
* **The OTP driver in the tree is an emulation** in flash; it models the
  semantics, not the tamper resistance, of real fuses.
* **Anti-rollback counter range** is 0..128 with the emulated fuses.
* PCI support is minimal: bus 0, function 0, memory BARs, no bridges.
* RISC-V: 64-bit only; hart 0 is assumed to be the boot hart.
* Timing side channels are only considered in the RSA padding comparison; the
  code has not had an independent security review.

---

## Source layout

```
arch/{arm,arm64,riscv}/   reset code, exception vectors, kernel entry, timer
arch/link.lds.S           linker script for SPL, main stage and test payload
board/qemu-virt/          the QEMU 'virt' board for all three architectures
spl/spl.c                 first stage: falcon mode, load + verify the main stage
common/main.c             main stage entry
common/bootflow.c         A/B policy, boot counting, fallback chain
common/boot.c             FIT -> kernel + device tree hand-off, falcon save
common/fit.c              FIT parsing, hashes, configuration signature
common/nbimg.c            signature policy, NanoBoot image containers
common/env.c, nv.c        environment, NV boot-state register
common/image.c, blk.c     image locations, block layer
common/shell.c, cmds.c    shell
common/recovery.c, ymodem.c
lib/                      string, printf, crc32, sha256, rsa, fdt, inflate
drivers/                  uart, CFI flash, OTP, PCI, watchdog, SDHCI, virtio
fs/                       MBR/GPT, FAT, ext4
net/net.c                 ARP, UDP, DHCP, TFTP
tools/                    host tools (C sources, mkfit.sh; binaries in tools/bin/)
scripts/qemu-demo.sh      build + run the demo payload in QEMU
scripts/qemu-linux.sh     build + boot real Linux to a shell in QEMU
test/                     test-suite (run_tests.sh + nbtest.c), test kernel, Linux fetch script
configs/                  defconfigs
```

## License

NanoBoot's own sources carry `SPDX-License-Identifier: MIT` tags as a
placeholder; pick the license you want for the project and adjust the tags
(there is no top-level LICENSE file yet).
