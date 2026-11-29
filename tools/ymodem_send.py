#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Send one file with YMODEM (1K blocks, CRC-16) - for NanoBoot recovery / loady.

  ymodem_send.py --port /dev/ttyUSB0 [--baud 115200] image.itb     real board
  ymodem_send.py --socket /tmp/serial.sock image.itb               QEMU -serial unix:...

No third party modules are needed. Any YMODEM sender works too, e.g.
  sb --ymodem image.itb < /dev/ttyUSB0 > /dev/ttyUSB0
"""
import argparse, os, select, socket, sys, time

SOH, STX, EOT, ACK, NAK, CAN, CRC = 0x01, 0x02, 0x04, 0x06, 0x15, 0x18, 0x43


def crc16(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xffff if crc & 0x8000 else (crc << 1) & 0xffff
    return crc


class Link:
    """Byte stream over a file descriptor (tty or socket)."""

    def __init__(self, fd):
        self.fd = fd

    def read_byte(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return None
        b = os.read(self.fd, 1)
        return b[0] if b else None

    def write(self, data):
        while data:
            _, w, _ = select.select([], [self.fd], [], 5)
            if not w:
                raise IOError("write timeout")
            data = data[os.write(self.fd, data):]

    def wait_for(self, wanted, timeout):
        """Skip console noise until one of the wanted control bytes arrives."""
        end = time.time() + timeout
        while time.time() < end:
            b = self.read_byte(max(0.0, end - time.time()))
            if b in wanted:
                return b
        return None


def send_block(link, seq, data, size):
    data = data.ljust(size, b"\x1a" if seq else b"\0")
    crc = crc16(data)
    pkt = bytes([STX if size == 1024 else SOH, seq & 0xff, 0xff - (seq & 0xff)]) + data + bytes([crc >> 8, crc & 0xff])
    for _ in range(10):
        link.write(pkt)
        r = link.wait_for((ACK, NAK, CAN), 5)
        if r == ACK:
            return
        if r == CAN:
            raise IOError("receiver cancelled the transfer")
    raise IOError("block %d not acknowledged" % seq)


def send(link, path, progress=None, start_timeout=60):
    data = open(path, "rb").read()
    if link.wait_for((CRC,), start_timeout) is None:
        raise IOError("receiver did not start the transfer")
    header = os.path.basename(path).encode() + b"\0" + str(len(data)).encode() + b" "
    send_block(link, 0, header, 128)
    if link.wait_for((CRC,), 10) is None:
        raise IOError("no data request after the header block")
    seq = 1
    for off in range(0, len(data), 1024):
        send_block(link, seq, data[off:off + 1024], 1024)
        seq += 1
        if progress:
            progress(min(off + 1024, len(data)), len(data))
    for _ in range(10):
        link.write(bytes([EOT]))
        if link.wait_for((ACK, NAK), 5) == ACK:
            break
    else:
        raise IOError("EOT not acknowledged")
    if link.wait_for((CRC,), 5) is not None:  # close the batch with an empty header
        send_block(link, 0, b"", 128)


def open_tty(port, baud):
    import termios
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    attr = termios.tcgetattr(fd)
    attr[0] = attr[1] = attr[3] = 0                    # raw: no input/output/local processing
    attr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attr[4] = attr[5] = getattr(termios, "B%d" % baud)
    attr[6][termios.VMIN], attr[6][termios.VTIME] = 1, 0
    termios.tcsetattr(fd, termios.TCSANOW, attr)
    return fd


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--port", help="serial device")
    g.add_argument("--socket", help="unix socket of a QEMU serial port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("file")
    a = ap.parse_args()
    if a.port:
        fd = open_tty(a.port, a.baud)
    else:
        s = socket.socket(socket.AF_UNIX)
        s.connect(a.socket)
        fd = s.fileno()

    def progress(done, total):
        sys.stderr.write("\r%3d%%  %d/%d bytes" % (100 * done // total, done, total))

    send(Link(fd), a.file, progress)
    sys.stderr.write("\ndone\n")


if __name__ == "__main__":
    main()
