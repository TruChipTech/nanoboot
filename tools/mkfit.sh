#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Build (and optionally sign) a FIT image for NanoBoot.
#
#   mkfit.sh --arch arm64 --kernel Image --load 0x40200000 \
#            [--dtb board.dtb[:compatible] ...] [--ramdisk initrd.img] \
#            [--key keys/prod.pem] [--rollback N] -o image.itb
#
# One configuration is generated per --dtb (conf-1, conf-2, ...); the optional
# ":compatible" suffix lets NanoBoot pick the configuration that matches the
# board it runs on (CONFIG_FIT_BEST_MATCH), so one image serves several hardware
# revisions. Without --dtb the device tree handed over by the previous boot
# stage is used.
#
# The kernel must be uncompressed (arm64/riscv "Image", optionally with --gzip)
# or self-extracting (arm "zImage").
# Needs: mkimage (u-boot-tools), fdtput (device-tree-compiler), tools/bin/nbsign.
set -e
tools=$(cd "$(dirname "$0")" && pwd)

usage() {
	sed -n '3,18s/^# \{0,1\}//p' "$0" >&2
	exit 1
}
die() {
	echo "mkfit: $*" >&2
	exit 1
}
# 64-bit number -> two device tree cells
cells() {
	printf '<0x%x 0x%x>' $(($1 >> 32)) $(($1 & 0xffffffff))
}

arch= kernel= load= entry= gz= ramdisk= ramdisk_load= key= rollback= out= dtbs=
desc="NanoBoot FIT image"
nl='
'
while [ $# -gt 0 ]; do
	case $1 in
	--gzip) gz=1; shift; continue ;;
	-h | --help) usage ;;
	esac
	[ $# -ge 2 ] || usage
	case $1 in
	--arch) arch=$2 ;;
	--kernel) kernel=$2 ;;
	--load) load=$2 ;;
	--entry) entry=$2 ;;
	--dtb) dtbs="$dtbs$2$nl" ;;
	--ramdisk) ramdisk=$2 ;;
	--ramdisk-load) ramdisk_load=$2 ;;
	--description) desc=$2 ;;
	--key) key=$2 ;;
	--rollback) rollback=$2 ;;
	-o | --output) out=$2 ;;
	*) usage ;;
	esac
	shift 2
done
[ -n "$arch" ] && [ -n "$kernel" ] && [ -n "$load" ] && [ -n "$out" ] || usage
case $arch in
arm | arm64) ;;
riscv | riscv64) arch=riscv ;;
*) die "unknown architecture '$arch' (arm, arm64, riscv64)" ;;
esac
[ -f "$kernel" ] || die "cannot read $kernel"
abs() {
	echo "$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
}

tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT
kernel=$(abs "$kernel")
comp=none
if [ -n "$gz" ]; then
	gzip -9nc "$kernel" > "$tmp/kernel.gz"
	kernel=$tmp/kernel.gz
	comp=gzip
fi
hash='hash-1 { algo = "sha256"; };'
{
	echo '/dts-v1/;'
	echo "/ { description = \"$desc\"; #address-cells = <2>;"
	echo ' images {'
	echo "  kernel { description = \"kernel\"; data = /incbin/(\"$kernel\"); type = \"kernel\";"
	echo "   arch = \"$arch\"; os = \"linux\"; compression = \"$comp\";"
	echo "   load = $(cells "$load"); entry = $(cells "${entry:-$load}"); $hash };"
	n=0
	printf %s "$dtbs" | while IFS= read -r d; do
		n=$((n + 1))
		[ -f "${d%%:*}" ] || die "cannot read ${d%%:*}"
		echo "  fdt-$n { description = \"device tree\"; data = /incbin/(\"$(abs "${d%%:*}")\");"
		echo "   type = \"flat_dt\"; arch = \"$arch\"; compression = \"none\"; $hash };"
	done
	if [ -n "$ramdisk" ]; then
		[ -f "$ramdisk" ] || die "cannot read $ramdisk"
		echo "  ramdisk { description = \"ramdisk\"; data = /incbin/(\"$(abs "$ramdisk")\");"
		echo "   type = \"ramdisk\"; arch = \"$arch\"; os = \"linux\"; compression = \"none\";"
		[ -z "$ramdisk_load" ] || echo "   load = $(cells "$ramdisk_load");"
		echo "   $hash };"
	fi
	echo ' };'
	echo ' configurations { default = "conf-1";'
	n=0
	# no --dtb: a single configuration that uses the firmware device tree
	printf %s "${dtbs:-$nl}" | while IFS= read -r d; do
		n=$((n + 1))
		echo "  conf-$n { description = \"configuration $n\"; kernel = \"kernel\";"
		if [ -n "$d" ]; then
			echo "   fdt = \"fdt-$n\";"
			case $d in *:*) echo "   compatible = \"${d#*:}\";" ;; esac
		fi
		[ -z "$ramdisk" ] || echo '   ramdisk = "ramdisk";'
		echo '  };'
	done
	echo ' };'
	echo '};'
} > "$tmp/image.its"

mkimage -f "$tmp/image.its" "$out" > "$tmp/mkimage.log" 2>&1 || {
	cat "$tmp/mkimage.log" >&2
	die "mkimage failed"
}
if [ -n "$key" ]; then
	[ -x "$tools/bin/nbsign" ] || make -s -C "$tools" bin/nbsign
	"$tools/bin/nbsign" --key "$key" ${rollback:+--rollback "$rollback"} "$out" > /dev/null
elif [ -n "$rollback" ]; then
	nconf=$(printf %s "${dtbs:-$nl}" | grep -c '')
	n=1
	while [ $n -le "$nconf" ]; do
		fdtput -t u "$out" /configurations/conf-$n rollback-index "$rollback"
		n=$((n + 1))
	done
fi
