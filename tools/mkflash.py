#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Assemble a boot flash image from partition contents.

  mkflash.py --board board/qemu-virt/board.h --size 64M -o flash.img \\
      spl=spl.bin nanoboot=nanoboot.img slot_a=a.itb [sbi=sbi.img] \\
      [--env key=value ...] [--otp-key keys/prod.pem] [--otp-secure] [--otp-rollback N]

Partition offsets are read from the PART_*_OFF definitions in the board header,
so the tool always matches the bootloader. Unwritten flash is 0xFF (erased).
"""
import argparse, os, re, sys, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nbkey


def size(s):
    m = re.fullmatch(r"(\d+|0x[0-9a-fA-F]+)([kKmM]?)", s)
    return int(m.group(1), 0) * {"": 1, "k": 1024, "m": 1 << 20}[m.group(2).lower()]


def layout(header):
    txt = open(header).read()
    offs = {m.group(1).lower(): int(m.group(2), 16)
            for m in re.finditer(r"#define\s+PART_(\w+?)_OFF\s+(0x[0-9a-fA-F]+)", txt)}
    offs["nanoboot"] = offs.pop("main")
    end = int(re.search(r"#define\s+PART_END\s+(0x[0-9a-fA-F]+)", txt).group(1), 16)
    env_size = int(re.search(r"#define\s+BOARD_ENV_SIZE\s+(0x[0-9a-fA-F]+)", txt).group(1), 16)
    names = sorted(offs, key=offs.get)
    sizes = {n: (offs[names[i + 1]] if i + 1 < len(names) else end) - offs[n] for i, n in enumerate(names)}
    return offs, sizes, env_size


def env_blob(pairs, env_size):
    data = b"".join(p.encode() + b"\0" for p in pairs) + b"\0"
    data = data.ljust(env_size - 5, b"\0")
    return zlib.crc32(data).to_bytes(4, "little") + b"\x01" + data


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--board", required=True, help="board header with PART_*_OFF definitions")
    ap.add_argument("--size", type=size, required=True)
    ap.add_argument("-o", "--output", required=True)
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    ap.add_argument("--otp-key", help="burn the hash of this key into the (emulated) fuses")
    ap.add_argument("--otp-secure", action="store_true", help="burn the secure-boot-enforce fuse")
    ap.add_argument("--otp-rollback", type=int, default=0)
    ap.add_argument("--update", action="store_true", help="patch partitions in an existing image")
    ap.add_argument("parts", nargs="*", metavar="PART=FILE")
    a = ap.parse_args()

    offs, sizes, env_size = layout(a.board)
    if a.update:
        img = bytearray(open(a.output, "rb").read())
    else:
        img = bytearray(b"\xff" * a.size)

    def put(name, data):
        if name not in offs:
            sys.exit("mkflash: unknown partition '%s' (have: %s)" % (name, ", ".join(offs)))
        if len(data) > sizes[name]:
            sys.exit("mkflash: %s is %d bytes, partition holds %d" % (name, len(data), sizes[name]))
        if a.update:
            img[offs[name]:offs[name] + sizes[name]] = b"\xff" * sizes[name]
        img[offs[name]:offs[name] + len(data)] = data

    for spec in a.parts:
        name, _, path = spec.partition("=")
        put(name, open(path, "rb").read())
    if a.env:
        put("env", env_blob(a.env, env_size))
    if a.otp_key or a.otp_secure or a.otp_rollback:
        otp = bytearray(b"\xff" * 0x41)
        if a.otp_key:
            otp[0:32] = bytes(~b & 0xff for b in nbkey.key_hash(a.otp_key))
            otp[0x40] &= ~1 & 0xff
        if a.otp_secure:
            otp[0x40] &= ~2 & 0xff
        for i in range(a.otp_rollback):
            otp[0x20 + i // 8] &= ~(1 << (i % 8)) & 0xff
        put("otp", bytes(otp))
    open(a.output, "wb").write(img)


if __name__ == "__main__":
    main()
