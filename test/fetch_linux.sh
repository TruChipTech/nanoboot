#!/bin/sh
# SPDX-License-Identifier: MIT
# Download Debian installer kernels + initrds used by the optional 'linux_boot' test.
#   test/fetch_linux.sh [arm64 arm riscv64]
set -e
cd "$(dirname "$0")/.."
BASE=https://deb.debian.org/debian/dists/trixie/main
for arch in ${@:-arm64 arm riscv64}; do
	case $arch in
	arm64)   dir=installer-arm64/current/images/netboot/debian-installer/arm64; kernel=linux ;;
	riscv64) dir=installer-riscv64/current/images/netboot/debian-installer/riscv64; kernel=linux ;;
	arm)     dir=installer-armhf/current/images/netboot; kernel=vmlinuz ;;
	*) echo "unknown architecture $arch" >&2; exit 1 ;;
	esac
	mkdir -p build/linux/$arch
	echo "fetching $arch kernel and initrd"
	curl -fL -o build/linux/$arch/kernel "$BASE/$dir/$kernel"
	curl -fL -o build/linux/$arch/initrd.gz "$BASE/$dir/initrd.gz"
done
