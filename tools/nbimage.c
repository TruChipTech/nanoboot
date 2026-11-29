// SPDX-License-Identifier: MIT
/*
 * Create / inspect NanoBoot image containers (struct nbimg_hdr).
 *
 *   nbimage create --type main     --load A --entry A [--key k.pem] -o out.img nanoboot.bin
 *   nbimage create --type firmware --load A --entry A [--key k.pem] -o sbi.img fw_dynamic.bin
 *   nbimage create --type falcon   --load A [--entry A] --dtb board.dtb --dtb-load A
 *                  [--rollback N] [--key k.pem] -o falcon.img Image
 *   nbimage info file.img
 */
#include <getopt.h>
#include "host.h"

const char *progname = "nbimage";

#define MAGIC 0x4d49424e
#define HDR_SIZE 1024
#define HDR_SIGNED 88 /* header bytes covered by the signature; sig[512] follows */

static const char *const types[] = { "?", "main", "falcon", "firmware" };

static void usage(void)
{
	fprintf(stderr,
		"usage: nbimage create --type main|falcon|firmware --load ADDR [--entry ADDR]\n"
		"                      [--dtb FILE --dtb-load ADDR] [--rollback N] [--key KEY.pem]\n"
		"                      -o OUT.img PAYLOAD\n"
		"       nbimage info FILE.img\n");
	exit(1);
}

static uint8_t *read_padded(const char *path, size_t *len)
{
	uint8_t *d = read_file(path, len); /* read_file() leaves zeroed slack behind the data */

	*len = (*len + 7) & ~(size_t)7;
	return d;
}

static void create(int argc, char **argv)
{
	static const struct option opts[] = {
		{ "type", 1, 0, 't' }, { "load", 1, 0, 'l' }, { "entry", 1, 0, 'e' }, { "dtb", 1, 0, 'd' },
		{ "dtb-load", 1, 0, 'D' }, { "rollback", 1, 0, 'r' }, { "key", 1, 0, 'k' }, { "output", 1, 0, 'o' },
		{ 0 }
	};
	const char *dtb_path = NULL, *key = NULL, *out = NULL;
	uint64_t load = 0, entry = 0, dtb_load = 0;
	int type = 0, have_load = 0, have_entry = 0, c;
	uint32_t rollback = 0, siglen = 0;
	uint8_t hdr[HDR_SIZE] = { 0 }, *payload, *dtb = NULL;
	size_t size, size2 = 0;
	EVP_MD_CTX *sha = EVP_MD_CTX_new();
	FILE *f;

	while ((c = getopt_long(argc, argv, "o:", opts, NULL)) != -1) {
		switch (c) {
		case 't':
			for (type = 3; type && strcmp(optarg, types[type]); type--)
				;
			if (!type)
				die("unknown image type '%s'", optarg);
			break;
		case 'l': load = num(optarg), have_load = 1; break;
		case 'e': entry = num(optarg), have_entry = 1; break;
		case 'd': dtb_path = optarg; break;
		case 'D': dtb_load = num(optarg); break;
		case 'r': rollback = num(optarg); break;
		case 'k': key = optarg; break;
		case 'o': out = optarg; break;
		default: usage();
		}
	}
	if (!type || !have_load || !out || optind + 1 != argc)
		usage();
	if (type == 2 && !dtb_path)
		die("falcon images need --dtb and --dtb-load");
	payload = read_padded(argv[optind], &size);
	if (dtb_path)
		dtb = read_padded(dtb_path, &size2);

	put_le32(hdr, MAGIC);
	put_le32(hdr + 4, HDR_SIZE);
	put_le32(hdr + 8, type);
	put_le32(hdr + 12, key ? 1 : 0);
	put_le64(hdr + 16, load);
	put_le64(hdr + 24, have_entry ? entry : load);
	put_le64(hdr + 32, dtb_load);
	put_le32(hdr + 40, size);
	put_le32(hdr + 44, size2);
	put_le32(hdr + 48, rollback);
	EVP_DigestInit_ex(sha, EVP_sha256(), NULL);
	EVP_DigestUpdate(sha, payload, size);
	if (dtb)
		EVP_DigestUpdate(sha, dtb, size2);
	EVP_DigestFinal_ex(sha, hdr + 56, NULL);
	if (key) {
		EVP_PKEY *k = load_key(key);
		uint8_t digest[32];

		siglen = EVP_PKEY_get_size(k);
		put_le32(hdr + 52, siglen);
		SHA256(hdr, HDR_SIGNED, digest);
		rsa_sign(k, digest, hdr + HDR_SIGNED, 512);
	}
	f = fopen(out, "wb");
	if (!f || fwrite(hdr, 1, HDR_SIZE, f) != HDR_SIZE || fwrite(payload, 1, size, f) != size ||
	    (dtb && fwrite(dtb, 1, size2, f) != size2) || fclose(f))
		die("cannot write %s", out);
}

static void info(const char *path)
{
	size_t len;
	uint8_t *d = read_file(path, &len), sha[32];
	uint32_t hsz, type, size, size2;

	if (len < HDR_SIZE || get_le32(d) != MAGIC)
		die("not a NanoBoot image");
	hsz = get_le32(d + 4), type = get_le32(d + 8), size = get_le32(d + 40), size2 = get_le32(d + 44);
	printf("type      %s\n", types[type <= 3 ? type : 0]);
	printf("signed    %s (%u bit)\n", get_le32(d + 12) & 1 ? "yes" : "no", get_le32(d + 52) * 8);
	printf("load      0x%llx\nentry     0x%llx\n", (unsigned long long)get_le64(d + 16),
	       (unsigned long long)get_le64(d + 24));
	printf("payload   %u bytes\ndtb       %u bytes @ 0x%llx\nrollback  %u\n", size, size2,
	       (unsigned long long)get_le64(d + 32), get_le32(d + 48));
	printf("sha256    ");
	for (int i = 0; i < 32; i++)
		printf("%02x", d[56 + i]);
	if ((uint64_t)hsz + size + size2 > len) {
		printf(" (TRUNCATED)\n");
		return;
	}
	SHA256(d + hsz, (size_t)size + size2, sha);
	printf(" (%s)\n", memcmp(sha, d + 56, 32) ? "MISMATCH" : "ok");
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "create"))
		create(argc - 1, argv + 1);
	else if (argc == 3 && !strcmp(argv[1], "info"))
		info(argv[2]);
	else
		usage();
	return 0;
}
