// SPDX-License-Identifier: MIT
/*
 * Sign the configurations of a FIT image (.itb) for NanoBoot verified boot.
 *
 *   nbsign --key keys/prod.pem [--rollback N] [--conf NAME] image.itb
 *
 * For every configuration a 'signature' node is added:
 *
 *   /configurations/<conf>/signature { algo = "sha256,rsa2048"; key-name-hint; value; }
 *
 * The RSA (PKCS#1 v1.5, SHA-256) signature covers the configuration name, its
 * rollback-index and, for each of kernel / fdt / ramdisk: image name, type,
 * compression, load address, entry address and the SHA-256 of the image data.
 * This is exactly what common/fit.c:fit_verify() recomputes on the target.
 */
#include <getopt.h>
#include <libfdt.h>
#include "host.h"

const char *progname = "nbsign";

static void put_be(uint8_t *p, uint64_t v, int bytes)
{
	for (int i = 0; i < bytes; i++)
		p[i] = v >> (8 * (bytes - 1 - i));
}

/* String property without its trailing NULs; "" if absent. */
static const char *str_prop(const void *fit, int node, const char *name)
{
	int len;
	const char *p = fdt_getprop(fit, node, name, &len);

	return p && len > 0 && !p[len - 1] ? p : "";
}

static uint64_t addr_prop(const void *fit, int node, const char *name)
{
	int len;
	const uint8_t *p = fdt_getprop(fit, node, name, &len);
	uint64_t v = 0;

	if (!p || (len != 4 && len != 8))
		return ~0ULL;
	for (int i = 0; i < len; i++)
		v = v << 8 | p[i];
	return v;
}

/* Must stay byte-for-byte in sync with fit_verify() in common/fit.c. */
static void conf_digest(const void *fit, int conf, const char *name, uint32_t rollback, uint8_t out[32])
{
	static const char *const roles[] = { "kernel", "fdt", "ramdisk" };
	int images = fdt_path_offset(fit, "/images");
	EVP_MD_CTX *h = EVP_MD_CTX_new();
	uint8_t b[16];

	EVP_DigestInit_ex(h, EVP_sha256(), NULL);
	EVP_DigestUpdate(h, "NBFIT1", 7);
	EVP_DigestUpdate(h, name, strlen(name) + 1);
	put_be(b, rollback, 4);
	EVP_DigestUpdate(h, b, 4);
	for (int r = 0; r < 3; r++) {
		const char *img_name = str_prop(fit, conf, roles[r]), *s;
		const void *data;
		uint8_t sha[32];
		int img, len;

		EVP_DigestUpdate(h, roles[r], strlen(roles[r]) + 1);
		b[0] = *img_name ? 1 : 0;
		EVP_DigestUpdate(h, b, 1);
		if (!*img_name)
			continue;
		img = fdt_subnode_offset(fit, images, img_name);
		if (img < 0)
			die("configuration '%s' references missing image '%s'", name, img_name);
		data = fdt_getprop(fit, img, "data", &len);
		if (!data)
			die("image '%s' has no embedded data (do not use mkimage -E)", img_name);
		EVP_DigestUpdate(h, img_name, strlen(img_name) + 1);
		s = str_prop(fit, img, "type");
		EVP_DigestUpdate(h, s, strlen(s) + 1);
		s = str_prop(fit, img, "compression");
		EVP_DigestUpdate(h, s, strlen(s) + 1);
		put_be(b, addr_prop(fit, img, "load"), 8);
		put_be(b + 8, addr_prop(fit, img, "entry"), 8);
		EVP_DigestUpdate(h, b, 16);
		SHA256(data, len, sha);
		EVP_DigestUpdate(h, sha, 32);
	}
	EVP_DigestFinal_ex(h, out, NULL);
	EVP_MD_CTX_free(h);
}

#define CHECK(call) do { int e_ = (call); if (e_ < 0) die("device tree update failed: %s", fdt_strerror(e_)); } while (0)

static int conf_offset(const void *fit, const char *name)
{
	int confs = fdt_path_offset(fit, "/configurations");
	int node = confs < 0 ? confs : fdt_subnode_offset(fit, confs, name);

	if (node < 0)
		die("no configuration '%s' in the FIT image", name);
	return node;
}

static void sign_conf(void *fit, const char *name, EVP_PKEY *key, const char *hint, long rollback)
{
	uint8_t digest[32], sig[512];
	char algo[32];
	size_t siglen;
	int node, len;

	if (rollback >= 0) {
		CHECK(fdt_setprop_u32(fit, conf_offset(fit, name), "rollback-index", rollback));
	} else {
		const uint8_t *p = fdt_getprop(fit, conf_offset(fit, name), "rollback-index", &len);

		rollback = p && len == 4 ? (long)((uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]) : 0;
	}
	conf_digest(fit, conf_offset(fit, name), name, rollback, digest);
	siglen = rsa_sign(key, digest, sig, sizeof(sig));
	snprintf(algo, sizeof(algo), "sha256,rsa%zu", siglen * 8);

	node = fdt_subnode_offset(fit, conf_offset(fit, name), "signature");
	if (node < 0)
		CHECK(fdt_add_subnode(fit, conf_offset(fit, name), "signature"));
#define SIG_NODE fdt_subnode_offset(fit, conf_offset(fit, name), "signature")
	CHECK(fdt_setprop_string(fit, SIG_NODE, "algo", algo));
	CHECK(fdt_setprop_string(fit, SIG_NODE, "key-name-hint", hint));
	CHECK(fdt_setprop(fit, SIG_NODE, "value", sig, siglen));
	printf("signed /configurations/%s (rsa%zu, rollback-index %ld)\n", name, siglen * 8, rollback);
}

int main(int argc, char **argv)
{
	static const struct option opts[] = {
		{ "key", 1, 0, 'k' }, { "rollback", 1, 0, 'r' }, { "conf", 1, 0, 'c' }, { 0 }
	};
	const char *key_path = NULL, *confs[64];
	int nconf = 0, c, node;
	long rollback = -1;
	size_t len, max;
	uint8_t *blob;
	char hint[64];
	EVP_PKEY *key;
	void *fit;

	while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
		if (c == 'k')
			key_path = optarg;
		else if (c == 'r')
			rollback = num(optarg);
		else if (c == 'c' && nconf < 64)
			confs[nconf++] = optarg;
		else
			key_path = NULL, optind = argc;
	}
	if (!key_path || optind + 1 != argc) {
		fprintf(stderr, "usage: nbsign --key KEY.pem [--rollback N] [--conf NAME ...] image.itb\n");
		return 1;
	}
	key = load_key(key_path);
	key_name(key_path, hint, sizeof(hint));
	blob = read_file(argv[optind], &len);
	if (len < sizeof(struct fdt_header) || fdt_check_header(blob))
		die("%s is not a FIT/device tree blob", argv[optind]);
	max = len + 8192;
	fit = malloc(max);
	CHECK(fdt_open_into(blob, fit, max));

	if (!nconf) { /* default: every configuration (names stay valid, node offsets do not) */
		int parent = fdt_path_offset(fit, "/configurations");

		if (parent < 0)
			die("the FIT image has no /configurations node");
		fdt_for_each_subnode(node, fit, parent)
			if (nconf < 64)
				confs[nconf++] = strdup(fdt_get_name(fit, node, NULL));
	}
	for (int i = 0; i < nconf; i++)
		sign_conf(fit, confs[i], key, hint, rollback);
	CHECK(fdt_pack(fit));
	write_file(argv[optind], fit, fdt_totalsize(fit));
	return 0;
}
