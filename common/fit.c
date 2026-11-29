// SPDX-License-Identifier: MIT
/* FIT (flattened image tree, .itb) parsing and verification. */
#include <nanoboot.h>

static int get_image(const void *fit, int conf, const char *role, struct fit_image *img)
{
	const char *name = fdt_getstr(fit, conf, role), *comp;
	int images = fdt_path_offset(fit, "/images"), len;

	if (!name)
		return 1; /* not referenced by this configuration */
	img->name = name;
	img->node = fdt_subnode(fit, images, name);
	if (images < 0 || img->node < 0) {
		err("FIT: image '%s' missing\n", name);
		return -1;
	}
	img->data = fdt_getprop(fit, img->node, "data", &len);
	if (!img->data || len <= 0) {
		err("FIT: image '%s' has no embedded data (external data is not supported)\n", name);
		return -1;
	}
	img->size = len;
	comp = fdt_getstr(fit, img->node, "compression");
	/* only the kernel is decompressed here; Linux unpacks its own initramfs */
	img->gzip = IS_ENABLED(CONFIG_GZIP) && comp && !strcmp(comp, "gzip") && !strcmp(role, "kernel");
	if (comp && strcmp(comp, "none") && !img->gzip) {
		err("FIT: image '%s': compression '%s' is not supported\n", name, comp);
		return -1;
	}
	img->has_load = !fdt_get_addr(fit, img->node, "load", &img->load);
	img->has_entry = !fdt_get_addr(fit, img->node, "entry", &img->entry);
	return 0;
}

/* Pick the configuration whose "compatible" matches this board (and revision). */
static int best_conf(const void *fit, int confs)
{
#ifdef CONFIG_FIT_BEST_MATCH
	const char *rev = env_get("board_rev");

	for (int pass = 0; pass < 2; pass++) {
		const char *want = pass ? board_compatible() : rev;

		if (!want)
			continue;
		for (int n = fdt_first_subnode(fit, confs); n >= 0; n = fdt_next_subnode(fit, n))
			if (fdt_compatible(fit, n, want))
				return n;
	}
#endif
	return -1;
}

int fit_open(const void *fit, ulong len, const char *conf_name, struct fit_conf *c)
{
	int confs, rc;

	memset(c, 0, sizeof(*c));
	if (fdt_check(fit) || fdt_totalsize(fit) > len) {
		err("FIT: bad or truncated image\n");
		return -1;
	}
	confs = fdt_path_offset(fit, "/configurations");
	if (confs < 0) {
		err("FIT: no /configurations\n");
		return -1;
	}
	if (!conf_name)
		conf_name = env_get("fit_conf");
	if (conf_name) {
		c->node = fdt_subnode(fit, confs, conf_name);
	} else {
		c->node = best_conf(fit, confs);
		if (c->node < 0 && (conf_name = fdt_getstr(fit, confs, "default")))
			c->node = fdt_subnode(fit, confs, conf_name);
	}
	if (c->node < 0) {
		err("FIT: configuration '%s' not found\n", conf_name ? conf_name : "(default)");
		return -1;
	}
	c->fit = fit;
	c->name = fdt_node_name(fit, c->node);
	fdt_get_u32(fit, c->node, "rollback-index", &c->rollback);
	if (get_image(fit, c->node, "kernel", &c->kernel)) {
		err("FIT: configuration '%s' has no usable kernel\n", c->name);
		return -1;
	}
	rc = get_image(fit, c->node, "fdt", &c->fdt);
	if (rc < 0)
		return -1;
	c->has_fdt = rc == 0;
	rc = get_image(fit, c->node, "ramdisk", &c->ramdisk);
	if (rc < 0)
		return -1;
	c->has_ramdisk = rc == 0;
	return 0;
}

/* Check every hash-N subnode of an image; remember the SHA-256 for signing. */
static int check_hashes(const void *fit, struct fit_image *img)
{
	sha256(img->data, img->size, img->sha);
	for (int n = fdt_first_subnode(fit, img->node); n >= 0; n = fdt_next_subnode(fit, n)) {
		const char *algo = fdt_getstr(fit, n, "algo");
		const u8 *val;
		int len;
		bool ok;

		if (strncmp(fdt_node_name(fit, n), "hash", 4) || !algo)
			continue;
		val = fdt_getprop(fit, n, "value", &len);
		if (!strcmp(algo, "sha256"))
			ok = val && len == 32 && !memcmp(val, img->sha, 32);
		else if (!strcmp(algo, "crc32"))
			ok = val && len == 4 && get_be32(val) == crc32(0, img->data, img->size);
		else
			continue;
		if (!ok) {
			err("FIT: image '%s' %s mismatch (corrupt)\n", img->name, algo);
			return -1;
		}
	}
	return 0;
}

static void digest_image(struct sha256_ctx *s, const void *fit, const char *role,
			 const struct fit_image *img, bool present)
{
	static const char *const props[] = { "type", "compression" };
	u8 b[17];

	sha256_update(s, role, strlen(role) + 1);
	b[0] = present;
	sha256_update(s, b, 1);
	if (!present)
		return;
	sha256_update(s, img->name, strlen(img->name) + 1);
	for (unsigned i = 0; i < ARRAY_SIZE(props); i++) {
		const char *v = fdt_getstr(fit, img->node, props[i]);

		if (!v)
			v = "";
		sha256_update(s, v, strlen(v) + 1);
	}
	put_be64(b, img->has_load ? img->load : ~0ULL);
	put_be64(b + 8, img->has_entry ? img->entry : ~0ULL);
	sha256_update(s, b, 16);
	sha256_update(s, img->sha, 32);
}

/*
 * Configuration signature (written by tools/bin/nbsign):
 *   /configurations/<conf>/signature { algo = "sha256,rsaNNNN"; value = <...>; }
 * It covers the configuration name, rollback index and, for the kernel, fdt
 * and ramdisk it references: name, type, compression, load, entry and the
 * SHA-256 of the data. Images cannot be mixed and matched between FITs.
 */
int fit_verify(struct fit_conf *c)
{
	const void *fit = c->fit;
	struct sha256_ctx s;
	u8 hash[32], b[4];
	const u8 *sig;
	int node, len, rc = -1;

	if (check_hashes(fit, &c->kernel) || (c->has_fdt && check_hashes(fit, &c->fdt)) ||
	    (c->has_ramdisk && check_hashes(fit, &c->ramdisk)))
		return -1;

	sha256_init(&s);
	sha256_update(&s, "NBFIT1", 7);
	sha256_update(&s, c->name, strlen(c->name) + 1);
	put_be32(b, c->rollback);
	sha256_update(&s, b, 4);
	digest_image(&s, fit, "kernel", &c->kernel, true);
	digest_image(&s, fit, "fdt", &c->fdt, c->has_fdt);
	digest_image(&s, fit, "ramdisk", &c->ramdisk, c->has_ramdisk);
	sha256_final(&s, hash);

	node = fdt_subnode(fit, c->node, "signature");
	sig = node >= 0 ? fdt_getprop(fit, node, "value", &len) : NULL;
	if (sig && len > 0)
		rc = secure_verify(hash, sig, len);
	c->signature_ok = rc == 0;
	return secure_policy(rc, "FIT configuration");
}

void fit_print(const void *fit)
{
	int images, confs;

	if (fdt_check(fit)) {
		printf("not a FIT image\n");
		return;
	}
	images = fdt_path_offset(fit, "/images");
	confs = fdt_path_offset(fit, "/configurations");
	printf("FIT: %s (%u bytes)\n", fdt_getstr(fit, 0, "description") ?: "", fdt_totalsize(fit));
	for (int n = fdt_first_subnode(fit, images); n >= 0; n = fdt_next_subnode(fit, n)) {
		int len;

		fdt_getprop(fit, n, "data", &len);
		printf("  image %-12s %-10s %d bytes\n", fdt_node_name(fit, n),
		       fdt_getstr(fit, n, "type") ?: "?", len);
	}
	for (int n = fdt_first_subnode(fit, confs); n >= 0; n = fdt_next_subnode(fit, n)) {
		u32 rb = 0;

		fdt_get_u32(fit, n, "rollback-index", &rb);
		printf("  conf  %-12s kernel=%s fdt=%s ramdisk=%s rollback=%u %s\n", fdt_node_name(fit, n),
		       fdt_getstr(fit, n, "kernel") ?: "-", fdt_getstr(fit, n, "fdt") ?: "-",
		       fdt_getstr(fit, n, "ramdisk") ?: "-", rb,
		       fdt_subnode(fit, n, "signature") >= 0 ? "signed" : "unsigned");
	}
	printf("  default: %s\n", fdt_getstr(fit, confs, "default") ?: "-");
}
