#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Boot a real Linux kernel (Debian 13 installer kernel) with NanoBoot in QEMU
# and land in a root shell on the serial console.
#
#   scripts/qemu-linux.sh <arm64|arm|riscv64> [dev|prod] [extra qemu arguments...]
#
# The kernel and initrd are packed into a signed FIT image, stored on an ext4
# virtio disk and booted through the normal slot-A path. Set INSTALLER=1 to
# start the unmodified Debian installer instead of a shell.
# Leave QEMU with 'poweroff -f' or Ctrl-A X.
set -e
cd "$(dirname "$0")/.."

arch=${1:?usage: $0 <arm64|arm|riscv64> [dev|prod] [qemu args]}
flavour=${2:-dev}
[ $# -ge 2 ] && shift 2 || shift 1
O=build/$arch-$flavour-linux
SRC=virtio0:0:/boot/linux.itb
L=build/linux/$arch
KEY=keys/dev.pem
OPENSBI=${OPENSBI:-/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin}

# arm64/riscv64 "Image" kernels are stored gzip compressed, the arm zImage unpacks itself
case $arch in
arm64)   qemu="qemu-system-aarch64 -cpu cortex-a53"; flash=64M; load=0x40200000; gz=--gzip ;;
arm)     qemu="qemu-system-arm -cpu cortex-a15";     flash=64M; load=0x44000000; gz= ;;
riscv64) qemu="qemu-system-riscv64 -bios none";      flash=32M; load=0x80200000; gz=--gzip ;;
*) echo "unknown architecture '$arch'" >&2; exit 1 ;;
esac

[ -f $L/kernel ] || test/fetch_linux.sh $arch
# The production build locks the environment, so the boot source is compiled in
# (CONFIG_BOOT_SLOT_A) rather than taken from a 'boot_a' variable in the flash.
make O=$O qemu_${arch}_${flavour}_defconfig
sed -i "s|^CONFIG_BOOT_SLOT_A=.*|CONFIG_BOOT_SLOT_A=\"$SRC\"|" $O/.config
make O=$O olddefconfig
make O=$O -j"$(nproc)" all

initrd=$L/initrd.gz
if [ -z "$INSTALLER" ]; then
	initrd=$L/initrd-shell.gz
	scripts/linux-shell-initrd.sh $L/initrd.gz $initrd
fi
tools/mkfit.sh --arch $arch --kernel $L/kernel $gz --load $load --ramdisk $initrd --key $KEY -o $O/linux.itb

# ext4 disk holding /boot/linux.itb (mke2fs -d needs no root)
tree=$O/linux-rootfs
mkdir -p $tree/boot
cp $O/linux.itb $tree/boot/linux.itb
[ ! -e $O/linux-disk.img ] || unlink $O/linux-disk.img
truncate -s 192M $O/linux-disk.img
mke2fs -q -t ext4 -d $tree $O/linux-disk.img

parts="spl=$O/spl.bin nanoboot=$O/nanoboot.img"
if [ $arch = riscv64 ]; then
	tools/bin/nbimage create --type firmware --load 0x80000000 --key $KEY -o $O/sbi.img "$OPENSBI"
	parts="$parts sbi=$O/sbi.img"
fi
tools/bin/mkflash --board board/qemu-virt/board.h --size $flash -o $O/flash-linux.img \
	$parts

echo
echo "### starting Linux on QEMU ($arch, $flavour) - 'poweroff -f' or Ctrl-A X to quit"
exec $qemu -M virt -m 1G -smp 2 -nographic \
	-drive if=pflash,unit=0,format=raw,file=$O/flash-linux.img \
	-drive if=none,id=nbdisk,format=raw,file=$O/linux-disk.img \
	-device virtio-blk-device,drive=nbdisk "$@"
