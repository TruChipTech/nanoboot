#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Build NanoBoot for a QEMU 'virt' machine, put a signed demo "kernel" into
# slot A of a fresh boot-flash image and start QEMU on the terminal.
#
#   scripts/qemu-demo.sh <arm64|arm|riscv64> [dev|prod] [extra qemu arguments...]
#
# Leave QEMU with Ctrl-A X. To boot your own kernel instead of the demo
# payload, build a FIT with tools/mkfit.sh and pass it as KERNEL_FIT=<file>.
set -e
cd "$(dirname "$0")/.."

arch=${1:?usage: $0 <arm64|arm|riscv64> [dev|prod] [qemu args]}
flavour=${2:-dev}
[ $# -ge 2 ] && shift 2 || shift 1
O=build/$arch-$flavour
KEY=keys/dev.pem
OPENSBI=${OPENSBI:-/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin}

case $arch in
arm64)   qemu="qemu-system-aarch64 -cpu cortex-a53"; flash=64M; load=0x40200000 ;;
arm)     qemu="qemu-system-arm -cpu cortex-a15";     flash=64M; load=0x42000000 ;;
riscv64) qemu="qemu-system-riscv64 -bios none";      flash=32M; load=0x80200000 ;;
*) echo "unknown architecture '$arch'" >&2; exit 1 ;;
esac

make O=$O qemu_${arch}_${flavour}_defconfig
make O=$O -j"$(nproc)" all payload

parts="spl=$O/spl.bin nanoboot=$O/nanoboot.img"
if [ -n "$KERNEL_FIT" ]; then
	parts="$parts slot_a=$KERNEL_FIT"
else
	tools/mkfit.sh --arch $arch --kernel $O/payload.bin --load $load --key $KEY -o $O/demo.itb
	parts="$parts slot_a=$O/demo.itb"
fi
if [ $arch = riscv64 ]; then
	# Linux (and the demo payload) run in S-mode on top of OpenSBI, which NanoBoot loads and verifies
	tools/bin/nbimage create --type firmware --load 0x80000000 --key $KEY -o $O/sbi.img "$OPENSBI"
	parts="$parts sbi=$O/sbi.img"
fi
tools/bin/mkflash --board board/qemu-virt/board.h --size $flash -o $O/flash.img $parts

echo
echo "### starting QEMU ($arch, $flavour) - Ctrl-A X to quit"
exec $qemu -M virt -m 512M -nographic \
	-drive if=pflash,unit=0,format=raw,file=$O/flash.img \
	-device i6300esb -action watchdog=reset "$@"
