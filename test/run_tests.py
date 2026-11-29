#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""NanoBoot functional test-suite: builds the bootloader and runs it in QEMU.

  test/run_tests.py                       all architectures, all tests
  test/run_tests.py --arch riscv64        one architecture (arm, arm64, riscv64)
  test/run_tests.py -k falcon -v          tests whose name contains 'falcon', show console
  test/run_tests.py --list

Everything is generated under build/test/ (override with --out). The serial
console transcript of every test is kept in build/test/logs/<arch>-<test>.log.

Needs: the cross compilers, qemu-system-{arm,aarch64,riscv64}, mkimage, dtc/fdtput,
openssl, mtools, dosfstools, e2fsprogs, gdisk (sgdisk), util-linux (sfdisk).
"""
import argparse, os, re, shutil, socket, subprocess, sys, tempfile, time, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import ymodem_send

ARCHS = {
    "arm64": dict(qemu="qemu-system-aarch64", cpu="cortex-a53", flash="64M", ram=0x40000000,
                  payload=0x40200000, compat="linux,dummy-virt", el="EL1", el_virt="EL2", extra=[]),
    "arm": dict(qemu="qemu-system-arm", cpu="cortex-a15", flash="64M", ram=0x40000000,
                payload=0x42000000, compat="linux,dummy-virt", el="SVC", el_virt="HYP", extra=[]),
    "riscv64": dict(qemu="qemu-system-riscv64", cpu=None, flash="32M", ram=0x80000000,
                    payload=0x80200000, compat="riscv-virtio", el="S-mode", el_virt=None,
                    extra=["-bios", "none"]),
}
OPENSBI = "/usr/share/qemu/opensbi-riscv64-generic-fw_dynamic.bin"
WDT = ["-device", "i6300esb", "-action", "watchdog=reset"]
TESTS = []
VERBOSE = False


class TestFail(Exception):
    pass


class Skip(Exception):
    pass


def sh(*cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    if r.returncode:
        raise TestFail("command failed: %s\n%s%s" % (" ".join(map(str, cmd)), r.stdout, r.stderr))
    return r.stdout


def test(fn):
    TESTS.append(fn)
    return fn


# --------------------------------------------------------------------- QEMU
class Qemu:
    def __init__(self, ctx, flash, extra=(), machine="", smp=1, mem="512M"):
        a = ctx.a
        self.sock_path = os.path.join(ctx.tmp, "serial-%d.sock" % time.time_ns())
        cmd = [a["qemu"], "-M", "virt" + machine, "-m", mem, "-smp", str(smp), "-display", "none",
               "-monitor", "none", "-chardev", "socket,id=ser,path=%s,server=on,wait=on" % self.sock_path,
               "-serial", "chardev:ser", "-drive", "if=pflash,unit=0,format=raw,file=%s" % flash]
        if a["cpu"]:
            cmd += ["-cpu", a["cpu"]]
        cmd += a["extra"] + list(extra)
        self.cmdline = " ".join(cmd)
        self.proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT)
        self.sock = socket.socket(socket.AF_UNIX)
        for _ in range(100):
            try:
                self.sock.connect(self.sock_path)
                break
            except OSError:
                if self.proc.poll() is not None:
                    raise TestFail("QEMU did not start: %s\n%s" % (self.cmdline, self.proc.stdout.read().decode()))
                time.sleep(0.05)
        else:
            raise TestFail("cannot connect to the QEMU serial socket")
        self.sock.setblocking(False)
        self.buf = b""      # not yet consumed by expect()
        self.log = ctx.log
        self.log.write(("\n$ %s\n" % self.cmdline).encode())
        ctx.qemus.append(self)

    def _pump(self, timeout):
        import select
        r, _, _ = select.select([self.sock], [], [], timeout)
        if not r:
            return False
        try:
            d = self.sock.recv(65536)
        except (BlockingIOError, ConnectionResetError):
            return False
        if not d:
            time.sleep(0.02)
            return False
        self.buf += d
        self.log.write(d)
        self.log.flush()
        if VERBOSE:
            sys.stdout.write(d.decode("latin1"))
            sys.stdout.flush()
        return True

    def expect(self, pattern, timeout=20):
        """Wait for a regex on the console; returns the match and consumes up to it."""
        rx = re.compile(pattern.encode() if isinstance(pattern, str) else pattern, re.S)
        end = time.time() + timeout
        while True:
            m = rx.search(self.buf)
            if m:
                self.before = self.buf[:m.start()].decode("latin1")
                self.buf = self.buf[m.end():]
                return m
            left = end - time.time()
            if left <= 0 or (self.proc.poll() is not None and not self._pump(0.2)):
                why = "timeout" if left <= 0 else "QEMU exited (%s)" % self.proc.stdout.read().decode().strip()
                raise TestFail("%s waiting for /%s/\n--- console tail ---\n%s" %
                               (why, pattern, self.buf[-1500:].decode("latin1")))
            self._pump(min(left, 0.2))

    def expect_not_before(self, bad, pattern, timeout=20):
        """Like expect(), and fail if @bad shows up before @pattern."""
        self.expect(pattern, timeout)
        if re.search(bad, self.before, re.S):
            raise TestFail("unexpected /%s/ before /%s/:\n%s" % (bad, pattern, self.before[-1500:]))

    def send(self, data):
        if isinstance(data, str):
            data = data.encode()
        import select
        while data:
            _, w, _ = select.select([], [self.sock], [], 5)
            if not w:
                raise TestFail("serial console does not accept input (guest not reading)")
            data = data[self.sock.send(data):]

    def cmd(self, line, timeout=20):
        """Run a shell command, return its output."""
        self.send(line + "\r")
        self.expect(r"nanoboot> ", timeout)
        return self.before

    def to_shell(self):
        self.expect(r"Hit any key to stop autoboot")
        self.send(" ")
        self.expect(r"nanoboot> ")

    def hold_key(self, key, pattern, timeout=20):
        """Keep a key 'pressed' (auto-repeat) until @pattern appears, like a human holding it at reset."""
        rx = re.compile(pattern.encode(), re.S)
        end = time.time() + timeout
        while not rx.search(self.buf):
            if time.time() > end:
                raise TestFail("timeout holding '%s' for /%s/\n%s" % (key, pattern, self.buf[-1500:].decode("latin1")))
            self.send(key)
            self._pump(0.005)
        self.expect(pattern, 1)

    def wait_exit(self, timeout=10):
        end = time.time() + timeout
        while self.proc.poll() is None:
            if time.time() > end:
                raise TestFail("QEMU did not power off")
            self._pump(0.1)

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
        self.proc.wait()
        self.sock.close()
        if os.path.exists(self.sock_path):
            os.unlink(self.sock_path)


# ------------------------------------------------------------------ context
class Ctx:
    """Per-architecture build products and helpers to assemble test images."""
    built = {}

    def __init__(self, arch, out):
        self.arch, self.a, self.out = arch, ARCHS[arch], out
        self.dir = os.path.join(out, arch)
        self.tmp = tempfile.mkdtemp(prefix="nbtest-")
        os.makedirs(self.dir, exist_ok=True)
        self.qemus = []
        self.key = os.path.join(ROOT, "keys", "dev.pem")
        self.key_other = self.genkey("other", 2048)
        self.key4096 = self.genkey("test4096", 4096)

    def genkey(self, name, bits):
        path = os.path.join(self.out, "keys", name + ".pem")
        if not os.path.exists(path):
            os.makedirs(os.path.dirname(path), exist_ok=True)
            sh("openssl", "genrsa", "-out", path, bits)
        return path

    def build(self, flavour, name=None, cfg=()):
        """Build configs/qemu_<arch>_<flavour>_defconfig plus overrides; returns the build dir."""
        name = name or flavour
        o = os.path.join(self.out, "build", "%s-%s" % (self.arch, name))
        if o in Ctx.built:
            return o
        os.makedirs(o, exist_ok=True)
        base = open(os.path.join(ROOT, "configs", "qemu_%s_%s_defconfig" % (self.arch, flavour))).read()
        frag = os.path.join(o, "test_defconfig")
        open(frag, "w").write(base + "\n".join(cfg) + "\n")
        env = dict(os.environ, KCONFIG_CONFIG=os.path.join(o, ".config"))
        sh(sys.executable, os.path.join(ROOT, "scripts/kconfig/defconfig.py"), "--kconfig", "Kconfig", frag,
           cwd=ROOT, env=env)
        sh("make", "-C", ROOT, "O=" + o, "-j%d" % (os.cpu_count() or 2), "all", "payload")
        Ctx.built[o] = True
        return o

    def payload(self, tag, behaviour="ok", build=None):
        build = build or self.build("dev")
        d = bytearray(open(os.path.join(build, "payload.bin"), "rb").read())
        i = d.index(b"NBPAYCF\0")
        d[i + 8:i + 24] = tag.encode().ljust(16, b"\0")
        d[i + 24:i + 32] = behaviour.encode().ljust(8, b"\0")
        path = os.path.join(self.dir, "payload-%s-%s.bin" % (tag, behaviour))
        open(path, "wb").write(d)
        return path

    def fit(self, tag, behaviour="ok", key="dev", rollback=None, dtbs=(), ramdisk=None, name=None, gz=False):
        path = os.path.join(self.dir, (name or "fit-%s-%s-%s" % (tag, behaviour, key)) + ".itb")
        cmd = [sys.executable, os.path.join(ROOT, "tools/mkfit.py"), "--arch", self.arch,
               "--kernel", self.payload(tag, behaviour), "--load", hex(self.a["payload"]), "-o", path]
        for d in dtbs:
            cmd += ["--dtb", d]
        if ramdisk:
            cmd += ["--ramdisk", ramdisk]
        if gz:
            cmd += ["--gzip"]
        if key:
            cmd += ["--key", {"dev": self.key, "other": self.key_other, "4096": self.key4096}[key]]
        if rollback is not None:
            cmd += ["--rollback", rollback]
        sh(*cmd)
        return path

    def sbi(self, key):
        path = os.path.join(self.dir, "sbi-%s.img" % os.path.basename(key or "unsigned"))
        cmd = [sys.executable, os.path.join(ROOT, "tools/nbimage.py"), "create", "--type", "firmware",
               "--load", hex(self.a["ram"]), "-o", path, OPENSBI]
        sh(*(cmd + (["--key", key] if key else [])))
        return path

    def flash(self, name, build, parts=None, env=(), key=None, **otp):
        """Assemble a boot flash image; SPL + main stage (+ OpenSBI on RISC-V) are always included."""
        path = os.path.join(self.dir, "flash-%s.img" % name)
        key = key or self.key
        parts = dict(parts or {})
        parts.setdefault("spl", os.path.join(build, "spl.bin"))
        parts.setdefault("nanoboot", os.path.join(build, "nanoboot.img"))
        if self.arch == "riscv64":
            parts.setdefault("sbi", self.sbi(key))
        cmd = [sys.executable, os.path.join(ROOT, "tools/mkflash.py"), "--board",
               os.path.join(ROOT, "board/qemu-virt/board.h"), "--size", self.a["flash"], "-o", path]
        for e in env:
            cmd += ["--env", e]
        if otp.get("otp_key"):
            cmd += ["--otp-key", otp["otp_key"]]
        if otp.get("otp_secure"):
            cmd += ["--otp-secure"]
        if otp.get("otp_rollback"):
            cmd += ["--otp-rollback", otp["otp_rollback"]]
        sh(*(cmd + ["%s=%s" % kv for kv in parts.items() if kv[1]]))
        return path

    def dumpdtb(self, name, model):
        """The device tree QEMU generates for this machine, tagged with a recognisable model."""
        raw = os.path.join(self.dir, name + ".raw.dtb")
        path = os.path.join(self.dir, name + ".dtb")
        a = self.a
        cmd = [a["qemu"], "-M", "virt,dumpdtb=" + raw, "-m", "512M", "-display", "none"]
        subprocess.run(cmd + (["-cpu", a["cpu"]] if a["cpu"] else []) + a["extra"], capture_output=True)
        sh("dtc", "-I", "dtb", "-O", "dtb", "-o", path, raw)
        sh("fdtput", "-t", "s", path, "/", "model", model)
        return path

    def run(self, flash, **kw):
        return Qemu(self, flash, **kw)

    def cleanup(self):
        for q in self.qemus:
            q.close()
        self.qemus = []


def blob(ctx, name, size, seed):
    """Deterministic pseudo-random file."""
    path = os.path.join(ctx.dir, name)
    data = bytearray()
    x = seed
    while len(data) < size:
        x = (x * 1103515245 + 12345) & 0xffffffff
        data += x.to_bytes(4, "little")
    open(path, "wb").write(data[:size])
    return path, zlib.crc32(data[:size])


def check_payload(q, ctx, tag, slot=None, el=None, timeout=30):
    """Wait for the test kernel to report in and validate the hand-off protocol."""
    m = q.expect(r"PAYLOAD\[%s\]: running in (\S+), args (\w+) (\w+) (\w+)" % tag, timeout)
    mode, a0, a1, a2 = m.group(1).decode(), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)
    want = el or ctx.a["el"]
    if mode != want:
        raise TestFail("kernel entered in %s, expected %s" % (mode, want))
    if ctx.arch == "arm" and (a0 != 0 or a1 != 0xffffffff):
        raise TestFail("ARM boot protocol violated: r0=%x r1=%x" % (a0, a1))
    if ctx.arch == "riscv64":
        q.expect(r"PAYLOAD: SBI spec version [1-9]", 5)
    q.expect(r"PAYLOAD: fdt ok", 5)
    m = q.expect(r"PAYLOAD: bootargs '([^']*)'", 5)
    if slot and ("nanoboot.slot=" + slot) not in m.group(1).decode():
        raise TestFail("bootargs do not name slot %s: %s" % (slot, m.group(1).decode()))
    return m.group(1).decode()


# ==================================================================== tests
@test
def size_budget(ctx):
    """SPL and main stage stay inside the size budget (dev < 128 KiB, prod < 64 KiB)."""
    for flavour, limit in (("dev", 128 * 1024), ("prod", 64 * 1024)):
        b = ctx.build(flavour)
        spl, main = (os.path.getsize(os.path.join(b, f)) for f in ("spl.bin", "nanoboot.bin"))
        print("      %s: spl %d bytes, main %d bytes" % (flavour, spl, main))
        if spl > 16 * 1024 or main > limit:
            raise TestFail("%s build too large: spl %d, main %d" % (flavour, spl, main))


@test
def shell_basics(ctx):
    """Dev shell: help, md/mw, environment persistence across reset, flash table, OTP view."""
    b = ctx.build("dev")
    q = ctx.run(ctx.flash("shell", b))
    q.expect(r"NanoBoot SPL .*\(%s" % ctx.arch)
    q.expect(r"NanoBoot 1\.\d+\.\d+ \(%s" % ctx.arch)
    q.to_shell()
    out = q.cmd("help")
    for c in ("md", "mw", "boot", "reset", "printenv"):
        if not re.search(r"^\s+%s\s" % c, out, re.M):
            raise TestFail("command '%s' missing from help" % c)
    addr = ctx.a["ram"] + 0x1000000
    q.cmd("mw %x deadbeef 4" % addr)
    out = q.cmd("md %x 4" % addr)
    if out.count("deadbeef") != 4:
        raise TestFail("md/mw mismatch: " + out)
    if "slot_a" not in q.cmd("flash info"):
        raise TestFail("flash partition table missing")
    if "not programmed" not in q.cmd("otp"):
        raise TestFail("OTP should be blank")
    q.cmd("setenv testvar hello world")
    q.cmd("saveenv")
    q.cmd("setenv testvar2 second")
    q.cmd("saveenv")
    q.send("reset\r")
    q.to_shell()
    out = q.cmd("printenv")
    if "testvar=hello world" not in out or "testvar2=second" not in out:
        raise TestFail("environment did not survive reset: " + out)
    q.cmd("setenv testvar")
    if "not set" not in q.cmd("printenv testvar"):
        raise TestFail("variable was not deleted")
    q.send("poweroff\r")
    q.wait_exit()


@test
def fit_boot_flash(ctx):
    """Signed FIT in flash slot A boots; kernel gets the firmware device tree with patched bootargs."""
    b = ctx.build("dev")
    q = ctx.run(ctx.flash("fit", b, {"slot_a": ctx.fit("A")}))
    q.expect(r"FIT configuration signature OK")
    args = check_payload(q, ctx, "A", slot="a")
    if "console=" not in args:
        raise TestFail("default bootargs missing: " + args)
    q.expect(r"PAYLOAD\[A\]: boot confirmed")
    q.wait_exit()


@test
def fit_dtb_ramdisk_config_select(ctx):
    """FIT with two device trees and a ramdisk: configuration chosen by board compatible."""
    b = ctx.build("dev")
    good = ctx.dumpdtb("good", "fit-dtb-good")
    wrong = ctx.dumpdtb("wrong", "fit-dtb-WRONG")
    rd, crc = blob(ctx, "ramdisk.bin", 300000, 7)
    fit = ctx.fit("CFG", dtbs=[wrong + ":acme,other-board", good + ":" + ctx.a["compat"]], ramdisk=rd,
                  name="fit-multiconf")
    q = ctx.run(ctx.flash("multiconf", b, {"slot_a": fit}))
    q.expect(r"FIT: configuration 'conf-2'")
    q.expect(r"PAYLOAD\[CFG\]: running in %s" % re.escape(ctx.a["el"]))
    q.expect(r"PAYLOAD: fdt ok, \d+ bytes, model 'fit-dtb-good'")
    q.expect(r"PAYLOAD: bootargs '[^']*nanoboot.slot=a'")
    q.expect(r"PAYLOAD: initrd 300000 bytes crc32 %08x" % crc)
    q.wait_exit()
    # board_rev in the environment overrides the automatic match
    q3 = ctx.run(ctx.flash("multiconf-rev", b, {"slot_a": fit}, env=["board_rev=acme,other-board"]))
    q3.expect(r"FIT: configuration 'conf-1'")
    q3.expect(r"model 'fit-dtb-WRONG'")
    q3.wait_exit()


@test
def fit_gzip_kernel(ctx):
    """gzip compressed kernel in a FIT is unpacked to its load address; a damaged stream is refused."""
    b = ctx.build("dev")
    fit = ctx.fit("GZ", gz=True, name="fit-gzip")
    q = ctx.run(ctx.flash("gzip", b, {"slot_a": fit}))
    q.expect(r"kernel 'kernel' \(\d+ bytes, gzip\)")
    q.expect(r"FIT configuration signature OK")
    q.expect(r"Kernel: unpacked to %d bytes" % os.path.getsize(ctx.payload("GZ")))
    check_payload(q, ctx, "GZ", slot="a")
    q.wait_exit()
    # valid hashes and signature over a broken deflate stream: must fail cleanly and fall back
    import gzip as gz
    broken = os.path.join(ctx.dir, "broken.gz.bin")
    data = bytearray(gz.compress(open(ctx.payload("GZBAD"), "rb").read(), 9, mtime=0))
    data[len(data) // 2] ^= 0x55
    open(broken, "wb").write(data)
    its = os.path.join(ctx.tmp, "broken.its")
    open(its, "w").write('''/dts-v1/;
/ { description = "broken gzip"; #address-cells = <2>;
  images { kernel { description = "k"; data = /incbin/("%s"); type = "kernel"; arch = "%s"; os = "linux";
           compression = "gzip"; load = <0 0x%x>; entry = <0 0x%x>; hash-1 { algo = "sha256"; }; }; };
  configurations { default = "conf-1"; conf-1 { description = "c"; kernel = "kernel"; }; }; };
''' % (broken, {"riscv64": "riscv"}.get(ctx.arch, ctx.arch), ctx.a["payload"], ctx.a["payload"]))
    bad = os.path.join(ctx.dir, "fit-gzip-broken.itb")
    sh("mkimage", "-f", its, bad)
    sh(sys.executable, os.path.join(ROOT, "tools/nbsign.py"), "--key", ctx.key, bad)
    q = ctx.run(ctx.flash("gzip-bad", b, {"slot_a": bad, "slot_b": ctx.fit("B")}))
    q.expect(r"FIT configuration signature OK")
    q.expect(r"ERROR: kernel decompression failed")
    q.expect(r"Boot: slot a is not bootable")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()


def make_disks(ctx):
    """GPT disk (FAT32 + ext4 file systems) and an MBR SD card (FAT16 with a long name + raw FIT)."""
    disk = os.path.join(ctx.dir, "disk.img")
    sd = os.path.join(ctx.dir, "sd.img")
    fit_fat, fit_ext = ctx.fit("FAT"), ctx.fit("EXT4")
    fit_sdfs, fit_raw = ctx.fit("SDFAT16"), ctx.fit("SDRAW")
    big, crc = blob(ctx, "big.bin", 5 * 1024 * 1024 + 123, 99)

    p1, p2 = os.path.join(ctx.tmp, "p1.img"), os.path.join(ctx.tmp, "p2.img")
    for f in (disk, sd):
        if os.path.exists(f):
            os.unlink(f)
    sh("truncate", "-s", "40M", p1)
    sh("mkfs.vfat", "-F", "32", p1)
    sh("mmd", "-i", p1, "::/boot")
    sh("mcopy", "-i", p1, fit_fat, "::/boot/a.itb")
    sh("mcopy", "-i", p1, big, "::/boot/big.bin")
    tree = os.path.join(ctx.tmp, "ext")
    os.makedirs(os.path.join(tree, "boot", "deep", "dir"), exist_ok=True)
    shutil.copy(fit_ext, os.path.join(tree, "boot", "b.itb"))
    shutil.copy(big, os.path.join(tree, "boot", "deep", "dir", "big.bin"))
    for i in range(40):  # make the directory span several blocks
        open(os.path.join(tree, "boot", "filler-with-a-rather-long-name-%03d.txt" % i), "w").write("x" * i)
    sh("truncate", "-s", "32M", p2)
    sh("mke2fs", "-q", "-t", "ext4", "-b", "1024", "-d", tree, p2)
    sh("truncate", "-s", "80M", disk)
    sh("sgdisk", "-n", "1:2048:+40M", "-n", "2:83968:+32M", disk)
    sh("dd", "if=" + p1, "of=" + disk, "bs=512", "seek=2048", "conv=notrunc")
    sh("dd", "if=" + p2, "of=" + disk, "bs=512", "seek=83968", "conv=notrunc")

    p3 = os.path.join(ctx.tmp, "p3.img")
    sh("truncate", "-s", "16M", p3)
    sh("mkfs.vfat", "-F", "16", p3)
    sh("mcopy", "-i", p3, fit_sdfs, "::/Kernel Image With Long Name.itb")
    sh("truncate", "-s", "64M", sd)
    subprocess.run(["sfdisk", "-q", sd], input="2048,32768,6\n34816,16384,da\n", text=True, check=True,
                   capture_output=True)
    sh("dd", "if=" + p3, "of=" + sd, "bs=512", "seek=2048", "conv=notrunc")
    sh("dd", "if=" + fit_raw, "of=" + sd, "bs=512", "seek=34816", "conv=notrunc")
    return disk, sd, crc


def disk_args(disk, sd):
    return ["-drive", "if=none,id=nbdisk,format=raw,file=" + disk, "-device", "virtio-blk-device,drive=nbdisk",
            "-device", "sdhci-pci", "-drive", "if=none,id=nbsd,format=raw,file=" + sd,
            "-device", "sd-card,drive=nbsd"]


@test
def storage_filesystems(ctx):
    """virtio-blk + GPT + FAT32/ext4, SD card over SDHCI + MBR + FAT16 (long names) and raw partitions."""
    b = ctx.build("dev")
    disk, sd, crc = make_disks(ctx)
    flash = ctx.flash("storage", b, env=["boot_a=virtio0:1:/boot/a.itb", "boot_b=virtio0:2:/boot/b.itb",
                                         "boot_recovery=mmc0:2"])
    q = ctx.run(flash, extra=disk_args(disk, sd))
    q.to_shell()
    out = q.cmd("blk")
    for want in ("virtio0: 80 MiB", "virtio0:1", "virtio0:2", "mmc0: 64 MiB", "mmc0:1", "mmc0:2"):
        if want not in out:
            raise TestFail("blk listing lacks '%s':\n%s" % (want, out))
    if "a.itb" not in q.cmd("ls virtio0:1 /boot"):
        raise TestFail("FAT32 directory listing failed")
    out = q.cmd("ls virtio0:2 /boot")
    if "b.itb" not in out or "filler-with-a-rather-long-name-039.txt" not in out:
        raise TestFail("ext4 directory listing failed:\n" + out)
    if "Kernel Image With Long Name.itb" not in q.cmd("ls mmc0:1"):
        raise TestFail("FAT16 long file name listing failed")
    # multi-megabyte files read back bit-exact from both file systems (crc via md is slow: use FIT-less check)
    for src in ("virtio0:1:/boot/big.bin", "virtio0:2:/boot/deep/dir/big.bin"):
        if "5243003 bytes loaded" not in q.cmd("load " + src, 60):
            raise TestFail("loading %s failed" % src)
        out = q.cmd("md %x 2" % (ctx.a["ram"] + 0x06000000 + 5243000 - 8))
        _, data = blob(ctx, "big.bin", 5 * 1024 * 1024 + 123, 99)
        want = open(os.path.join(ctx.dir, "big.bin"), "rb").read()[5243000 - 8:5243000]
        words = "%08x %08x" % (int.from_bytes(want[:4], "little"), int.from_bytes(want[4:], "little"))
        if words not in out:
            raise TestFail("%s: data mismatch (%s not in %s)" % (src, words, out))
    q.send("boot a\r")
    check_payload(q, ctx, "FAT", slot="a")
    q.wait_exit()
    for slot, tag in (("b", "EXT4"), ("recovery", "SDRAW")):
        q = ctx.run(flash, extra=disk_args(disk, sd))
        q.to_shell()
        q.send("boot %s\r" % slot)
        check_payload(q, ctx, tag, slot=slot)
        q.wait_exit()
    q = ctx.run(flash, extra=disk_args(disk, sd) + ["-global", "virtio-mmio.force-legacy=false"])
    q.to_shell()
    q.send('boot "mmc0:1:/kernel image with long name.itb"\r')   # FAT is case-insensitive
    check_payload(q, ctx, "SDFAT16", slot="manual")
    q.wait_exit()
    q = ctx.run(flash, extra=disk_args(disk, sd) + ["-global", "virtio-mmio.force-legacy=false"])
    q.to_shell()
    q.send("boot b\r")                                         # modern (v2) virtio-mmio transport
    check_payload(q, ctx, "EXT4", slot="b")
    q.wait_exit()


@test
def network_boot(ctx):
    """DHCP + TFTP download over virtio-net, then boot the downloaded FIT."""
    b = ctx.build("dev")
    tftp = os.path.join(ctx.tmp, "tftp")
    os.makedirs(tftp, exist_ok=True)
    shutil.copy(ctx.fit("NET"), os.path.join(tftp, "net.itb"))
    big, _ = blob(ctx, "netbig.bin", 3 * 1024 * 1024 + 77, 5)
    shutil.copy(big, os.path.join(tftp, "big.bin"))
    q = ctx.run(ctx.flash("net", b), extra=["-netdev", "user,id=n0,tftp=%s,bootfile=net.itb" % tftp,
                                           "-device", "virtio-net-device,netdev=n0"])
    q.to_shell()
    if "DHCP: ip 10.0.2.15, server 10.0.2.2, bootfile net.itb" not in q.cmd("dhcp"):
        raise TestFail("DHCP failed")
    if "3145805 bytes loaded" not in q.cmd("tftp big.bin", 60):
        raise TestFail("TFTP download of a 3 MiB file failed")
    want = open(big, "rb").read()[3145800 - 8:3145800]
    out = q.cmd("md %x 2" % (ctx.a["ram"] + 0x06000000 + 3145800 - 8))
    if "%08x %08x" % (int.from_bytes(want[:4], "little"), int.from_bytes(want[4:], "little")) not in out:
        raise TestFail("TFTP data mismatch")
    if "No such file" not in q.cmd("tftp nonexistent.bin") and "ERROR" not in q.before:
        raise TestFail("TFTP error not reported")
    if "bytes loaded" not in q.cmd("tftp"):   # uses the DHCP bootfile
        raise TestFail("TFTP of the DHCP boot file failed")
    if "kernel=kernel" not in q.cmd("fitinfo"):
        raise TestFail("fitinfo failed")
    q.send("bootfit\r")
    check_payload(q, ctx, "NET", slot="manual")
    q.wait_exit()


@test
def verify_warn_mode(ctx):
    """Development policy: bad signatures only warn, but corrupted data never boots."""
    b = ctx.build("dev")
    q = ctx.run(ctx.flash("warn-unsigned", b, {"slot_a": ctx.fit("UNSIGNED", key=None)}))
    q.expect(r"WARNING: FIT configuration: missing or invalid signature \(not enforced\)")
    check_payload(q, ctx, "UNSIGNED")
    q.wait_exit()
    q = ctx.run(ctx.flash("warn-otherkey", b, {"slot_a": ctx.fit("OTHERKEY", key="other")}))
    q.expect(r"WARNING: FIT configuration: missing or invalid signature")
    check_payload(q, ctx, "OTHERKEY")
    q.wait_exit()
    # flip one bit inside the kernel image: the hash check must catch it and slot B takes over
    bad = bytearray(open(ctx.fit("CORRUPT"), "rb").read())
    bad[bad.index(b"PAYLOAD[") + 3] ^= 0x01
    badpath = os.path.join(ctx.dir, "fit-corrupt.itb")
    open(badpath, "wb").write(bad)
    q = ctx.run(ctx.flash("warn-corrupt", b, {"slot_a": badpath, "slot_b": ctx.fit("B")}))
    q.expect(r"FIT: image 'kernel' sha256 mismatch")
    q.expect(r"Boot: slot a is not bootable")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()


@test
def verify_enforced(ctx):
    """Production policy: unsigned, wrongly signed and tampered images are refused; fallback works."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    q = ctx.run(ctx.flash("enf", b, {"slot_a": ctx.fit("UNSIGNED", key=None),
                                     "slot_b": ctx.fit("OTHERKEY", key="other"),
                                     "recovery": ctx.fit("GOLDEN")}), extra=WDT)
    q.expect(r"Secure: signatures ENFORCED")
    q.expect(r"ERROR: FIT configuration: missing or invalid signature - refused")
    q.expect(r"Boot: slot a is not bootable")
    q.expect(r"ERROR: FIT configuration: missing or invalid signature - refused")
    q.expect(r"Boot: slot b is not bootable")
    q.expect(r"FIT configuration signature OK")
    check_payload(q, ctx, "GOLDEN", slot="recovery")
    q.wait_exit()
    if "PAYLOAD[UNSIGNED]" in open(ctx.log.name, "rb").read().decode("latin1"):
        raise TestFail("an unsigned image was executed")
    # signed image whose signed load address was modified afterwards
    fit = ctx.fit("TAMPER")
    tampered = os.path.join(ctx.dir, "fit-tampered-meta.itb")
    shutil.copy(fit, tampered)
    sh("fdtput", "-t", "x", tampered, "/images/kernel", "entry", "0", hex(ctx.a["payload"] + 4))
    q = ctx.run(ctx.flash("enf-meta", b, {"slot_a": tampered, "slot_b": ctx.fit("B")}), extra=WDT)
    q.expect(r"ERROR: FIT configuration: missing or invalid signature - refused")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()


@test
def secure_chain_spl(ctx):
    """The SPL refuses a corrupted or unsigned main stage (and on RISC-V: unsigned SBI firmware)."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    img = bytearray(open(os.path.join(b, "nanoboot.img"), "rb").read())
    img[2000] ^= 0x40
    bad = os.path.join(ctx.dir, "nanoboot-corrupt.img")
    open(bad, "wb").write(img)
    q = ctx.run(ctx.flash("spl-corrupt", b, {"nanoboot": bad}))
    q.expect(r"ERROR: image hash mismatch")
    q.expect(r"ERROR: SPL: main stage rejected")
    unsigned = os.path.join(ctx.dir, "nanoboot-unsigned.img")
    sh(sys.executable, os.path.join(ROOT, "tools/nbimage.py"), "create", "--type", "main", "--load",
       hex(ctx.a["ram"] + 0x0e100000), "-o", unsigned, os.path.join(b, "nanoboot.bin"))
    q = ctx.run(ctx.flash("spl-unsigned", b, {"nanoboot": unsigned}))
    q.expect(r"ERROR: main stage: missing or invalid signature - refused")
    q.expect(r"ERROR: SPL: main stage rejected")
    if ctx.arch == "riscv64":
        q = ctx.run(ctx.flash("sbi-unsigned", b, {"slot_a": ctx.fit("A"), "sbi": ctx.sbi(None)}))
        q.expect(r"ERROR: firmware: missing or invalid signature - refused")
        q.expect(r"ERROR: SBI firmware verification failed")


@test
def otp_root_of_trust(ctx):
    """Key hash fuses: matching key is trusted, a different key is rejected, secure fuse forces enforcement."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    q = ctx.run(ctx.flash("otp-ok", b, {"slot_a": ctx.fit("A")}, otp_key=ctx.key), extra=WDT)
    q.expect(r"Secure: key 'dev' rsa2048, OTP hash match")
    check_payload(q, ctx, "A", slot="a")
    q.wait_exit()
    # fuses hold the hash of another key: nothing signed with the built-in key may run
    q = ctx.run(ctx.flash("otp-bad", b, {"slot_a": ctx.fit("A")}, otp_key=ctx.key_other), extra=WDT)
    q.expect(r"main stage: missing or invalid signature - refused")
    q.expect(r"SPL: main stage rejected")
    # a *development* build on a device with the secure fuse blown must enforce signatures
    d = ctx.build("dev")
    q = ctx.run(ctx.flash("otp-secure-dev", d, {"slot_a": ctx.fit("UNSIGNED", key=None),
                                                "slot_b": ctx.fit("B")}, otp_key=ctx.key, otp_secure=True))
    q.expect(r"Secure: signatures ENFORCED")
    q.expect(r"missing or invalid signature - refused")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()
    # burning fuses from the dev shell
    q = ctx.run(ctx.flash("otp-burn", d))
    q.to_shell()
    q.cmd("otp key")
    q.cmd("otp rollback 3")
    out = q.cmd("otp")
    want = sh(sys.executable, os.path.join(ROOT, "tools/nbkey.py"), "hash", ctx.key).strip()
    if want not in out or "rollback   3" not in out:
        raise TestFail("fuse burning failed:\n%s\nexpected hash %s" % (out, want))
    q.cmd("otp rollback 2")
    if "rollback   3" not in q.cmd("otp"):
        raise TestFail("rollback counter went backwards")
    q.send("reset\r")
    q.expect(r"OTP hash match")
    q.expect(r"rollback floor 3")


@test
def anti_rollback(ctx):
    """Images older than the fuse counter are refused; a confirmed newer image raises the counter."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    flash = ctx.flash("rollback", b, {"slot_a": ctx.fit("OLD", rollback=2, name="fit-rb2"),
                                      "slot_b": ctx.fit("NEW", rollback=5, name="fit-rb5")},
                      otp_key=ctx.key, otp_rollback=3)
    q = ctx.run(flash, extra=WDT)
    q.expect(r"rollback floor 3")
    q.expect(r"ERROR: rollback index 2 is below the fuse value 3 - refused")
    q.expect(r"Boot: slot a is not bootable")
    # slot B boots, but as a fallback (stage 1) it must not raise the floor
    check_payload(q, ctx, "NEW", slot="b")
    q.wait_exit()
    flash = ctx.flash("rollback2", b, {"slot_a": ctx.fit("NEW", rollback=5, name="fit-rb5")},
                      otp_key=ctx.key, otp_rollback=3)
    q = ctx.run(flash, extra=WDT)
    q.expect(r"Secure: raising rollback floor 3 -> 5")
    check_payload(q, ctx, "NEW", slot="a")
    q.wait_exit()
    q = ctx.run(flash, extra=WDT)       # same flash image: the fuses were really programmed
    q.expect(r"rollback floor 5")
    check_payload(q, ctx, "NEW", slot="a")
    q.wait_exit()


@test
def ab_trial_rollback(ctx):
    """A/B update: new slot hangs -> watchdog resets -> after bootlimit trial boots roll back."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    flash = ctx.flash("ab", b, {"slot_a": ctx.fit("A"), "slot_b": ctx.fit("BADUPDATE", "hang")},
                      env=["slot=b", "upgrade_available=1"])
    q = ctx.run(flash, extra=WDT)
    for n in (1, 2):
        q.expect(r"Boot: trial boot %d/2 of slot b" % n)
        q.expect(r"Watchdog: armed, 3 s")
        q.expect(r"PAYLOAD\[BADUPDATE\]: simulating a kernel hang")
        q.expect(r"Reset cause: WATCHDOG", 15)
    q.expect(r"Boot: slot b failed 2 trial boots - rolling back to slot a")
    check_payload(q, ctx, "A", slot="a")
    q.wait_exit()
    # the rollback is persistent: next power-up goes straight to slot A, no trial
    q = ctx.run(flash, extra=WDT)
    q.expect_not_before(r"trial boot|slot b", r"PAYLOAD\[A\]: running")
    q.wait_exit()
    # a successful update: the OS confirms and slot B stays
    flash = ctx.flash("ab-ok", b, {"slot_a": ctx.fit("A"), "slot_b": ctx.fit("B")},
                      env=["slot=b", "upgrade_available=1"])
    q = ctx.run(flash, extra=WDT)
    q.expect(r"Boot: trial boot 1/2 of slot b")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()


@test
def fallback_chain(ctx):
    """Unconfirmed boots: slot A hangs, slot B hangs, golden recovery image comes up."""
    b = ctx.build("prod", name="prod-nofalcon", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2", "CONFIG_FALCON=n"])
    flash = ctx.flash("chain", b, {"slot_a": ctx.fit("A", "hang"), "slot_b": ctx.fit("B", "hang"),
                                   "recovery": ctx.fit("GOLDEN")})
    q = ctx.run(flash, extra=WDT)
    for slot in ("A", "B"):
        for _ in range(2):
            q.expect(r"PAYLOAD\[%s\]: simulating a kernel hang" % slot, 30)
            q.expect(r"Reset cause: WATCHDOG", 15)
        q.expect(r"Boot: 2 unconfirmed boots at stage %d - falling back" % (0 if slot == "A" else 1))
    check_payload(q, ctx, "GOLDEN", slot="recovery")
    q.expect(r"PAYLOAD\[GOLDEN\]: boot confirmed")
    q.wait_exit()


@test
def falcon_mode(ctx):
    """Falcon: SPL boots a signed kernel container directly; falls back to the main stage on failure."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    dtb = ctx.dumpdtb("falcon", "falcon-dtb")
    sh("fdtput", "-t", "s", dtb, "/chosen", "bootargs", "falcon-bootargs nanoboot.slot=falcon")
    nv = ctx.a["ram"] + 0x0df00000
    sh("dtc", "-I", "dtb", "-O", "dts", "-o", dtb + ".dts", dtb)
    dts = open(dtb + ".dts").read().replace("/dts-v1/;", "/dts-v1/;\n/memreserve/ 0x%x 0x1000;" % nv, 1)
    open(dtb + ".dts", "w").write(dts)
    sh("dtc", "-I", "dts", "-O", "dtb", "-p", "0x4000", "-o", dtb, dtb + ".dts")

    def container(tag, behaviour, key, rollback=0):
        path = os.path.join(ctx.dir, "falcon-%s-%s.img" % (tag, "signed" if key else "unsigned"))
        cmd = [sys.executable, os.path.join(ROOT, "tools/nbimage.py"), "create", "--type", "falcon",
               "--load", hex(ctx.a["payload"]), "--dtb", dtb, "--dtb-load", hex(ctx.a["ram"] + 0x0d000000),
               "--rollback", rollback, "-o", path, ctx.payload(tag, behaviour, b)]
        sh(*(cmd + (["--key", key] if key else [])))
        return path

    q = ctx.run(ctx.flash("falcon", b, {"falcon": container("FALCON", "ok", ctx.key), "slot_a": ctx.fit("A")},
                          env=["falcon=1"]), extra=WDT)
    q.expect(r"falcon image signature OK")
    q.expect(r"SPL: falcon boot")
    args = check_payload(q, ctx, "FALCON")
    if "falcon-bootargs" not in args:
        raise TestFail("falcon device tree was not used")
    q.wait_exit()
    log = open(ctx.log.name, "rb").read().decode("latin1")
    if re.search(r"NanoBoot 1\.\d+\.\d+ \(", log.split("$ ")[-1]):
        raise TestFail("the main stage ran in falcon mode")

    # unsigned container in an enforcing build -> main stage boots slot A instead
    q = ctx.run(ctx.flash("falcon-unsigned", b, {"falcon": container("FALCON", "ok", None),
                                                 "slot_a": ctx.fit("A")}, env=["falcon=1"]), extra=WDT)
    q.expect(r"falcon image: missing or invalid signature - refused")
    check_payload(q, ctx, "A", slot="a")
    q.wait_exit()

    # pending update -> falcon must not be used
    q = ctx.run(ctx.flash("falcon-upd", b, {"falcon": container("FALCON", "ok", ctx.key),
                                            "slot_a": ctx.fit("A"), "slot_b": ctx.fit("B")},
                          env=["falcon=1", "slot=b", "upgrade_available=1"]), extra=WDT)
    q.expect(r"SPL: update pending, falcon skipped")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()

    # falcon kernel hangs: after bootlimit watchdog resets the SPL hands over to the main stage
    q = ctx.run(ctx.flash("falcon-hang", b, {"falcon": container("FHANG", "hang", ctx.key),
                                             "slot_a": ctx.fit("A", "hang"), "slot_b": ctx.fit("B")},
                          env=["falcon=1"]), extra=WDT)
    for _ in range(2):
        q.expect(r"SPL: falcon boot")
        q.expect(r"PAYLOAD\[FHANG\]: simulating a kernel hang")
    q.expect(r"SPL: 2 unconfirmed boots, falcon skipped", 15)
    q.expect(r"Boot: 2 unconfirmed boots at stage 0 - falling back")
    check_payload(q, ctx, "B", slot="b")
    q.wait_exit()

    # rollback protection applies to falcon containers too
    q = ctx.run(ctx.flash("falcon-rb", b, {"falcon": container("FALCON", "ok", ctx.key, rollback=1),
                                           "slot_a": ctx.fit("A", rollback=4, name="fit-rb4")},
                          env=["falcon=1"], otp_key=ctx.key, otp_rollback=4), extra=WDT)
    q.expect(r"falcon image rollback index 1 below fuse value")
    check_payload(q, ctx, "A", slot="a")
    q.wait_exit()


@test
def falcon_save_from_shell(ctx):
    """Dev build: 'falcon save' snapshots kernel + patched device tree, next reset boots via the SPL."""
    b = ctx.build("dev", name="dev-falcon", cfg=["CONFIG_FALCON=y", "CONFIG_FALCON_ABORT_MS=50"])
    q = ctx.run(ctx.flash("falcon-save", b, {"slot_a": ctx.fit("A", "reset")}, env=["falcon=0"]))
    q.to_shell()
    if "falcon partition: empty" not in q.cmd("falcon"):
        raise TestFail("falcon partition should be empty")
    q.cmd("setenv bootargs saved-by-falcon console=ttyS0")
    if "falcon: saved kernel" not in q.cmd("falcon save", 60):
        raise TestFail("falcon save failed")
    q.cmd("falcon on")
    q.send("reset\r")
    q.expect(r"SPL: falcon boot")
    args = check_payload(q, ctx, "A", slot="a")
    if "saved-by-falcon" not in args:
        raise TestFail("falcon device tree does not carry the saved bootargs")
    # the payload reboots without confirming; a key press during SPL forces the main stage
    q.expect(r"PAYLOAD\[A\]: reboot")
    q.hold_key("x", r"SPL: key pressed, falcon skipped")
    q.hold_key("x", r"nanoboot> ")     # still held: the main stage stops its autoboot as well
    time.sleep(0.3)
    q.send("\x03")                    # drop the auto-repeated keys from the line buffer
    q.expect(r"\^C\s+nanoboot> ")
    out = q.cmd("falcon")
    if "unsigned" not in out or "falcon=1" not in out:
        raise TestFail("falcon status wrong: " + out)
    q.cmd("falcon clear")
    if "falcon partition: empty" not in q.cmd("falcon"):
        raise TestFail("falcon clear failed")


@test
def recovery_ymodem(ctx):
    """Bricked device: recovery mode over serial, signed image installed with YMODEM, unsigned rejected."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    flash = ctx.flash("recovery", b, {})
    q = ctx.run(flash, extra=WDT)
    q.expect(r"Boot: slot recovery is not bootable")
    q.expect(r"\*\*\* RECOVERY MODE \(no bootable image\) \*\*\*")
    q.expect(r"Send a signed FIT image with YMODEM")

    class Link(ymodem_send.Link):
        def __init__(self, qemu):
            self.q = qemu

        def read_byte(self, timeout):
            if not self.q.buf:
                self.q._pump(timeout)
            if not self.q.buf:
                return None
            c, self.q.buf = self.q.buf[0], self.q.buf[1:]
            return c

        def write(self, data):
            self.q.send(data)

    ymodem_send.send(Link(q), ctx.fit("UNSIGNED", key=None))
    q.expect(r"Recovery: received 'fit-UNSIGNED-ok-None.itb'")
    q.expect(r"missing or invalid signature - refused")
    q.expect(r"Recovery: image rejected")
    q.expect(r"\*\*\* RECOVERY MODE")
    fit = ctx.fit("RESCUED")
    ymodem_send.send(Link(q), fit)
    q.expect(r"Recovery: received 'fit-RESCUED-ok-dev.itb', %d bytes" % os.path.getsize(fit))
    q.expect(r"Recovery: installing 'conf-1'")
    q.expect(r"Recovery: done, resetting")
    check_payload(q, ctx, "RESCUED", slot="a")
    q.wait_exit()
    # the installed image is persistent
    q = ctx.run(flash, extra=WDT)
    check_payload(q, ctx, "RESCUED", slot="a")
    q.wait_exit()
    # recovery can also be forced from the console with 'r' at reset
    q = ctx.run(flash, extra=WDT)
    q.hold_key("r", r"\*\*\* RECOVERY MODE \(requested from the console\) \*\*\*")


@test
def loady_and_flash_write(ctx):
    """Dev shell: YMODEM download to RAM (loady), write to a flash slot, boot it."""
    b = ctx.build("dev")
    q = ctx.run(ctx.flash("loady", b))
    q.to_shell()
    fit = ctx.fit("LOADY")
    q.send("loady\r")
    q.expect(r"Ready for YMODEM transfer")

    class Link(ymodem_send.Link):
        def read_byte(self, timeout):
            if not q.buf:
                q._pump(timeout)
            if not q.buf:
                return None
            c, q.buf = q.buf[0], q.buf[1:]
            return c

        def write(self, data):
            q.send(data)

    ymodem_send.send(Link(None), fit)
    q.expect(r"%d bytes loaded" % os.path.getsize(fit))
    q.expect(r"nanoboot> ")
    out = q.cmd("flash write slot_b %x" % (ctx.a["ram"] + 0x06000000), 120)
    if "writing %d bytes to 'slot_b'" % os.path.getsize(fit) not in out:
        raise TestFail("flash write failed: " + out)
    q.cmd("slot b")
    if "active slot       b" not in q.cmd("slot"):
        raise TestFail("slot switch failed")
    q.send("reset\r")
    check_payload(q, ctx, "LOADY", slot="b")
    q.wait_exit()


@test
def env_lockdown(ctx):
    """Production: environment in flash cannot change bootargs/boot sources, only boot state."""
    b = ctx.build("prod", name="prod-wdt3", cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2"])
    flash = ctx.flash("lockdown", b, {"slot_a": ctx.fit("A"), "slot_b": ctx.fit("B"),
                                      "recovery": ctx.fit("EVIL", key=None)},
                      env=["bootargs=init=/bin/sh evil", "boot_a=flash:recovery", "boot_b=flash:recovery",
                           "slot=b"])
    q = ctx.run(flash, extra=WDT)
    q.expect(r"Env: flash copy 1, locked down")
    args = check_payload(q, ctx, "B", slot="b")
    if "evil" in args or "console=" not in args:
        raise TestFail("locked environment was overridden: " + args)
    q.wait_exit()
    # the same flash content on a development build is honoured (and the unsigned image only warns)
    d = ctx.build("dev")
    q = ctx.run(ctx.flash("no-lockdown", d, {"recovery": ctx.fit("EVIL", key=None)},
                          env=["bootargs=custom-args", "boot_a=flash:recovery"]))
    args = check_payload(q, ctx, "EVIL", slot="a")
    if "custom-args" not in args:
        raise TestFail("dev environment not honoured")
    q.wait_exit()


@test
def shell_password(ctx):
    """Shell locked with a password hash."""
    import hashlib
    b = ctx.build("dev", name="dev-pw",
                  cfg=['CONFIG_SHELL_PASSWORD_SHA256="%s"' % hashlib.sha256(b"s3cret").hexdigest()])
    q = ctx.run(ctx.flash("pw", b))
    q.expect(r"Hit any key to stop autoboot")
    q.send(" ")
    q.expect(r"Password: ")
    q.send("wrong\r")
    q.expect(r"Access denied")
    q.expect(r"Password: ")
    q.send("s3cret\r")
    q.expect(r"nanoboot> ")
    if "NanoBoot" not in q.cmd("version"):
        raise TestFail("shell not usable after unlock")


@test
def rsa4096(ctx):
    """Whole chain with an RSA-4096 key: SPL -> main stage -> FIT."""
    b = ctx.build("prod", name="prod-rsa4096",
                  cfg=["CONFIG_WDT_TIMEOUT=3", "CONFIG_BOOTLIMIT=2", 'CONFIG_RSA_KEY="%s"' % ctx.key4096])
    q = ctx.run(ctx.flash("rsa4096", b, {"slot_a": ctx.fit("DEVKEY"), "slot_b": ctx.fit("K4096", key="4096")},
                          key=ctx.key4096, otp_key=ctx.key4096), extra=WDT)
    q.expect(r"Secure: key 'test4096' rsa4096, OTP hash match")
    q.expect(r"missing or invalid signature - refused")
    q.expect(r"FIT configuration signature OK")
    check_payload(q, ctx, "K4096", slot="b")
    q.wait_exit()


@test
def privilege_levels(ctx):
    """Entry in other privilege levels / SMP: ARM EL2+HYP (virtualization=on), ARM64 EL3, RISC-V 4 harts."""
    b = ctx.build("dev")
    flash = ctx.flash("priv", b, {"slot_a": ctx.fit("A")})
    if ctx.a["el_virt"]:
        q = ctx.run(flash, machine=",virtualization=on")
        q.expect(r"NanoBoot SPL .*, %s\)" % ctx.a["el_virt"])
        check_payload(q, ctx, "A", slot="a", el=ctx.a["el_virt"])
        q.wait_exit()
    if ctx.arch == "arm64":
        # started in EL3: the kernel is entered in EL2 if the CPU has it, else EL1
        for opts, el in ((",secure=on", "EL1"), (",secure=on,virtualization=on", "EL2")):
            q = ctx.run(flash, machine=opts)
            q.expect(r"NanoBoot SPL .*, EL3\)")
            check_payload(q, ctx, "A", slot="a", el=el)
            q.close()
    if ctx.arch == "riscv64":
        q = ctx.run(flash, smp=4)
        check_payload(q, ctx, "A", slot="a")
        q.wait_exit()
    q = ctx.run(flash, smp=2, mem="256M")                # minimum supported memory
    check_payload(q, ctx, "A", slot="a")
    q.wait_exit()


@test
def linux_boot(ctx):
    """Real Linux: Debian kernel + initrd in a signed FIT on ext4, booted to a root shell, then rebooted."""
    src = os.path.join(ROOT, "build", "linux", ctx.arch)
    if not os.path.exists(os.path.join(src, "kernel")):
        raise Skip("no kernel in build/linux/%s - run test/fetch_linux.sh" % ctx.arch)
    b = ctx.build("dev")
    fit = os.path.join(ctx.dir, "linux.itb")
    initrd = os.path.join(ctx.dir, "initrd-shell.gz")
    sh(os.path.join(ROOT, "scripts/linux-shell-initrd.sh"), os.path.join(src, "initrd.gz"), initrd)
    load = ctx.a["ram"] + (0x04000000 if ctx.arch == "arm" else 0x200000)
    sh(sys.executable, os.path.join(ROOT, "tools/mkfit.py"), "--arch", ctx.arch, "--kernel",
       os.path.join(src, "kernel"), "--load", hex(load), "--ramdisk", initrd,
       "--key", ctx.key, "-o", fit, *([] if ctx.arch == "arm" else ["--gzip"]))   # zImage unpacks itself
    tree = os.path.join(ctx.tmp, "linuxfs")
    os.makedirs(os.path.join(tree, "boot"), exist_ok=True)
    shutil.copy(fit, os.path.join(tree, "boot", "linux.itb"))
    disk = os.path.join(ctx.dir, "linux-disk.img")
    if os.path.exists(disk):
        os.unlink(disk)
    sh("truncate", "-s", "192M", disk)
    sh("mke2fs", "-q", "-t", "ext4", "-d", tree, disk)
    flash = ctx.flash("linux", b, env=["boot_a=virtio0:0:/boot/linux.itb", "bootdelay=0"])
    q = ctx.run(flash, mem="1G", smp=2, extra=["-drive", "if=none,id=nbdisk,format=raw,file=" + disk,
                                              "-device", "virtio-blk-device,drive=nbdisk"])
    machine = {"arm64": "aarch64", "arm": "armv7l", "riscv64": "riscv64"}[ctx.arch]
    for cycle in range(2):                               # second pass: Linux reset the machine itself
        q.expect(r"FIT configuration signature OK", 120)
        q.expect(r"Starting kernel at")
        q.expect(r"Linux version \d+\.\d+", 120)
        q.expect(r"Kernel command line: [^\n]*nanoboot\.slot=a", 60)
        q.expect(r"Run /init as init process", 300)
        q.expect(r"Linux user space is up \(%s, 2 cpu\)" % machine, 120)
        if cycle:
            break
        q.send("echo kernel=$(uname -r)-shell-ok\n")     # a working interactive shell on the console
        q.expect(r"kernel=\d+\.\d+\S*-shell-ok", 30)
        q.send("grep -c nanoboot.slot=a /proc/cmdline; ls /proc/device-tree/chosen\n")
        q.expect(r"linux,initrd-start", 30)
        q.send("reboot -f || echo b > /proc/sysrq-trigger\n")   # PSCI / SBI reset back into the SPL
        q.expect(r"NanoBoot SPL", 60)
    print("      %s" % re.search(r"Linux version \S+", open(ctx.log.name, "rb").read().decode("latin1")).group(0))


# ===================================================================== main
def main():
    global VERBOSE
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arch", default="arm64,arm,riscv64")
    ap.add_argument("-k", dest="filter", default="", help="only tests whose name contains this")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "test"))
    ap.add_argument("-v", "--verbose", action="store_true", help="echo the serial console")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    VERBOSE = a.verbose
    if a.list:
        for t in TESTS:
            print("%-32s %s" % (t.__name__, t.__doc__))
        return 0
    os.makedirs(os.path.join(a.out, "logs"), exist_ok=True)
    results = []
    for arch in a.arch.split(","):
        ctx = Ctx(arch, a.out)
        for t in TESTS:
            if a.filter not in t.__name__:
                continue
            ctx.log = open(os.path.join(a.out, "logs", "%s-%s.log" % (arch, t.__name__)), "wb")
            start = time.time()
            sys.stdout.write("%-8s %-32s " % (arch, t.__name__))
            sys.stdout.flush()
            try:
                t(ctx)
                status, detail = "PASS", ""
            except Skip as e:
                status, detail = "SKIP", str(e)
            except TestFail as e:
                status, detail = "FAIL", str(e)
            except Exception as e:  # harness errors count as failures too
                import traceback
                status, detail = "FAIL", traceback.format_exc()
            finally:
                ctx.cleanup()
                ctx.log.close()
            print("%s  (%.1fs)" % (status, time.time() - start))
            if detail:
                print("    " + detail.replace("\n", "\n    "))
            results.append((arch, t.__name__, status))
        shutil.rmtree(ctx.tmp, ignore_errors=True)
    failed = [r for r in results if r[2] == "FAIL"]
    skipped = [r for r in results if r[2] == "SKIP"]
    print("\n%d tests, %d passed, %d failed, %d skipped" %
          (len(results), len(results) - len(failed) - len(skipped), len(failed), len(skipped)))
    for r in failed:
        print("  FAILED: %s %s" % r[:2])
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
