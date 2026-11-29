/* SPDX-License-Identifier: MIT */
/*
 * YMODEM sender (1K blocks, CRC-16) over an abstract byte link. Used by
 * tools/ymodem_send.c and by the console helper of the test-suite.
 */
#ifndef NB_YMODEM_H
#define NB_YMODEM_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct ymodem_link {
	int (*read_byte)(void *ctx, int timeout_ms);		/* byte, or -1 on timeout */
	int (*write)(void *ctx, const uint8_t *data, size_t len); /* 0 on success */
	void (*progress)(size_t done, size_t total);		/* optional */
	void *ctx;
};

enum { YM_SOH = 0x01, YM_STX = 0x02, YM_EOT = 0x04, YM_ACK = 0x06, YM_NAK = 0x15, YM_CAN = 0x18, YM_CRC = 0x43 };

static long ym_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

/* Skip console noise until one of the wanted control bytes arrives; -1 on timeout. */
static int ym_wait_for(struct ymodem_link *l, const char *wanted, int timeout_ms)
{
	long end = ym_now_ms() + timeout_ms, left;

	while ((left = end - ym_now_ms()) > 0) {
		int b = l->read_byte(l->ctx, left);

		if (b > 0 && strchr(wanted, b))
			return b;
	}
	return -1;
}

static uint16_t ym_crc16(const uint8_t *p, size_t len)
{
	uint16_t crc = 0;

	while (len--) {
		crc ^= (uint16_t)*p++ << 8;
		for (int i = 0; i < 8; i++)
			crc = crc & 0x8000 ? crc << 1 ^ 0x1021 : crc << 1;
	}
	return crc;
}

static const char *ym_block(struct ymodem_link *l, unsigned seq, const uint8_t *data, size_t len, size_t size)
{
	static const char reply[] = { YM_ACK, YM_NAK, YM_CAN, 0 };
	uint8_t pkt[3 + 1024 + 2];
	uint16_t crc;

	pkt[0] = size == 1024 ? YM_STX : YM_SOH;
	pkt[1] = seq;
	pkt[2] = 0xff - (seq & 0xff);
	memset(pkt + 3, seq ? 0x1a : 0, size);
	memcpy(pkt + 3, data, len);
	crc = ym_crc16(pkt + 3, size);
	pkt[3 + size] = crc >> 8;
	pkt[4 + size] = crc;
	for (int i = 0; i < 10; i++) {
		int r;

		if (l->write(l->ctx, pkt, size + 5))
			return "write to the receiver failed";
		r = ym_wait_for(l, reply, 5000);
		if (r == YM_ACK)
			return NULL;
		if (r == YM_CAN)
			return "receiver cancelled the transfer";
	}
	return "block not acknowledged";
}

/* Send one file; returns NULL on success or an error message. */
static const char *ymodem_send(struct ymodem_link *l, const char *name, const uint8_t *data, size_t len,
			       int start_timeout_ms)
{
	static const char crc_req[] = { YM_CRC, 0 }, ack_nak[] = { YM_ACK, YM_NAK, 0 };
	const char *base = strrchr(name, '/'), *err;
	uint8_t hdr[128] = { 0 }, eot = YM_EOT;
	unsigned seq = 1;
	int n, i;

	if (ym_wait_for(l, crc_req, start_timeout_ms) < 0)
		return "receiver did not start the transfer";
	n = snprintf((char *)hdr, 100, "%s", base ? base + 1 : name);
	n += 1 + snprintf((char *)hdr + n + 1, 20, "%zu ", len);
	if ((err = ym_block(l, 0, hdr, n, 128)))
		return err;
	if (ym_wait_for(l, crc_req, 10000) < 0)
		return "no data request after the header block";
	for (size_t off = 0; off < len; off += 1024, seq++) {
		size_t chunk = len - off < 1024 ? len - off : 1024;

		if ((err = ym_block(l, seq, data + off, chunk, 1024)))
			return err;
		if (l->progress)
			l->progress(off + chunk, len);
	}
	for (i = 0; i < 10; i++) {
		if (l->write(l->ctx, &eot, 1))
			return "write to the receiver failed";
		if (ym_wait_for(l, ack_nak, 5000) == YM_ACK)
			break;
	}
	if (i == 10)
		return "EOT not acknowledged";
	if (ym_wait_for(l, crc_req, 5000) >= 0) /* close the batch with an empty header */
		return ym_block(l, 0, hdr, 0, 128);
	return NULL;
}

#endif
