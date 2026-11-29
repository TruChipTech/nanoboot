#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Create / inspect NanoBoot image containers (struct nbimg_hdr).

  nbimage.py create --type main     --load A --entry A [--key k.pem] -o out.img nanoboot.bin
  nbimage.py create --type firmware --load A --entry A [--key k.pem] -o sbi.img fw_dynamic.bin
  nbimage.py create --type falcon   --load A [--entry A] --dtb board.dtb --dtb-load A
                    [--rollback N] [--key k.pem] -o falcon.img Image
  nbimage.py info file.img
"""
import argparse, hashlib, os, struct, subprocess, sys, tempfile

MAGIC = 0x4d49424e
HDR_SIZE = 1024
TYPES = {"main": 1, "falcon": 2, "firmware": 3}
FMT = "<IIIIQQQIIII32s"   # 88 bytes, followed by sig[512]


def rsa_sign(key, data):
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data)
    try:
        return subprocess.run(["openssl", "dgst", "-sha256", "-sign", key, f.name],
                              check=True, capture_output=True).stdout
    finally:
        os.unlink(f.name)


def key_bytes(key):
    out = subprocess.run(["openssl", "rsa", "-in", key, "-noout", "-modulus"],
                         check=True, capture_output=True, text=True).stdout
    return (int(out.split("=")[1], 16).bit_length() + 7) // 8


def create(a):
    payload = open(a.payload, "rb").read()
    payload += b"\0" * (-len(payload) % 8)
    dtb = b""
    if a.dtb:
        dtb = open(a.dtb, "rb").read()
        dtb += b"\0" * (-len(dtb) % 8)
    elif a.type == "falcon":
        sys.exit("nbimage: falcon images need --dtb and --dtb-load")
    entry = a.entry if a.entry is not None else a.load
    siglen = key_bytes(a.key) if a.key else 0
    hdr = struct.pack(FMT, MAGIC, HDR_SIZE, TYPES[a.type], 1 if a.key else 0, a.load, entry,
                      a.dtb_load or 0, len(payload), len(dtb), a.rollback, siglen,
                      hashlib.sha256(payload + dtb).digest())
    sig = rsa_sign(a.key, hdr) if a.key else b""
    img = (hdr + sig).ljust(HDR_SIZE, b"\0") + payload + dtb
    open(a.output, "wb").write(img)


def info(a):
    d = open(a.file, "rb").read()
    (magic, hsz, typ, flags, load, entry, load2, size, size2, rb, siglen, sha) = struct.unpack_from(FMT, d)
    if magic != MAGIC:
        sys.exit("not a NanoBoot image")
    name = {v: k for k, v in TYPES.items()}.get(typ, "?")
    print("type      %s\nsigned    %s (%d bit)\nload      0x%x\nentry     0x%x" %
          (name, "yes" if flags & 1 else "no", siglen * 8, load, entry))
    print("payload   %d bytes\ndtb       %d bytes @ 0x%x\nrollback  %d" % (size, size2, load2, rb))
    ok = hashlib.sha256(d[hsz:hsz + size + size2]).digest() == sha
    print("sha256    %s (%s)" % (sha.hex(), "ok" if ok else "MISMATCH"))


def main():
    num = lambda s: int(s, 0)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("create")
    c.add_argument("--type", choices=TYPES, required=True)
    c.add_argument("--load", type=num, required=True)
    c.add_argument("--entry", type=num)
    c.add_argument("--dtb")
    c.add_argument("--dtb-load", type=num)
    c.add_argument("--rollback", type=num, default=0)
    c.add_argument("--key")
    c.add_argument("-o", "--output", required=True)
    c.add_argument("payload")
    i = sub.add_parser("info")
    i.add_argument("file")
    a = ap.parse_args()
    create(a) if a.cmd == "create" else info(a)


if __name__ == "__main__":
    main()
