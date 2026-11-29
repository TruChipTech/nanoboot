// SPDX-License-Identifier: MIT
/*
 * RSA PKCS#1 v1.5 signature verification (SHA-256, e = 65537) using
 * word-serial Montgomery multiplication. Supports 2048..4096 bit keys.
 */
#include <nanoboot.h>

static void sub_mod(const struct rsa_pubkey *k, u32 *a)
{
	s64 acc = 0;

	for (u32 i = 0; i < k->nwords; i++) {
		acc += (u64)a[i] - k->n[i];
		a[i] = (u32)acc;
		acc >>= 32;
	}
}

static bool ge_mod(const struct rsa_pubkey *k, const u32 *a)
{
	for (u32 i = k->nwords; i--;) {
		if (a[i] != k->n[i])
			return a[i] > k->n[i];
	}
	return true;
}

/* r = a * b / R mod n */
static void mont_mul(const struct rsa_pubkey *k, u32 *r, const u32 *a, const u32 *b)
{
	u32 len = k->nwords;

	memset(r, 0, len * 4);
	for (u32 i = 0; i < len; i++) {
		u64 A = (u64)a[i] * b[0] + r[0];
		u32 d0 = (u32)A * k->n0inv;
		u64 B = (u64)d0 * k->n[0] + (u32)A;
		u32 j;

		for (j = 1; j < len; j++) {
			A = (A >> 32) + (u64)a[i] * b[j] + r[j];
			B = (B >> 32) + (u64)d0 * k->n[j] + (u32)A;
			r[j - 1] = (u32)B;
		}
		A = (A >> 32) + (B >> 32);
		r[j - 1] = (u32)A;
		if (A >> 32)
			sub_mod(k, r);
	}
}

static const u8 sha256_digestinfo[19] = {
	0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
	0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20,
};

int rsa_verify(const struct rsa_pubkey *k, const u8 *sig, u32 sig_len, const u8 hash[32])
{
	static u32 val[RSA_MAX_WORDS], acc[RSA_MAX_WORDS], tmp[RSA_MAX_WORDS];
	u32 len = k->nwords, bytes = len * 4;
	u8 diff = 0;
	u32 i;

	if (len > RSA_MAX_WORDS || sig_len != bytes)
		return -1;
	for (i = 0; i < len; i++)
		val[i] = get_be32(sig + bytes - 4 - 4 * i);
	if (ge_mod(k, val))
		return -1;

	mont_mul(k, acc, val, k->rr);          /* acc = sig * R */
	for (i = 0; i < 16; i += 2) {          /* acc = sig^65536 * R */
		mont_mul(k, tmp, acc, acc);
		mont_mul(k, acc, tmp, tmp);
	}
	mont_mul(k, tmp, acc, val);            /* tmp = sig^65537 */
	if (ge_mod(k, tmp))
		sub_mod(k, tmp);

	/* Compare against EM = 00 01 FF..FF 00 DigestInfo H, constant time */
	for (i = 0; i < bytes; i++) {
		u8 got = tmp[len - 1 - i / 4] >> (24 - 8 * (i % 4));
		u8 want;

		if (i == 0)
			want = 0x00;
		else if (i == 1)
			want = 0x01;
		else if (i < bytes - 52)
			want = 0xff;
		else if (i == bytes - 52)
			want = 0x00;
		else if (i < bytes - 32)
			want = sha256_digestinfo[i - (bytes - 51)];
		else
			want = hash[i - (bytes - 32)];
		diff |= got ^ want;
	}
	return diff ? -1 : 0;
}
