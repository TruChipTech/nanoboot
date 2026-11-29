#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Turn a Debian installer initrd into one that drops straight into a root shell
# on the serial console instead of starting the installer:
#
#   scripts/linux-shell-initrd.sh <installer-initrd.gz> <output.gz>
#
# The kernel unpacks concatenated cpio archives in order, so a second, tiny
# archive carrying a replacement /init is simply appended; busybox and the
# kernel modules still come from the installer initrd. No root needed.
set -e
in=${1:?usage: $0 <installer-initrd.gz> <output.gz>}
out=${2:?usage: $0 <installer-initrd.gz> <output.gz>}
tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT

cat > "$tmp/init" <<'EOF'
#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev 2>/dev/null
echo
echo "NanoBoot: Linux user space is up ($(uname -m), $(grep -c '^processor' /proc/cpuinfo) cpu)"
echo "          'reboot -f' returns to the bootloader, 'poweroff -f' leaves QEMU"
# PID 1 must never exit: restart the shell if it does
while :; do
	sh </dev/console >/dev/console 2>&1
	sleep 1
done
EOF
chmod 755 "$tmp/init"
(cd "$tmp" && echo init | cpio -o -H newc -R 0:0 2>/dev/null | gzip -9n) > "$tmp/overlay.gz"
cat "$in" "$tmp/overlay.gz" > "$out"
