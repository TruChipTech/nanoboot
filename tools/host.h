/* SPDX-License-Identifier: MIT */
/* Helpers shared by the NanoBoot host tools (file I/O, numbers, RSA via OpenSSL). */
#ifndef NB_HOST_H
#define NB_HOST_H

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>

#define UNUSED __attribute__((unused))

extern const char *progname;

UNUSED static void die(const char *fmt, ...)
{
	va_list ap;

	fprintf(stderr, "%s: ", progname);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

UNUSED static uint8_t *read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	uint8_t *buf;
	long size;

	if (!f || fseek(f, 0, SEEK_END) || (size = ftell(f)) < 0)
		die("cannot read %s", path);
	rewind(f);
	buf = calloc(1, size + 16);
	if (!buf || fread(buf, 1, size, f) != (size_t)size)
		die("cannot read %s", path);
	fclose(f);
	*len = size;
	return buf;
}

UNUSED static void write_file(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");

	if (!f || fwrite(data, 1, len, f) != len || fclose(f))
		die("cannot write %s", path);
}

/* Decimal or 0x number with an optional k / M suffix. */
UNUSED static uint64_t num(const char *s)
{
	char *end;
	uint64_t v = strtoull(s, &end, 0);

	if (end == s)
		die("'%s' is not a number", s);
	if (*end == 'k' || *end == 'K')
		v <<= 10, end++;
	else if (*end == 'm' || *end == 'M')
		v <<= 20, end++;
	if (*end)
		die("'%s' is not a number", s);
	return v;
}

UNUSED static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24;
}

UNUSED static void put_le64(uint8_t *p, uint64_t v)
{
	put_le32(p, (uint32_t)v);
	put_le32(p + 4, (uint32_t)(v >> 32));
}

UNUSED static uint32_t get_le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

UNUSED static uint64_t get_le64(const uint8_t *p)
{
	return get_le32(p) | (uint64_t)get_le32(p + 4) << 32;
}

/* "keys/prod.pem" -> "prod" */
UNUSED static const char *key_name(const char *path, char *buf, size_t size)
{
	const char *base = strrchr(path, '/');
	char *dot;

	snprintf(buf, size, "%s", base ? base + 1 : path);
	dot = strrchr(buf, '.');
	if (dot)
		*dot = 0;
	return buf;
}

/* RSA private key, or a public key (enough for 'nbkey'). */
UNUSED static EVP_PKEY *load_key(const char *pem)
{
	FILE *f = fopen(pem, "r");
	EVP_PKEY *k;

	if (!f)
		die("cannot read RSA key %s", pem);
	k = PEM_read_PrivateKey(f, NULL, NULL, NULL);
	if (!k) {
		rewind(f);
		k = PEM_read_PUBKEY(f, NULL, NULL, NULL);
	}
	fclose(f);
	if (!k || EVP_PKEY_get_base_id(k) != EVP_PKEY_RSA)
		die("cannot read RSA key %s", pem);
	return k;
}

/* Modulus of a 2048/3072/4096 bit key; returns its size in 32-bit words. */
UNUSED static int key_modulus(EVP_PKEY *k, BIGNUM **n)
{
	int bits;

	*n = NULL;
	if (!EVP_PKEY_get_bn_param(k, OSSL_PKEY_PARAM_RSA_N, n))
		die("cannot get the RSA modulus");
	bits = BN_num_bits(*n);
	if (bits != 2048 && bits != 3072 && bits != 4096)
		die("unsupported key size %d", bits);
	return bits / 32;
}

/* SHA-256 over the little-endian modulus followed by the LE exponent 65537: the OTP key hash. */
UNUSED static void key_hash(EVP_PKEY *k, uint8_t out[32])
{
	uint8_t buf[512 + 4];
	BIGNUM *n;
	int nw = key_modulus(k, &n);

	BN_bn2lebinpad(n, buf, nw * 4);
	put_le32(buf + nw * 4, 65537);
	SHA256(buf, nw * 4 + 4, out);
	BN_free(n);
}

/* RSA PKCS#1 v1.5 signature over a SHA-256 digest; returns the signature length. */
UNUSED static size_t rsa_sign(EVP_PKEY *k, const uint8_t digest[32], uint8_t *sig, size_t max)
{
	EVP_PKEY_CTX *c = EVP_PKEY_CTX_new(k, NULL);
	size_t len = max;

	if (!c || EVP_PKEY_sign_init(c) <= 0 || EVP_PKEY_CTX_set_rsa_padding(c, RSA_PKCS1_PADDING) <= 0 ||
	    EVP_PKEY_CTX_set_signature_md(c, EVP_sha256()) <= 0 || EVP_PKEY_sign(c, sig, &len, digest, 32) <= 0)
		die("RSA signing failed (is it a private key?)");
	EVP_PKEY_CTX_free(c);
	return len;
}

#endif
