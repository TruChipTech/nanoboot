// SPDX-License-Identifier: MIT
/*
 * gzip (RFC 1952) / deflate (RFC 1951) decompressor for compressed kernels in
 * FIT images. Canonical-Huffman bit-serial decoding: small and table-free
 * rather than fast. Every read and write is bounds checked.
 */
#include <nanoboot.h>

#define MAXBITS 15
#define MAXLCODES 286
#define MAXDCODES 30
#define FIXLCODES 288

struct state {
	const u8 *in;
	ulong inlen, inpos;
	u8 *out;
	ulong outlen, outpos;
	u32 bitbuf;
	int bitcnt;
	bool err;
};

struct huffman {
	u16 count[MAXBITS + 1];
	u16 symbol[FIXLCODES];
};

static u32 bits(struct state *s, int need)
{
	u32 val = s->bitbuf;

	while (s->bitcnt < need) {
		if (s->inpos == s->inlen) {
			s->err = true;
			return 0;
		}
		val |= (u32)s->in[s->inpos++] << s->bitcnt;
		s->bitcnt += 8;
	}
	s->bitbuf = val >> need;
	s->bitcnt -= need;
	return val & ((1U << need) - 1);
}

static int decode(struct state *s, const struct huffman *h)
{
	int code = 0, first = 0, index = 0;

	for (int len = 1; len <= MAXBITS; len++) {
		int count = h->count[len];

		code |= bits(s, 1);
		if (s->err)
			return -1;
		if (code - count < first)
			return h->symbol[index + (code - first)];
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	s->err = true;
	return -1;
}

/* Returns 0 for a complete code, >0 incomplete, <0 over-subscribed. */
static int construct(struct huffman *h, const u8 *length, int n)
{
	u16 offs[MAXBITS + 1];
	int left = 1;

	memset(h->count, 0, sizeof(h->count));
	for (int i = 0; i < n; i++)
		h->count[length[i]]++;
	if (h->count[0] == n)
		return 0;
	for (int len = 1; len <= MAXBITS; len++) {
		left = (left << 1) - h->count[len];
		if (left < 0)
			return left;
	}
	offs[1] = 0;
	for (int len = 1; len < MAXBITS; len++)
		offs[len + 1] = offs[len] + h->count[len];
	for (int i = 0; i < n; i++)
		if (length[i])
			h->symbol[offs[length[i]]++] = i;
	return left;
}

static void codes(struct state *s, const struct huffman *lencode, const struct huffman *distcode)
{
	static const u16 lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
				       35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const u8 lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
				     3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const u16 dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
				       513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const u8 dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
				     8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

	while (!s->err) {
		int sym = decode(s, lencode);
		u32 len, dist;

		if (sym < 0)
			break;
		if (sym < 256) {
			if (s->outpos == s->outlen)
				break;
			s->out[s->outpos++] = sym;
			continue;
		}
		if (sym == 256)
			return;
		sym -= 257;
		if (sym >= 29)
			break;
		len = lbase[sym] + bits(s, lext[sym]);
		sym = decode(s, distcode);
		if (sym < 0 || sym >= 30)
			break;
		dist = dbase[sym] + bits(s, dext[sym]);
		if (s->err || dist > s->outpos || len > s->outlen - s->outpos)
			break;
		for (; len; len--, s->outpos++)
			s->out[s->outpos] = s->out[s->outpos - dist];
	}
	s->err = true;
}

static void stored(struct state *s)
{
	u32 len;

	s->bitbuf = 0;
	s->bitcnt = 0;
	if (s->inlen - s->inpos < 4)
		goto bad;
	len = get_le16(s->in + s->inpos);
	if ((len ^ get_le16(s->in + s->inpos + 2)) != 0xffff)
		goto bad;
	s->inpos += 4;
	if (len > s->inlen - s->inpos || len > s->outlen - s->outpos)
		goto bad;
	memcpy(s->out + s->outpos, s->in + s->inpos, len);
	s->inpos += len;
	s->outpos += len;
	return;
bad:
	s->err = true;
}

static void fixed(struct state *s)
{
	static struct huffman lencode, distcode;
	u8 lengths[FIXLCODES];
	int i;

	for (i = 0; i < 144; i++)
		lengths[i] = 8;
	for (; i < 256; i++)
		lengths[i] = 9;
	for (; i < 280; i++)
		lengths[i] = 7;
	for (; i < FIXLCODES; i++)
		lengths[i] = 8;
	construct(&lencode, lengths, FIXLCODES);
	memset(lengths, 5, MAXDCODES);
	construct(&distcode, lengths, MAXDCODES);
	codes(s, &lencode, &distcode);
}

static void dynamic(struct state *s)
{
	static const u8 order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	static struct huffman lencode, distcode;
	u8 lengths[MAXLCODES + MAXDCODES];
	int nlen = bits(s, 5) + 257, ndist = bits(s, 5) + 1, ncode = bits(s, 4) + 4, index, rc;

	if (s->err || nlen > MAXLCODES || ndist > MAXDCODES)
		goto bad;
	memset(lengths, 0, 19);
	for (index = 0; index < ncode; index++)
		lengths[order[index]] = bits(s, 3);
	if (s->err || construct(&lencode, lengths, 19) != 0)
		goto bad;
	for (index = 0; index < nlen + ndist;) {
		int sym = decode(s, &lencode), rep;
		u8 val = 0;

		if (sym < 0)
			goto bad;
		if (sym < 16) {
			lengths[index++] = sym;
			continue;
		}
		if (sym == 16) {
			if (index == 0)
				goto bad;
			val = lengths[index - 1];
			rep = 3 + bits(s, 2);
		} else if (sym == 17) {
			rep = 3 + bits(s, 3);
		} else {
			rep = 11 + bits(s, 7);
		}
		if (s->err || index + rep > nlen + ndist)
			goto bad;
		while (rep--)
			lengths[index++] = val;
	}
	if (lengths[256] == 0)
		goto bad;
	rc = construct(&lencode, lengths, nlen);
	if (rc < 0 || (rc > 0 && nlen - lencode.count[0] != 1))
		goto bad;
	rc = construct(&distcode, lengths + nlen, ndist);
	if (rc < 0 || (rc > 0 && ndist - distcode.count[0] != 1))
		goto bad;
	codes(s, &lencode, &distcode);
	return;
bad:
	s->err = true;
}

/* Decompress a gzip member. Returns the output size, or -1 on any error. */
long gunzip(const void *src, ulong srclen, void *dst, ulong dstmax)
{
	const u8 *p = src;
	struct state s = { .out = dst, .outlen = dstmax };
	ulong off = 10;
	u8 flags;
	int last;

	if (srclen < 18 || p[0] != 0x1f || p[1] != 0x8b || p[2] != 8)
		return -1;
	flags = p[3];
	if (flags & 4) { /* FEXTRA */
		if (off + 2 > srclen)
			return -1;
		off += 2 + get_le16(p + off);
	}
	for (int f = 8; f <= 16; f <<= 1) { /* FNAME, FCOMMENT */
		if (!(flags & f))
			continue;
		while (off < srclen && p[off])
			off++;
		off++;
	}
	if (flags & 2) /* FHCRC */
		off += 2;
	if (off >= srclen)
		return -1;
	s.in = p + off;
	s.inlen = srclen - off;
	do {
		last = bits(&s, 1);
		switch (bits(&s, 2)) {
		case 0:
			stored(&s);
			break;
		case 1:
			fixed(&s);
			break;
		case 2:
			dynamic(&s);
			break;
		default:
			s.err = true;
		}
		wdt_kick();
	} while (!last && !s.err);
	if (s.err || s.inlen - s.inpos < 8)
		return -1;
	if (get_le32(s.in + s.inpos) != crc32(0, dst, s.outpos) || get_le32(s.in + s.inpos + 4) != (u32)s.outpos)
		return -1;
	return s.outpos;
}
