// SPDX-License-Identifier: MIT
/* YMODEM (CRC-16, 128/1024 byte blocks) receiver. */
#include <nanoboot.h>

#define SOH 0x01
#define STX 0x02
#define EOT 0x04
#define ACK 0x06
#define NAK 0x15
#define CAN 0x18

static u8 blk[1024 + 4];

/* Returns block length, 0 for EOT, -1 timeout/garbage, -2 cancelled. */
static int get_block(u8 *seq, u32 timeout_ms)
{
	int c = serial_getc_timeout(timeout_ms), len, s, ns;

	if (c == EOT)
		return 0;
	if (c == CAN || c == 3)
		return -2;
	if (c != SOH && c != STX)
		return -1;
	len = c == SOH ? 128 : 1024;
	s = serial_getc_timeout(1000);
	ns = serial_getc_timeout(1000);
	for (int i = 0; i < len + 2; i++) {
		c = serial_getc_timeout(1000);
		if (c < 0)
			return -1;
		blk[i] = c;
	}
	if (s < 0 || ns < 0 || (s ^ ns) != 0xff)
		return -1;
	if (crc16_ccitt(0, blk, len) != (blk[len] << 8 | blk[len + 1]))
		return -1;
	*seq = s;
	return len;
}

static void flush(void)
{
	while (serial_getc_timeout(100) >= 0)
		;
}

int ymodem_receive(void *buf, ulong max, ulong *len, char *name, int name_len)
{
	u8 *dst = buf, seq = 0, expect = 0;
	ulong total = 0, fsize = 0;
	bool started = false, done = false;
	int errors = 0, n;

	name[0] = 0;
	for (;;) {
		if (!started || done)
			serial_putc('C');
		n = get_block(&seq, started && !done ? 3000 : 1000);
		if (n == -2)
			goto cancel;
		if (n < 0) {
			if (started && !done)
				serial_putc(NAK);
			if (++errors > (started ? 20 : 60))
				goto cancel;
			if (done && errors > 3)
				break; /* sender skipped the closing null block */
			continue;
		}
		errors = 0;
		if (n == 0) { /* EOT */
			serial_putc(ACK);
			done = true;
			continue;
		}
		if (done || (!started && seq == 0)) {
			if (!blk[0]) { /* empty file name: end of batch */
				serial_putc(ACK);
				break;
			}
			if (done) /* a second file: not supported */
				goto cancel;
			strlcpy(name, (char *)blk, name_len);
			fsize = strtoull((char *)blk + strlen((char *)blk) + 1, NULL, 10);
			if (fsize > max)
				goto cancel;
			started = true;
			expect = 1;
			serial_putc(ACK);
			serial_putc('C');
			continue;
		}
		if (!started) {
			serial_putc(NAK);
			continue;
		}
		if (seq == (u8)(expect - 1)) { /* retransmission of an acked block */
			serial_putc(ACK);
			continue;
		}
		if (seq != expect) {
			serial_putc(NAK);
			continue;
		}
		if (fsize && total + n > fsize)
			n = fsize - total;
		if (total + n > max)
			goto cancel;
		memcpy(dst + total, blk, n);
		total += n;
		expect++;
		wdt_kick();
		serial_putc(ACK);
	}
	if (!started)
		return -1;
	*len = total;
	return 0;
cancel:
	serial_putc(CAN);
	serial_putc(CAN);
	flush();
	return -2;
}
