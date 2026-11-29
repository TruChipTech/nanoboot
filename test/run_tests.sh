#!/bin/bash
# SPDX-License-Identifier: MIT
#
# NanoBoot functional test-suite: builds the bootloader and runs it in QEMU.
#
#   test/run_tests.sh                       all architectures, all tests
#   test/run_tests.sh --arch riscv64        one architecture (arm, arm64, riscv64)
#   test/run_tests.sh -k falcon -v          tests whose name contains 'falcon', show console
#   test/run_tests.sh --list
#
# Everything is generated under build/test/ (override with --out). The serial
# console transcript of every test is kept in build/test/logs/<arch>-<test>.log.
#
# Needs: the cross compilers, qemu-system-{arm,aarch64,riscv64}, kconfig-frontends,
# mkimage, dtc/fdtput, openssl, mtools, dosfstools, e2fsprogs, gdisk (sgdisk),
# util-linux (sfdisk).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TOOLS=$ROOT/tools/bin
OPENSBI=${OPENSBI:-/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin}
WDT="-device i6300esb -action watchdog=reset"

TESTS="size_budget shell_basics fit_boot_flash fit_dtb_ramdisk_config_select fit_gzip_kernel
storage_filesystems network_boot verify_warn_mode verify_enforced secure_chain_spl otp_root_of_trust
anti_rollback ab_trial_rollback fallback_chain falcon_mode falcon_save_from_shell recovery_ymodem
loady_and_flash_write env_lockdown shell_password rsa4096 privilege_levels linux_boot"

# ------------------------------------------------------------------ helpers
fail() {
	echo "$*" >&2
	exit 1
}
skip() {
	echo "$*" >&2
	exit 77
}
note() {
	echo "      $*"
}
# run a host command quietly; show its output only if it fails
run() {
	"$@" > "$T/cmd.log" 2>&1 || fail "command failed: $*"$'\n'"$(cat "$T/cmd.log")"
}

arch_setup() {
	ARCH=$1
	case $ARCH in
	arm64)
		QEMU=qemu-system-aarch64 CPU="-cpu cortex-a53" FLASH=64M RAM=0x40000000 PAYLOAD=0x40200000
		COMPAT=linux,dummy-virt EL=EL1 EL_VIRT=EL2 UNAME=aarch64 ;;
	arm)
		QEMU=qemu-system-arm CPU="-cpu cortex-a15" FLASH=64M RAM=0x40000000 PAYLOAD=0x42000000
		COMPAT=linux,dummy-virt EL=SVC EL_VIRT=HYP UNAME=armv7l ;;
	riscv64)
		QEMU=qemu-system-riscv64 CPU="-bios none" FLASH=32M RAM=0x80000000 PAYLOAD=0x80200000
		COMPAT=riscv-virtio EL=S-mode EL_VIRT= UNAME=riscv64 ;;
	*) echo "unknown architecture '$ARCH'" >&2; exit 2 ;;
	esac
	D=$OUT/$ARCH
	mkdir -p "$D"
	LOADADDR=$((RAM + 0x06000000))
}

genkey() { # name bits
	[ -f "$OUT/keys/$1.pem" ] || openssl genrsa -out "$OUT/keys/$1.pem" "$2" 2> /dev/null
}

# Build configs/qemu_<arch>_<flavour>_defconfig plus extra config lines -> $B
build() { # flavour [name [config lines...]]
	local flavour=$1 name=${2:-$1}
	shift
	if [ $# -gt 0 ]; then shift; fi
	B=$OUT/build/$ARCH-$name
	if [ -f "$T/built-$name" ]; then return 0; fi
	mkdir -p "$B"
	{
		cat "$ROOT/configs/qemu_${ARCH}_${flavour}_defconfig"
		printf '%s\n' "$@"
	} > "$B/test_defconfig.new"
	if [ ! -f "$B/.config" ] || ! cmp -s "$B/test_defconfig.new" "$B/test_defconfig"; then
		mv "$B/test_defconfig.new" "$B/test_defconfig"
		run make -C "$ROOT" O="$B" defconfig DEFCONFIG="$B/test_defconfig"
	fi
	run make -C "$ROOT" O="$B" -j"$(nproc)" all payload
	: > "$T/built-$name"
}

# The test kernel with its personality (tag, behaviour) patched in -> $PAY
payload() { # tag [behaviour [builddir]]
	local tag=$1 beh=${2:-ok} b=${3:-} keep=${B:-} off
	if [ -z "$b" ]; then
		build dev
		b=$B
		B=$keep
	fi
	PAY=$D/payload-$tag-$beh.bin
	cp "$b/payload.bin" "$PAY"
	off=$(grep -abo 'NBPAYCF' "$PAY" | head -n 1 | cut -d: -f1)
	[ -n "$off" ] || fail "payload marker not found"
	{ printf %s "$tag"; head -c 16 /dev/zero; } | head -c 16 | dd of="$PAY" bs=1 seek=$((off + 8)) conv=notrunc status=none
	{ printf %s "$beh"; head -c 8 /dev/zero; } | head -c 8 | dd of="$PAY" bs=1 seek=$((off + 24)) conv=notrunc status=none
}

keypath() {
	case $1 in
	dev) echo "$KEY" ;;
	other) echo "$KEY_OTHER" ;;
	4096) echo "$KEY4096" ;;
	esac
}

# FIT image around the test kernel -> $FIT
#   fit TAG [-b behaviour] [-k dev|other|4096|none] [-r rollback] [-d dtb[:compat]]... [-R ramdisk] [-n name] [-z]
fit() {
	local tag=$1 beh=ok key=dev name=
	local -a args=()
	shift
	while [ $# -gt 0 ]; do
		case $1 in
		-b) beh=$2; shift 2 ;;
		-k) key=$2; shift 2 ;;
		-r) args+=(--rollback "$2"); shift 2 ;;
		-d) args+=(--dtb "$2"); shift 2 ;;
		-R) args+=(--ramdisk "$2"); shift 2 ;;
		-n) name=$2; shift 2 ;;
		-z) args+=(--gzip); shift ;;
		*) fail "fit: bad option $1" ;;
		esac
	done
	payload "$tag" "$beh"
	FIT=$D/${name:-fit-$tag-$beh-$key}.itb
	if [ "$key" != none ]; then args+=(--key "$(keypath "$key")"); fi
	run "$ROOT/tools/mkfit.sh" --arch "$ARCH" --kernel "$PAY" --load "$PAYLOAD" -o "$FIT" "${args[@]}"
}

# OpenSBI wrapped in a NanoBoot firmware container -> $SBI
sbi() { # keyfile | none
	local -a sign=()
	SBI=$D/sbi-unsigned.img
	if [ "$1" != none ]; then
		SBI=$D/sbi-$(basename "$1").img
		sign=(--key "$1")
	fi
	run "$TOOLS/nbimage" create --type firmware --load "$RAM" -o "$SBI" "${sign[@]}" "$OPENSBI"
}

# Boot flash image from build $B; SPL + main stage (+ OpenSBI on RISC-V) are included
# unless given explicitly -> $FLASHIMG.   flash NAME [mkflash arguments...]
flash() {
	local name=$1 a
	local -a parts=("spl=$B/spl.bin" "nanoboot=$B/nanoboot.img")
	shift
	if [ "$ARCH" = riscv64 ]; then
		sbi "${FLASHKEY:-$KEY}"
		parts+=("sbi=$SBI")
	fi
	for a in "$@"; do
		case $a in
		spl=*) unset 'parts[0]' ;;
		nanoboot=*) unset 'parts[1]' ;;
		sbi=*) unset 'parts[2]' ;;
		esac
	done
	FLASHIMG=$D/flash-$name.img
	run "$TOOLS/mkflash" --board "$ROOT/board/qemu-virt/board.h" --size "$FLASH" -o "$FLASHIMG" "${parts[@]}" "$@"
}

# The device tree QEMU generates for this machine, tagged with a recognisable model -> $DTB
dumpdtb() { # name model
	DTB=$D/$1.dtb
	# shellcheck disable=SC2086
	"$QEMU" -M "virt,dumpdtb=$D/$1.raw.dtb" -m 512M -display none $CPU > /dev/null 2>&1 || true
	run dtc -I dtb -O dtb -o "$DTB" "$D/$1.raw.dtb"
	run fdtput -t s "$DTB" / model "$2"
}

# Deterministic pseudo-random file -> $BLOB, crc32 in $CRC
blob() { # name size seed
	BLOB=$D/$1
	CRC=$("$NBTEST" blob "$BLOB" "$2" "$3")
}

# Two little-endian words of a file as the 'md' command prints them
words() { # file offset
	# shellcheck disable=SC2046
	set -- $(od -An -v -tx4 -j "$2" -N 8 "$1")
	echo "$1 $2"
}

# --------------------------------------------------------------------- QEMU
QPID=
qemu_close() {
	if [ -n "$QPID" ]; then
		echo quit >&7 2> /dev/null || true
		exec 7>&- 8<&-
		kill "$QPID" 2> /dev/null || true
		wait "$QPID" "$CPID" 2> /dev/null || true
		QPID=
	fi
}

# Start QEMU on a flash image with the serial console on the helper.
#   [QMACHINE=,opt] [QSMP=n] [QMEM=size] qemu FLASH [extra qemu arguments...]
qemu() {
	local flash=$1 sock=$T/serial.sock
	local -a cmd
	shift
	qemu_close
	[ ! -e "$sock" ] || unlink "$sock"
	# shellcheck disable=SC2086
	cmd=("$QEMU" -M "virt${QMACHINE:-}" -m "${QMEM:-512M}" -smp "${QSMP:-1}" -display none -monitor none
		-chardev "socket,id=ser,path=$sock,server=on,wait=on" -serial chardev:ser
		-drive "if=pflash,unit=0,format=raw,file=$flash" $CPU "$@")
	printf '\n$ %s\n' "${cmd[*]}" >> "$LOG"
	LOGSTART=$(stat -c %s "$LOG")
	"${cmd[@]}" < /dev/null > "$T/qemu.out" 2>&1 &
	QPID=$!
	"$NBTEST" con "$sock" "$LOG" "$T" $VERBOSE < "$T/cin" > "$T/cout" 2>&3 &
	CPID=$!
	exec 7> "$T/cin" 8< "$T/cout"
	IFS= read -r -t 20 REPLY <&8 || REPLY="FAIL console helper did not start"
	[ "$REPLY" = OK ] || fail "QEMU did not start: ${cmd[*]}"$'\n'"$(cat "$T/qemu.out")"
}

con() {
	printf '%s\n' "$*" >&7
	IFS= read -r -t 1000 REPLY <&8 || REPLY="FAIL console helper is not responding"
}

# Wait for an extended regex on the console; consumes up to the end of the match.
# The match is left in $MATCH, the text before it in $T/before.
expect() { # regex [timeout]
	con "expect ${2:-20} $1"
	if [ "$REPLY" != OK ]; then
		fail "${REPLY#FAIL } waiting for /$1/"$'\n'"--- console tail ---"$'\n'"$(cat "$T/tail" 2> /dev/null)"$'\n'"$(cat "$T/qemu.out")"
	fi
	MATCH=$(< "$T/match")
}

# Like expect, and fail if BAD shows up before the pattern.
expect_not_before() { # bad regex [timeout]
	expect "$2" "${3:-20}"
	if grep -aqE "$1" "$T/before"; then fail "unexpected /$1/ before /$2/"; fi
}

hex() {
	printf %s "$1" | od -An -v -tx1 | tr -d ' \n'
}
send() {
	con "send $(hex "$1")"
	[ "$REPLY" = OK ] || fail "${REPLY#FAIL }"
}

# Run a shell command, leave its output in $OUTPUT
cmd() { # line [timeout]
	send "$1"$'\r'
	expect 'nanoboot> ' "${2:-20}"
	OUTPUT=$(< "$T/before")
}
has() {
	[[ $OUTPUT == *"$1"* ]]
}

to_shell() {
	expect 'Hit any key to stop autoboot'
	send ' '
	expect 'nanoboot> '
}

# Keep a key 'pressed' (auto-repeat) until the pattern appears, like a human holding it at reset.
hold_key() { # key regex [timeout]
	con "hold ${3:-20} $(hex "$1") $2"
	[ "$REPLY" = OK ] || fail "${REPLY#FAIL } holding '$1' for /$2/"$'\n'"$(cat "$T/tail" 2> /dev/null)"
}

wait_exit() {
	con "waitexit ${1:-10}"
	[ "$REPLY" = OK ] || fail "${REPLY#FAIL }"
}

ymodem() { # file
	con "ymodem $1"
	[ "$REPLY" = OK ] || fail "${REPLY#FAIL }"
}

# Wait for the test kernel to report in and validate the hand-off protocol; bootargs -> $ARGS
check_payload() { # tag [slot [el [timeout]]]
	local tag=$1 slot=${2:-} want=${3:-$EL} mode a0 a1
	expect "PAYLOAD\\[$tag\\]: running in [^ ]+, args [0-9a-f]+ [0-9a-f]+ [0-9a-f]+" "${4:-30}"
	[[ $MATCH =~ running\ in\ ([^ ,]+),\ args\ ([0-9a-f]+)\ ([0-9a-f]+) ]] || fail "cannot parse: $MATCH"
	mode=${BASH_REMATCH[1]} a0=${BASH_REMATCH[2]} a1=${BASH_REMATCH[3]}
	[ "$mode" = "$want" ] || fail "kernel entered in $mode, expected $want"
	if [ "$ARCH" = arm ] && { [ "$a0" != 0 ] || [ "$a1" != ffffffff ]; }; then
		fail "ARM boot protocol violated: r0=$a0 r1=$a1"
	fi
	if [ "$ARCH" = riscv64 ]; then expect 'PAYLOAD: SBI spec version [1-9]' 5; fi
	expect 'PAYLOAD: fdt ok' 5
	expect "PAYLOAD: bootargs '[^']*'" 5
	ARGS=${MATCH#*\'}
	ARGS=${ARGS%\'}
	if [ -n "$slot" ] && [[ $ARGS != *"nanoboot.slot=$slot"* ]]; then
		fail "bootargs do not name slot $slot: $ARGS"
	fi
}

# ==================================================================== tests
DESC_size_budget="SPL and main stage stay inside the size budget (dev < 128 KiB, prod < 64 KiB)."
size_budget() {
	local flavour limit spl main
	for flavour in dev prod; do
		[ $flavour = dev ] && limit=$((128 * 1024)) || limit=$((64 * 1024))
		build $flavour
		spl=$(stat -c %s "$B/spl.bin") main=$(stat -c %s "$B/nanoboot.bin")
		note "$flavour: spl $spl bytes, main $main bytes"
		if [ "$spl" -gt $((16 * 1024)) ] || [ "$main" -gt "$limit" ]; then
			fail "$flavour build too large: spl $spl, main $main"
		fi
	done
}

DESC_shell_basics="Dev shell: help, md/mw, environment persistence across reset, flash table, OTP view."
shell_basics() {
	local c addr
	build dev
	flash shell
	qemu "$FLASHIMG"
	expect "NanoBoot SPL .*\\($ARCH"
	expect "NanoBoot 1\\.[0-9]+\\.[0-9]+ \\($ARCH"
	to_shell
	cmd help
	for c in md mw boot reset printenv; do
		grep -aqE "^[[:space:]]+$c[[:space:]]" "$T/before" || fail "command '$c' missing from help"
	done
	addr=$(printf %x $((RAM + 0x1000000)))
	cmd "mw $addr deadbeef 4"
	cmd "md $addr 4"
	[ "$(grep -ao deadbeef "$T/before" | wc -l)" = 4 ] || fail "md/mw mismatch: $OUTPUT"
	cmd "flash info"
	has slot_a || fail "flash partition table missing"
	cmd otp
	has "not programmed" || fail "OTP should be blank"
	cmd "setenv testvar hello world"
	cmd saveenv
	cmd "setenv testvar2 second"
	cmd saveenv
	send $'reset\r'
	to_shell
	cmd printenv
	if ! has "testvar=hello world" || ! has "testvar2=second"; then
		fail "environment did not survive reset: $OUTPUT"
	fi
	cmd "setenv testvar"
	cmd "printenv testvar"
	has "not set" || fail "variable was not deleted"
	send $'poweroff\r'
	wait_exit
}

DESC_fit_boot_flash="Signed FIT in flash slot A boots; kernel gets the firmware device tree with patched bootargs."
fit_boot_flash() {
	build dev
	fit A
	flash fit "slot_a=$FIT"
	qemu "$FLASHIMG"
	expect 'FIT configuration signature OK'
	check_payload A a
	[[ $ARGS == *console=* ]] || fail "default bootargs missing: $ARGS"
	expect 'PAYLOAD\[A\]: boot confirmed'
	wait_exit
}

DESC_fit_dtb_ramdisk_config_select="FIT with two device trees and a ramdisk: configuration chosen by board compatible."
fit_dtb_ramdisk_config_select() {
	local good wrong
	build dev
	dumpdtb good fit-dtb-good
	good=$DTB
	dumpdtb wrong fit-dtb-WRONG
	wrong=$DTB
	blob ramdisk.bin 300000 7
	fit CFG -d "$wrong:acme,other-board" -d "$good:$COMPAT" -R "$BLOB" -n fit-multiconf
	flash multiconf "slot_a=$FIT"
	qemu "$FLASHIMG"
	expect "FIT: configuration 'conf-2'"
	expect "PAYLOAD\\[CFG\\]: running in $EL"
	expect "PAYLOAD: fdt ok, [0-9]+ bytes, model 'fit-dtb-good'"
	expect "PAYLOAD: bootargs '[^']*nanoboot.slot=a'"
	expect "PAYLOAD: initrd 300000 bytes crc32 $CRC"
	wait_exit
	# board_rev in the environment overrides the automatic match
	flash multiconf-rev "slot_a=$FIT" --env board_rev=acme,other-board
	qemu "$FLASHIMG"
	expect "FIT: configuration 'conf-1'"
	expect "model 'fit-dtb-WRONG'"
	wait_exit
}

DESC_fit_gzip_kernel="gzip compressed kernel in a FIT is unpacked to its load address; a damaged stream is refused."
fit_gzip_kernel() {
	local good bad fitarch
	build dev
	fit GZ -z -n fit-gzip
	flash gzip "slot_a=$FIT"
	qemu "$FLASHIMG"
	expect "kernel 'kernel' \\([0-9]+ bytes, gzip\\)"
	expect 'FIT configuration signature OK'
	expect "Kernel: unpacked to $(stat -c %s "$PAY") bytes"
	check_payload GZ a
	wait_exit
	# valid hashes and signature over a broken deflate stream: must fail cleanly and fall back
	payload GZBAD
	gzip -9nc "$PAY" > "$D/broken.gz.bin"
	"$NBTEST" xor "$D/broken.gz.bin" $(($(stat -c %s "$D/broken.gz.bin") / 2)) 0x55
	fitarch=$ARCH
	if [ "$ARCH" = riscv64 ]; then fitarch=riscv; fi
	cat > "$T/broken.its" << EOF
/dts-v1/;
/ { description = "broken gzip"; #address-cells = <2>;
  images { kernel { description = "k"; data = /incbin/("$D/broken.gz.bin"); type = "kernel"; arch = "$fitarch";
           os = "linux"; compression = "gzip"; load = <0 $PAYLOAD>; entry = <0 $PAYLOAD>;
           hash-1 { algo = "sha256"; }; }; };
  configurations { default = "conf-1"; conf-1 { description = "c"; kernel = "kernel"; }; }; };
EOF
	bad=$D/fit-gzip-broken.itb
	run mkimage -f "$T/broken.its" "$bad"
	run "$TOOLS/nbsign" --key "$KEY" "$bad"
	fit B
	good=$FIT
	flash gzip-bad "slot_a=$bad" "slot_b=$good"
	qemu "$FLASHIMG"
	expect 'FIT configuration signature OK'
	expect 'ERROR: kernel decompression failed'
	expect 'Boot: slot a is not bootable'
	check_payload B b
	wait_exit
}

# GPT disk (FAT32 + ext4 file systems) and an MBR SD card (FAT16 with a long name + raw FIT)
make_disks() {
	local fit_fat fit_ext fit_sdfs fit_raw p1=$T/p1.img p2=$T/p2.img p3=$T/p3.img tree=$T/ext i
	DISK=$D/disk.img
	SD=$D/sd.img
	fit FAT; fit_fat=$FIT
	fit EXT4; fit_ext=$FIT
	fit SDFAT16; fit_sdfs=$FIT
	fit SDRAW; fit_raw=$FIT
	blob big.bin $((5 * 1024 * 1024 + 123)) 99
	for i in "$DISK" "$SD" "$p1" "$p2" "$p3"; do
		[ ! -e "$i" ] || unlink "$i"
	done
	run truncate -s 40M "$p1"
	run mkfs.vfat -F 32 "$p1"
	run mmd -i "$p1" ::/boot
	run mcopy -i "$p1" "$fit_fat" ::/boot/a.itb
	run mcopy -i "$p1" "$BLOB" ::/boot/big.bin
	mkdir -p "$tree/boot/deep/dir"
	cp "$fit_ext" "$tree/boot/b.itb"
	cp "$BLOB" "$tree/boot/deep/dir/big.bin"
	for i in $(seq 0 39); do # make the directory span several blocks
		head -c "$i" /dev/zero | tr '\0' x > "$tree/boot/$(printf 'filler-with-a-rather-long-name-%03d.txt' "$i")"
	done
	run truncate -s 32M "$p2"
	run mke2fs -q -t ext4 -b 1024 -d "$tree" "$p2"
	run truncate -s 80M "$DISK"
	run sgdisk -n 1:2048:+40M -n 2:83968:+32M "$DISK"
	run dd if="$p1" of="$DISK" bs=512 seek=2048 conv=notrunc
	run dd if="$p2" of="$DISK" bs=512 seek=83968 conv=notrunc

	run truncate -s 16M "$p3"
	run mkfs.vfat -F 16 "$p3"
	run mcopy -i "$p3" "$fit_sdfs" "::/Kernel Image With Long Name.itb"
	run truncate -s 64M "$SD"
	printf '2048,32768,6\n34816,16384,da\n' | sfdisk -q "$SD" > "$T/cmd.log" 2>&1 || fail "sfdisk failed: $(cat "$T/cmd.log")"
	run dd if="$p3" of="$SD" bs=512 seek=2048 conv=notrunc
	run dd if="$fit_raw" of="$SD" bs=512 seek=34816 conv=notrunc
	DISKARGS=(-drive "if=none,id=nbdisk,format=raw,file=$DISK" -device virtio-blk-device,drive=nbdisk
		-device sdhci-pci -drive "if=none,id=nbsd,format=raw,file=$SD" -device sd-card,drive=nbsd)
}

DESC_storage_filesystems="virtio-blk + GPT + FAT32/ext4, SD card over SDHCI + MBR + FAT16 (long names) and raw partitions."
storage_filesystems() {
	local want src slot tag
	build dev
	make_disks
	flash storage --env boot_a=virtio0:1:/boot/a.itb --env boot_b=virtio0:2:/boot/b.itb --env boot_recovery=mmc0:2
	qemu "$FLASHIMG" "${DISKARGS[@]}"
	to_shell
	cmd blk
	for want in "virtio0: 80 MiB" virtio0:1 virtio0:2 "mmc0: 64 MiB" mmc0:1 mmc0:2; do
		has "$want" || fail "blk listing lacks '$want':"$'\n'"$OUTPUT"
	done
	cmd "ls virtio0:1 /boot"
	has a.itb || fail "FAT32 directory listing failed"
	cmd "ls virtio0:2 /boot"
	if ! has b.itb || ! has filler-with-a-rather-long-name-039.txt; then
		fail "ext4 directory listing failed:"$'\n'"$OUTPUT"
	fi
	cmd "ls mmc0:1"
	has "Kernel Image With Long Name.itb" || fail "FAT16 long file name listing failed"
	# multi-megabyte files read back bit-exact from both file systems
	want=$(words "$BLOB" $((5243000 - 8)))
	for src in virtio0:1:/boot/big.bin virtio0:2:/boot/deep/dir/big.bin; do
		cmd "load $src" 60
		has "5243003 bytes loaded" || fail "loading $src failed"
		cmd "md $(printf %x $((LOADADDR + 5243000 - 8))) 2"
		has "$want" || fail "$src: data mismatch ($want not in $OUTPUT)"
	done
	send $'boot a\r'
	check_payload FAT a
	wait_exit
	for slot in b:EXT4 recovery:SDRAW; do
		qemu "$FLASHIMG" "${DISKARGS[@]}"
		to_shell
		send "boot ${slot%:*}"$'\r'
		check_payload "${slot#*:}" "${slot%:*}"
		wait_exit
	done
	qemu "$FLASHIMG" "${DISKARGS[@]}" -global virtio-mmio.force-legacy=false
	to_shell
	send 'boot "mmc0:1:/kernel image with long name.itb"'$'\r' # FAT is case-insensitive
	check_payload SDFAT16 manual
	wait_exit
	qemu "$FLASHIMG" "${DISKARGS[@]}" -global virtio-mmio.force-legacy=false
	to_shell
	send $'boot b\r' # modern (v2) virtio-mmio transport
	check_payload EXT4 b
	wait_exit
}

DESC_network_boot="DHCP + TFTP download over virtio-net, then boot the downloaded FIT."
network_boot() {
	local tftp=$T/tftp want
	build dev
	mkdir -p "$tftp"
	fit NET
	cp "$FIT" "$tftp/net.itb"
	blob netbig.bin $((3 * 1024 * 1024 + 77)) 5
	cp "$BLOB" "$tftp/big.bin"
	flash net
	qemu "$FLASHIMG" -netdev "user,id=n0,tftp=$tftp,bootfile=net.itb" -device virtio-net-device,netdev=n0
	to_shell
	cmd dhcp
	has "DHCP: ip 10.0.2.15, server 10.0.2.2, bootfile net.itb" || fail "DHCP failed"
	cmd "tftp big.bin" 60
	has "3145805 bytes loaded" || fail "TFTP download of a 3 MiB file failed"
	want=$(words "$BLOB" $((3145800 - 8)))
	cmd "md $(printf %x $((LOADADDR + 3145800 - 8))) 2"
	has "$want" || fail "TFTP data mismatch"
	cmd "tftp nonexistent.bin"
	if ! has "No such file" && ! has ERROR; then fail "TFTP error not reported"; fi
	cmd tftp # uses the DHCP bootfile
	has "bytes loaded" || fail "TFTP of the DHCP boot file failed"
	cmd fitinfo
	has "kernel=kernel" || fail "fitinfo failed"
	send $'bootfit\r'
	check_payload NET manual
	wait_exit
}

DESC_verify_warn_mode="Development policy: bad signatures only warn, but corrupted data never boots."
verify_warn_mode() {
	local bad off good
	build dev
	fit UNSIGNED -k none
	flash warn-unsigned "slot_a=$FIT"
	qemu "$FLASHIMG"
	expect 'WARNING: FIT configuration: missing or invalid signature \(not enforced\)'
	check_payload UNSIGNED
	wait_exit
	fit OTHERKEY -k other
	flash warn-otherkey "slot_a=$FIT"
	qemu "$FLASHIMG"
	expect 'WARNING: FIT configuration: missing or invalid signature'
	check_payload OTHERKEY
	wait_exit
	# flip one bit inside the kernel image: the hash check must catch it and slot B takes over
	fit CORRUPT
	bad=$D/fit-corrupt.itb
	cp "$FIT" "$bad"
	off=$(grep -abo 'PAYLOAD\[' "$bad" | head -n 1 | cut -d: -f1)
	"$NBTEST" xor "$bad" $((off + 3)) 1
	fit B
	good=$FIT
	flash warn-corrupt "slot_a=$bad" "slot_b=$good"
	qemu "$FLASHIMG"
	expect "FIT: image 'kernel' sha256 mismatch"
	expect 'Boot: slot a is not bootable'
	check_payload B b
	wait_exit
}

build_prod() {
	build prod prod-wdt3 CONFIG_WDT_TIMEOUT=3 CONFIG_BOOTLIMIT=2
}

DESC_verify_enforced="Production policy: unsigned, wrongly signed and tampered images are refused; fallback works."
verify_enforced() {
	local a b tampered
	build_prod
	fit UNSIGNED -k none; a=$FIT
	fit OTHERKEY -k other; b=$FIT
	fit GOLDEN
	flash enf "slot_a=$a" "slot_b=$b" "recovery=$FIT"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'Secure: signatures ENFORCED'
	expect 'ERROR: FIT configuration: missing or invalid signature - refused'
	expect 'Boot: slot a is not bootable'
	expect 'ERROR: FIT configuration: missing or invalid signature - refused'
	expect 'Boot: slot b is not bootable'
	expect 'FIT configuration signature OK'
	check_payload GOLDEN recovery
	wait_exit
	if grep -aqF 'PAYLOAD[UNSIGNED]' "$LOG"; then fail "an unsigned image was executed"; fi
	# signed image whose signed load address was modified afterwards
	fit TAMPER
	tampered=$D/fit-tampered-meta.itb
	cp "$FIT" "$tampered"
	run fdtput -t x "$tampered" /images/kernel entry 0 "$(printf %x $((PAYLOAD + 4)))"
	fit B
	flash enf-meta "slot_a=$tampered" "slot_b=$FIT"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'ERROR: FIT configuration: missing or invalid signature - refused'
	check_payload B b
	wait_exit
}

DESC_secure_chain_spl="The SPL refuses a corrupted or unsigned main stage (and on RISC-V: unsigned SBI firmware)."
secure_chain_spl() {
	local bad=$D/nanoboot-corrupt.img unsigned=$D/nanoboot-unsigned.img
	build_prod
	cp "$B/nanoboot.img" "$bad"
	"$NBTEST" xor "$bad" 2000 0x40
	flash spl-corrupt "nanoboot=$bad"
	qemu "$FLASHIMG"
	expect 'ERROR: image hash mismatch'
	expect 'ERROR: SPL: main stage rejected'
	run "$TOOLS/nbimage" create --type main --load $((RAM + 0x0e100000)) -o "$unsigned" "$B/nanoboot.bin"
	flash spl-unsigned "nanoboot=$unsigned"
	qemu "$FLASHIMG"
	expect 'ERROR: main stage: missing or invalid signature - refused'
	expect 'ERROR: SPL: main stage rejected'
	if [ "$ARCH" = riscv64 ]; then
		fit A
		sbi none
		flash sbi-unsigned "slot_a=$FIT" "sbi=$SBI"
		qemu "$FLASHIMG"
		expect 'ERROR: firmware: missing or invalid signature - refused'
		expect 'ERROR: SBI firmware verification failed'
	fi
}

DESC_otp_root_of_trust="Key hash fuses: matching key is trusted, a different key is rejected, secure fuse forces enforcement."
otp_root_of_trust() {
	local a want
	build_prod
	fit A
	flash otp-ok "slot_a=$FIT" --otp-key "$KEY"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect "Secure: key 'dev' rsa2048, OTP hash match"
	check_payload A a
	wait_exit
	# fuses hold the hash of another key: nothing signed with the built-in key may run
	flash otp-bad "slot_a=$FIT" --otp-key "$KEY_OTHER"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'main stage: missing or invalid signature - refused'
	expect 'SPL: main stage rejected'
	# a *development* build on a device with the secure fuse blown must enforce signatures
	build dev
	fit UNSIGNED -k none; a=$FIT
	fit B
	flash otp-secure-dev "slot_a=$a" "slot_b=$FIT" --otp-key "$KEY" --otp-secure
	qemu "$FLASHIMG"
	expect 'Secure: signatures ENFORCED'
	expect 'missing or invalid signature - refused'
	check_payload B b
	wait_exit
	# burning fuses from the dev shell
	flash otp-burn
	qemu "$FLASHIMG"
	to_shell
	cmd "otp key"
	cmd "otp rollback 3"
	cmd otp
	want=$("$TOOLS/nbkey" hash "$KEY")
	if ! has "$want" || ! has "rollback   3"; then
		fail "fuse burning failed:"$'\n'"$OUTPUT"$'\n'"expected hash $want"
	fi
	cmd "otp rollback 2"
	cmd otp
	has "rollback   3" || fail "rollback counter went backwards"
	send $'reset\r'
	expect 'OTP hash match'
	expect 'rollback floor 3'
}

DESC_anti_rollback="Images older than the fuse counter are refused; a confirmed newer image raises the counter."
anti_rollback() {
	local old
	build_prod
	fit OLD -r 2 -n fit-rb2; old=$FIT
	fit NEW -r 5 -n fit-rb5
	flash rollback "slot_a=$old" "slot_b=$FIT" --otp-key "$KEY" --otp-rollback 3
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'rollback floor 3'
	expect 'ERROR: rollback index 2 is below the fuse value 3 - refused'
	expect 'Boot: slot a is not bootable'
	# slot B boots, but as a fallback (stage 1) it must not raise the floor
	check_payload NEW b
	wait_exit
	flash rollback2 "slot_a=$FIT" --otp-key "$KEY" --otp-rollback 3
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'Secure: raising rollback floor 3 -> 5'
	check_payload NEW a
	wait_exit
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT # same flash image: the fuses were really programmed
	expect 'rollback floor 5'
	check_payload NEW a
	wait_exit
}

DESC_ab_trial_rollback="A/B update: new slot hangs -> watchdog resets -> after bootlimit trial boots roll back."
ab_trial_rollback() {
	local a n
	build_prod
	fit A; a=$FIT
	fit BADUPDATE -b hang
	flash ab "slot_a=$a" "slot_b=$FIT" --env slot=b --env upgrade_available=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	for n in 1 2; do
		expect "Boot: trial boot $n/2 of slot b"
		expect 'Watchdog: armed, 3 s'
		expect 'PAYLOAD\[BADUPDATE\]: simulating a kernel hang'
		expect 'Reset cause: WATCHDOG' 15
	done
	expect 'Boot: slot b failed 2 trial boots - rolling back to slot a'
	check_payload A a
	wait_exit
	# the rollback is persistent: next power-up goes straight to slot A, no trial
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect_not_before 'trial boot|slot b' 'PAYLOAD\[A\]: running'
	wait_exit
	# a successful update: the OS confirms and slot B stays
	fit B
	flash ab-ok "slot_a=$a" "slot_b=$FIT" --env slot=b --env upgrade_available=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'Boot: trial boot 1/2 of slot b'
	check_payload B b
	wait_exit
}

DESC_fallback_chain="Unconfirmed boots: slot A hangs, slot B hangs, golden recovery image comes up."
fallback_chain() {
	local a b slot stage=0 i
	build prod prod-nofalcon CONFIG_WDT_TIMEOUT=3 CONFIG_BOOTLIMIT=2 CONFIG_FALCON=n
	fit A -b hang; a=$FIT
	fit B -b hang; b=$FIT
	fit GOLDEN
	flash chain "slot_a=$a" "slot_b=$b" "recovery=$FIT"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	for slot in A B; do
		for i in 1 2; do
			expect "PAYLOAD\\[$slot\\]: simulating a kernel hang" 30
			expect 'Reset cause: WATCHDOG' 15
		done
		expect "Boot: 2 unconfirmed boots at stage $stage - falling back"
		stage=1
	done
	check_payload GOLDEN recovery
	expect 'PAYLOAD\[GOLDEN\]: boot confirmed'
	wait_exit
}

# Falcon container around the test kernel and $FDTB -> $CONT
container() { # tag behaviour key|none [rollback]
	local -a sign=()
	CONT=$D/falcon-$1-unsigned.img
	if [ "$3" != none ]; then
		CONT=$D/falcon-$1-signed.img
		sign=(--key "$3")
	fi
	payload "$1" "$2" "$B"
	run "$TOOLS/nbimage" create --type falcon --load "$PAYLOAD" --dtb "$FDTB" --dtb-load $((RAM + 0x0d000000)) \
		--rollback "${4:-0}" -o "$CONT" "${sign[@]}" "$PAY"
}

DESC_falcon_mode="Falcon: SPL boots a signed kernel container directly; falls back to the main stage on failure."
falcon_mode() {
	local a b i
	build_prod
	dumpdtb falcon falcon-dtb
	FDTB=$DTB
	run fdtput -t s "$FDTB" /chosen bootargs "falcon-bootargs nanoboot.slot=falcon"
	run dtc -I dtb -O dts -o "$FDTB.dts" "$FDTB"
	sed -i "0,\\|/dts-v1/;|s||/dts-v1/;\n/memreserve/ $(printf 0x%x $((RAM + 0x0df00000))) 0x1000;|" "$FDTB.dts"
	run dtc -I dts -O dtb -p 0x4000 -o "$FDTB" "$FDTB.dts"

	container FALCON ok "$KEY"
	fit A; a=$FIT
	flash falcon "falcon=$CONT" "slot_a=$a" --env falcon=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'falcon image signature OK'
	expect 'SPL: falcon boot'
	check_payload FALCON
	[[ $ARGS == *falcon-bootargs* ]] || fail "falcon device tree was not used"
	wait_exit
	if tail -c +$((LOGSTART + 1)) "$LOG" | grep -aqE 'NanoBoot 1\.[0-9]+\.[0-9]+ \('; then
		fail "the main stage ran in falcon mode"
	fi

	# unsigned container in an enforcing build -> main stage boots slot A instead
	container FALCON ok none
	flash falcon-unsigned "falcon=$CONT" "slot_a=$a" --env falcon=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'falcon image: missing or invalid signature - refused'
	check_payload A a
	wait_exit

	# pending update -> falcon must not be used
	container FALCON ok "$KEY"
	fit B; b=$FIT
	flash falcon-upd "falcon=$CONT" "slot_a=$a" "slot_b=$b" --env falcon=1 --env slot=b --env upgrade_available=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'SPL: update pending, falcon skipped'
	check_payload B b
	wait_exit

	# falcon kernel hangs: after bootlimit watchdog resets the SPL hands over to the main stage
	container FHANG hang "$KEY"
	fit A -b hang
	flash falcon-hang "falcon=$CONT" "slot_a=$FIT" "slot_b=$b" --env falcon=1
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	for i in 1 2; do
		expect 'SPL: falcon boot'
		expect 'PAYLOAD\[FHANG\]: simulating a kernel hang'
	done
	expect 'SPL: 2 unconfirmed boots, falcon skipped' 15
	expect 'Boot: 2 unconfirmed boots at stage 0 - falling back'
	check_payload B b
	wait_exit

	# rollback protection applies to falcon containers too
	container FALCON ok "$KEY" 1
	fit A -r 4 -n fit-rb4
	flash falcon-rb "falcon=$CONT" "slot_a=$FIT" --env falcon=1 --otp-key "$KEY" --otp-rollback 4
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'falcon image rollback index 1 below fuse value'
	check_payload A a
	wait_exit
}

DESC_falcon_save_from_shell="Dev build: 'falcon save' snapshots kernel + patched device tree, next reset boots via the SPL."
falcon_save_from_shell() {
	build dev dev-falcon CONFIG_FALCON=y CONFIG_FALCON_ABORT_MS=50
	fit A -b reset
	flash falcon-save "slot_a=$FIT" --env falcon=0
	qemu "$FLASHIMG"
	to_shell
	cmd falcon
	has "falcon partition: empty" || fail "falcon partition should be empty"
	cmd "setenv bootargs saved-by-falcon console=ttyS0"
	cmd "falcon save" 60
	has "falcon: saved kernel" || fail "falcon save failed"
	cmd "falcon on"
	send $'reset\r'
	expect 'SPL: falcon boot'
	check_payload A a
	[[ $ARGS == *saved-by-falcon* ]] || fail "falcon device tree does not carry the saved bootargs"
	# the payload reboots without confirming; a key press during SPL forces the main stage
	expect 'PAYLOAD\[A\]: reboot'
	hold_key x 'SPL: key pressed, falcon skipped'
	hold_key x 'nanoboot> ' # still held: the main stage stops its autoboot as well
	sleep 0.3
	send $'\003' # drop the auto-repeated keys from the line buffer
	expect '\^C[[:space:]]+nanoboot> '
	cmd falcon
	if ! has unsigned || ! has falcon=1; then fail "falcon status wrong: $OUTPUT"; fi
	cmd "falcon clear"
	cmd falcon
	has "falcon partition: empty" || fail "falcon clear failed"
}

DESC_recovery_ymodem="Bricked device: recovery mode over serial, signed image installed with YMODEM, unsigned rejected."
recovery_ymodem() {
	build_prod
	flash recovery
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'Boot: slot recovery is not bootable'
	expect '\*\*\* RECOVERY MODE \(no bootable image\) \*\*\*'
	expect 'Send a signed FIT image with YMODEM'
	fit UNSIGNED -k none
	ymodem "$FIT"
	expect "Recovery: received 'fit-UNSIGNED-ok-none.itb'"
	expect 'missing or invalid signature - refused'
	expect 'Recovery: image rejected'
	expect '\*\*\* RECOVERY MODE'
	fit RESCUED
	ymodem "$FIT"
	expect "Recovery: received 'fit-RESCUED-ok-dev.itb', $(stat -c %s "$FIT") bytes"
	expect "Recovery: installing 'conf-1'"
	expect 'Recovery: done, resetting'
	check_payload RESCUED a
	wait_exit
	# the installed image is persistent
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	check_payload RESCUED a
	wait_exit
	# recovery can also be forced from the console with 'r' at reset
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	hold_key r '\*\*\* RECOVERY MODE \(requested from the console\) \*\*\*'
}

DESC_loady_and_flash_write="Dev shell: YMODEM download to RAM (loady), write to a flash slot, boot it."
loady_and_flash_write() {
	local size
	build dev
	flash loady
	qemu "$FLASHIMG"
	to_shell
	fit LOADY
	size=$(stat -c %s "$FIT")
	send $'loady\r'
	expect 'Ready for YMODEM transfer'
	ymodem "$FIT"
	expect "$size bytes loaded"
	expect 'nanoboot> '
	cmd "flash write slot_b $(printf %x "$LOADADDR")" 120
	has "writing $size bytes to 'slot_b'" || fail "flash write failed: $OUTPUT"
	cmd "slot b"
	cmd slot
	has "active slot       b" || fail "slot switch failed"
	send $'reset\r'
	check_payload LOADY b
	wait_exit
}

DESC_env_lockdown="Production: environment in flash cannot change bootargs/boot sources, only boot state."
env_lockdown() {
	local a b evil
	build_prod
	fit A; a=$FIT
	fit B; b=$FIT
	fit EVIL -k none; evil=$FIT
	flash lockdown "slot_a=$a" "slot_b=$b" "recovery=$evil" --env "bootargs=init=/bin/sh evil" \
		--env boot_a=flash:recovery --env boot_b=flash:recovery --env slot=b
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect 'Env: flash copy 1, locked down'
	check_payload B b
	if [[ $ARGS == *evil* ]] || [[ $ARGS != *console=* ]]; then
		fail "locked environment was overridden: $ARGS"
	fi
	wait_exit
	# the same flash content on a development build is honoured (and the unsigned image only warns)
	build dev
	flash no-lockdown "recovery=$evil" --env bootargs=custom-args --env boot_a=flash:recovery
	qemu "$FLASHIMG"
	check_payload EVIL a
	[[ $ARGS == *custom-args* ]] || fail "dev environment not honoured"
	wait_exit
}

DESC_shell_password="Shell locked with a password hash."
shell_password() {
	build dev dev-pw "CONFIG_SHELL_PASSWORD_SHA256=\"$(printf s3cret | sha256sum | cut -d' ' -f1)\""
	flash pw
	qemu "$FLASHIMG"
	expect 'Hit any key to stop autoboot'
	send ' '
	expect 'Password: '
	send $'wrong\r'
	expect 'Access denied'
	expect 'Password: '
	send $'s3cret\r'
	expect 'nanoboot> '
	cmd version
	has NanoBoot || fail "shell not usable after unlock"
}

DESC_rsa4096="Whole chain with an RSA-4096 key: SPL -> main stage -> FIT."
rsa4096() {
	local a
	build prod prod-rsa4096 CONFIG_WDT_TIMEOUT=3 CONFIG_BOOTLIMIT=2 "CONFIG_RSA_KEY=\"$KEY4096\""
	fit DEVKEY; a=$FIT
	fit K4096 -k 4096
	FLASHKEY=$KEY4096 flash rsa4096 "slot_a=$a" "slot_b=$FIT" --otp-key "$KEY4096"
	# shellcheck disable=SC2086
	qemu "$FLASHIMG" $WDT
	expect "Secure: key 'test4096' rsa4096, OTP hash match"
	expect 'missing or invalid signature - refused'
	expect 'FIT configuration signature OK'
	check_payload K4096 b
	wait_exit
}

DESC_privilege_levels="Entry in other privilege levels / SMP: ARM EL2+HYP (virtualization=on), ARM64 EL3, RISC-V 4 harts."
privilege_levels() {
	build dev
	fit A
	flash priv "slot_a=$FIT"
	if [ -n "$EL_VIRT" ]; then
		QMACHINE=,virtualization=on qemu "$FLASHIMG"
		expect "NanoBoot SPL .*, $EL_VIRT\\)"
		check_payload A a "$EL_VIRT"
		wait_exit
	fi
	if [ "$ARCH" = arm64 ]; then
		# started in EL3: the kernel is entered in EL2 if the CPU has it, else EL1
		QMACHINE=,secure=on qemu "$FLASHIMG"
		expect 'NanoBoot SPL .*, EL3\)'
		check_payload A a EL1
		QMACHINE=,secure=on,virtualization=on qemu "$FLASHIMG"
		expect 'NanoBoot SPL .*, EL3\)'
		check_payload A a EL2
	fi
	if [ "$ARCH" = riscv64 ]; then
		QSMP=4 qemu "$FLASHIMG"
		check_payload A a
		wait_exit
	fi
	QSMP=2 QMEM=256M qemu "$FLASHIMG" # minimum supported memory
	check_payload A a
	wait_exit
}

DESC_linux_boot="Real Linux: Debian kernel + initrd in a signed FIT on ext4, booted to a root shell, then rebooted."
linux_boot() {
	local src=$ROOT/build/linux/$ARCH fit=$D/linux.itb initrd=$D/initrd-shell.gz tree=$T/linuxfs disk=$D/linux-disk.img
	local load cycle
	local -a gz=(--gzip)
	[ -f "$src/kernel" ] || skip "no kernel in build/linux/$ARCH - run test/fetch_linux.sh"
	build dev
	run "$ROOT/scripts/linux-shell-initrd.sh" "$src/initrd.gz" "$initrd"
	load=$((RAM + 0x200000))
	if [ "$ARCH" = arm ]; then # the zImage unpacks itself
		load=$((RAM + 0x04000000))
		gz=()
	fi
	run "$ROOT/tools/mkfit.sh" --arch "$ARCH" --kernel "$src/kernel" --load "$load" --ramdisk "$initrd" \
		--key "$KEY" -o "$fit" "${gz[@]}"
	mkdir -p "$tree/boot"
	cp "$fit" "$tree/boot/linux.itb"
	[ ! -e "$disk" ] || unlink "$disk"
	run truncate -s 192M "$disk"
	run mke2fs -q -t ext4 -d "$tree" "$disk"
	flash linux --env boot_a=virtio0:0:/boot/linux.itb --env bootdelay=0
	QMEM=1G QSMP=2 qemu "$FLASHIMG" -drive "if=none,id=nbdisk,format=raw,file=$disk" -device virtio-blk-device,drive=nbdisk
	for cycle in 1 2; do # second pass: Linux reset the machine itself
		expect 'FIT configuration signature OK' 120
		expect 'Starting kernel at'
		expect 'Linux version [0-9][^ ]+ ' 120
		if [ $cycle = 1 ]; then note "$MATCH"; fi
		expect 'Kernel command line: .*nanoboot\.slot=a' 60
		expect 'Run /init as init process' 300
		expect "Linux user space is up \\($UNAME, 2 cpu\\)" 120
		if [ $cycle = 2 ]; then break; fi
		send 'echo kernel=$(uname -r)-shell-ok'$'\n' # a working interactive shell on the console
		expect 'kernel=[0-9]+\.[0-9]+[^ ]*-shell-ok' 30
		send 'grep -c nanoboot.slot=a /proc/cmdline; ls /proc/device-tree/chosen'$'\n'
		expect 'linux,initrd-start' 30
		send 'reboot -f || echo b > /proc/sysrq-trigger'$'\n' # PSCI / SBI reset back into the SPL
		expect 'NanoBoot SPL' 60
	done
}

# ===================================================================== main
ARCHES="arm64,arm,riscv64"
FILTER=
OUT=$ROOT/build/test
VERBOSE=
LIST=
while [ $# -gt 0 ]; do
	case $1 in
	--arch) ARCHES=$2; shift 2 ;;
	-k) FILTER=$2; shift 2 ;;
	--out) OUT=$(mkdir -p "$2" && cd "$2" && pwd); shift 2 ;;
	-v | --verbose) VERBOSE=-v; shift ;;
	--list) LIST=1; shift ;;
	*) sed -n '3,16s/^# \{0,1\}//p' "$0"; exit 2 ;;
	esac
done
if [ -n "$LIST" ]; then
	for t in $TESTS; do
		d=DESC_$t
		printf '%-32s %s\n' "$t" "${!d}"
	done
	exit 0
fi

mkdir -p "$OUT/logs" "$OUT/keys"
NBTEST=$OUT/nbtest
KEY=$ROOT/keys/dev.pem
KEY_OTHER=$OUT/keys/other.pem
KEY4096=$OUT/keys/test4096.pem
make -s -C "$ROOT/tools" || exit 2
${HOSTCC:-cc} -O2 -Wall -Wextra -o "$NBTEST" "$ROOT/test/nbtest.c" || exit 2
[ -f "$KEY" ] || { mkdir -p "$ROOT/keys" && openssl genrsa -out "$KEY" 2048 2> /dev/null; }
genkey other 2048
genkey test4096 4096

exec 3>&2 # console echo of the helper (-v)
total=0 passed=0 skipped=0 failed=
for arch in ${ARCHES//,/ }; do
	arch_setup "$arch"
	T=$(mktemp -d /tmp/nbtest-XXXXXX)
	mkfifo "$T/cin" "$T/cout"
	for t in $TESTS; do
		case $t in *"$FILTER"*) ;; *) continue ;; esac
		LOG=$OUT/logs/$arch-$t.log
		: > "$LOG"
		printf '%-8s %-32s ' "$arch" "$t"
		begin=$(date +%s.%N)
		(
			set -e
			shopt -s inherit_errexit
			trap "" PIPE
			trap qemu_close EXIT
			"$t"
		) > "$T/result" 2>&1
		rc=$?
		secs=$(echo "$(date +%s.%N) $begin" | awk '{ printf "%.1f", $1 - $2 }')
		total=$((total + 1))
		case $rc in
		0) status=PASS; passed=$((passed + 1)) ;;
		77) status=SKIP; skipped=$((skipped + 1)) ;;
		*) status=FAIL; failed="$failed  FAILED: $arch $t"$'\n' ;;
		esac
		notes=$(grep "^      " "$T/result")
		if [ $status = PASS ] && [ -n "$notes" ]; then printf "\n%s\n" "$notes"; fi
		echo "$status  (${secs}s)"
		[ $status = PASS ] || sed 's/^/    /' "$T/result"
	done
	rm -r "$T"
done
nfailed=$((total - passed - skipped))
printf '\n%d tests, %d passed, %d failed, %d skipped\n' "$total" "$passed" "$nfailed" "$skipped"
printf %s "$failed"
[ "$nfailed" = 0 ]
