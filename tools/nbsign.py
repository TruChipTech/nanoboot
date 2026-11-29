#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Sign the configurations of a FIT image (.itb) for NanoBoot verified boot.

  nbsign.py --key keys/prod.pem [--rollback N] [--conf NAME] image.itb

For every configuration a 'signature' node is added:

  /configurations/<conf>/signature { algo = "sha256,rsa2048"; key-name-hint; value; }

The RSA (PKCS#1 v1.5, SHA-256) signature covers the configuration name, its
rollback-index and, for each of kernel / fdt / ramdisk: image name, type,
compression, load address, entry address and the SHA-256 of the image data.
This is exactly what common/fit.c:fit_verify() recomputes on the target.

Needs: openssl, fdtput (device-tree-compiler).
"""
import argparse, hashlib, os, struct, subprocess, sys, tempfile

FDT_BEGIN_NODE, FDT_END_NODE, FDT_PROP, FDT_NOP, FDT_END = 1, 2, 3, 4, 9


def parse_fdt(blob):
    """Return the tree as nested dicts: {'props': {name: bytes}, 'nodes': {name: node}}."""
    magic, total, off_struct, off_strings = struct.unpack_from(">IIII", blob)
    if magic != 0xd00dfeed:
        sys.exit("nbsign: not a FIT/device tree blob")
    pos = off_struct
    root = None
    stack = []
    while True:
        (tag,) = struct.unpack_from(">I", blob, pos)
        pos += 4
        if tag == FDT_BEGIN_NODE:
            end = blob.index(b"\0", pos)
            name = blob[pos:end].decode()
            pos = (end + 4) & ~3
            node = {"props": {}, "nodes": {}}
            if stack:
                stack[-1]["nodes"][name] = node
            else:
                root = node
            stack.append(node)
        elif tag == FDT_END_NODE:
            stack.pop()
        elif tag == FDT_PROP:
            length, nameoff = struct.unpack_from(">II", blob, pos)
            pos += 8
            end = blob.index(b"\0", off_strings + nameoff)
            stack[-1]["props"][blob[off_strings + nameoff:end].decode()] = blob[pos:pos + length]
            pos = (pos + length + 3) & ~3
        elif tag == FDT_END:
            return root
        elif tag != FDT_NOP:
            sys.exit("nbsign: corrupt device tree")


def cstr(b):
    return b.rstrip(b"\0").decode() if b is not None else None


def addr(prop):
    if prop is None or len(prop) not in (4, 8):
        return 0xffffffffffffffff
    return int.from_bytes(prop, "big")


def conf_digest(fit, name, rollback):
    """Must stay byte-for-byte in sync with fit_verify() in common/fit.c."""
    conf = fit["nodes"]["configurations"]["nodes"][name]
    images = fit["nodes"]["images"]["nodes"]
    h = hashlib.sha256()
    h.update(b"NBFIT1\0" + name.encode() + b"\0" + struct.pack(">I", rollback))
    for role in ("kernel", "fdt", "ramdisk"):
        img_name = cstr(conf["props"].get(role))
        h.update(role.encode() + b"\0" + (b"\1" if img_name else b"\0"))
        if not img_name:
            continue
        if img_name not in images:
            sys.exit("nbsign: configuration '%s' references missing image '%s'" % (name, img_name))
        p = images[img_name]["props"]
        if "data" not in p:
            sys.exit("nbsign: image '%s' has no embedded data (do not use mkimage -E)" % img_name)
        h.update(img_name.encode() + b"\0")
        h.update((cstr(p.get("type")) or "").encode() + b"\0")
        h.update((cstr(p.get("compression")) or "").encode() + b"\0")
        h.update(struct.pack(">QQ", addr(p.get("load")), addr(p.get("entry"))))
        h.update(hashlib.sha256(p["data"]).digest())
    return h.digest()


def run(*args):
    r = subprocess.run(args, capture_output=True)
    if r.returncode:
        sys.exit("nbsign: %s failed: %s" % (args[0], r.stderr.decode().strip()))
    return r.stdout


def sign_digest(key, digest):
    """PKCS#1 v1.5 signature over an already computed SHA-256 digest."""
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(digest)
    try:
        return run("openssl", "pkeyutl", "-sign", "-inkey", key, "-in", f.name,
                   "-pkeyopt", "digest:sha256")
    finally:
        os.unlink(f.name)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--key", required=True, help="RSA private key (PEM)")
    ap.add_argument("--rollback", type=int, help="set rollback-index of the signed configurations")
    ap.add_argument("--conf", action="append", help="configuration to sign (default: all)")
    ap.add_argument("fit")
    a = ap.parse_args()

    fit = parse_fdt(open(a.fit, "rb").read())
    confs = a.conf or list(fit["nodes"]["configurations"]["nodes"])
    hint = os.path.splitext(os.path.basename(a.key))[0]
    for name in confs:
        node = "/configurations/" + name
        if a.rollback is not None:
            run("fdtput", "-t", "u", a.fit, node, "rollback-index", str(a.rollback))
            rollback = a.rollback
        else:
            rb = fit["nodes"]["configurations"]["nodes"][name]["props"].get("rollback-index")
            rollback = int.from_bytes(rb, "big") if rb else 0
        sig = sign_digest(a.key, conf_digest(fit, name, rollback))
        run("fdtput", "-c", a.fit, node + "/signature")
        run("fdtput", "-t", "s", a.fit, node + "/signature", "algo", "sha256,rsa%d" % (len(sig) * 8))
        run("fdtput", "-t", "s", a.fit, node + "/signature", "key-name-hint", hint)
        run("fdtput", "-t", "bx", a.fit, node + "/signature", "value", *["%02x" % b for b in sig])
        print("signed %s (rsa%d, rollback-index %d)" % (node, len(sig) * 8, rollback))


if __name__ == "__main__":
    main()
