#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build (and optionally sign) a FIT image for NanoBoot.

  mkfit.py --arch arm64 --kernel Image --load 0x40200000 \\
           [--dtb board.dtb[:compatible] ...] [--ramdisk initrd.img] \\
           [--key keys/prod.pem] [--rollback N] -o image.itb

One configuration is generated per --dtb (conf-1, conf-2, ...); the optional
":compatible" suffix lets NanoBoot pick the configuration that matches the
board it runs on (CONFIG_FIT_BEST_MATCH), so one image serves several hardware
revisions. Without --dtb the device tree handed over by the previous boot
stage is used.

The kernel must be uncompressed (arm64/riscv "Image") or self-extracting
(arm "zImage"). Needs: mkimage (u-boot-tools), and for signing openssl + fdtput.
"""
import argparse, gzip, os, subprocess, sys, tempfile

ARCH = {"arm": "arm", "arm64": "arm64", "riscv64": "riscv", "riscv": "riscv"}


def main():
    num = lambda s: int(s, 0)
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arch", required=True, choices=ARCH)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--load", type=num, required=True, help="kernel load address")
    ap.add_argument("--entry", type=num, help="kernel entry point (default: load address)")
    ap.add_argument("--gzip", action="store_true", help="store the kernel gzip compressed (CONFIG_GZIP)")
    ap.add_argument("--dtb", action="append", default=[], metavar="FILE[:COMPATIBLE]")
    ap.add_argument("--ramdisk")
    ap.add_argument("--ramdisk-load", type=num, help="copy the ramdisk here (default: use in place)")
    ap.add_argument("--description", default="NanoBoot FIT image")
    ap.add_argument("--key", help="sign with this RSA private key")
    ap.add_argument("--rollback", type=int, help="rollback-index (anti-rollback version)")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args()

    arch = ARCH[a.arch]
    entry = a.entry if a.entry is not None else a.load
    kernel, tmp_kernel = os.path.abspath(a.kernel), None
    if a.gzip:
        with tempfile.NamedTemporaryFile(suffix=".gz", delete=False) as f:
            f.write(gzip.compress(open(kernel, "rb").read(), 9, mtime=0))
        kernel = tmp_kernel = f.name
    hash_node = '\t\t\thash-1 { algo = "sha256"; };\n'
    its = ['/dts-v1/;\n/ {\n\tdescription = "%s";\n\t#address-cells = <2>;\n\timages {\n' % a.description]
    its.append('\t\tkernel {\n\t\t\tdescription = "kernel";\n\t\t\tdata = /incbin/("%s");\n'
               '\t\t\ttype = "kernel";\n\t\t\tarch = "%s";\n\t\t\tos = "linux";\n\t\t\tcompression = "%s";\n'
               '\t\t\tload = <0x%x 0x%x>;\n\t\t\tentry = <0x%x 0x%x>;\n%s\t\t};\n'
               % (kernel, arch, "gzip" if a.gzip else "none", a.load >> 32, a.load & 0xffffffff,
                  entry >> 32, entry & 0xffffffff, hash_node))
    dtbs = [d.split(":", 1) + [None] for d in a.dtb]
    for i, d in enumerate(dtbs, 1):
        its.append('\t\tfdt-%d {\n\t\t\tdescription = "device tree";\n\t\t\tdata = /incbin/("%s");\n'
                   '\t\t\ttype = "flat_dt";\n\t\t\tarch = "%s";\n\t\t\tcompression = "none";\n%s\t\t};\n'
                   % (i, os.path.abspath(d[0]), arch, hash_node))
    if a.ramdisk:
        load = ""
        if a.ramdisk_load is not None:
            load = "\t\t\tload = <0x%x 0x%x>;\n" % (a.ramdisk_load >> 32, a.ramdisk_load & 0xffffffff)
        its.append('\t\tramdisk {\n\t\t\tdescription = "ramdisk";\n\t\t\tdata = /incbin/("%s");\n'
                   '\t\t\ttype = "ramdisk";\n\t\t\tarch = "%s";\n\t\t\tos = "linux";\n'
                   '\t\t\tcompression = "none";\n%s%s\t\t};\n'
                   % (os.path.abspath(a.ramdisk), arch, load, hash_node))
    its.append('\t};\n\tconfigurations {\n\t\tdefault = "conf-1";\n')
    for i, d in enumerate(dtbs or [None], 1):
        its.append('\t\tconf-%d {\n\t\t\tdescription = "configuration %d";\n\t\t\tkernel = "kernel";\n' % (i, i))
        if d:
            its.append('\t\t\tfdt = "fdt-%d";\n' % i)
            if d[1]:
                its.append('\t\t\tcompatible = "%s";\n' % d[1])
        if a.ramdisk:
            its.append('\t\t\tramdisk = "ramdisk";\n')
        its.append('\t\t};\n')
    its.append('\t};\n};\n')

    with tempfile.NamedTemporaryFile("w", suffix=".its", delete=False) as f:
        f.write("".join(its))
    try:
        r = subprocess.run(["mkimage", "-f", f.name, a.output], capture_output=True, text=True)
        if r.returncode:
            sys.exit("mkfit: mkimage failed:\n" + r.stdout + r.stderr)
    finally:
        os.unlink(f.name)
        if tmp_kernel:
            os.unlink(tmp_kernel)
    tools = os.path.dirname(os.path.abspath(__file__))
    if a.key:
        cmd = [sys.executable, os.path.join(tools, "nbsign.py"), "--key", a.key]
        if a.rollback is not None:
            cmd += ["--rollback", str(a.rollback)]
        subprocess.run(cmd + [a.output], check=True, stdout=subprocess.DEVNULL)
    elif a.rollback is not None:
        for i in range(1, len(dtbs or [None]) + 1):
            subprocess.run(["fdtput", "-t", "u", a.output, "/configurations/conf-%d" % i,
                            "rollback-index", str(a.rollback)], check=True)


if __name__ == "__main__":
    main()
