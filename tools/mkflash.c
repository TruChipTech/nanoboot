// SPDX-License-Identifier: MIT
/*
 * Assemble a boot flash image from partition contents.
 *
 *   mkflash --board board/qemu-virt/board.h --size 64M -o flash.img \
 *       spl=spl.bin nanoboot=nanoboot.img slot_a=a.itb [sbi=sbi.img] \
 *       [--env key=value ...] [--otp-key keys/prod.pem] [--otp-secure] [--otp-rollback N]
 *
 * Partition offsets are read from the PART_*_OFF definitions in the board header,
 * so the tool always matches the bootloader. Unwritten flash is 0xFF (erased).
 */
#include <ctype.h>
#include <getopt.h>
#include "host.h"

const char *progname = "mkflash";

#define MAX_PARTS 32

static struct part {
	char name[32];
	uint64_t off, size;
} parts[MAX_PARTS];
static int nparts;
static uint64_t part_end, env_size;

static int by_offset(const void *a, const void *b)
{
	const struct part *x = a, *y = b;

	return x->off < y->off ? -1 : x->off > y->off;
}

static void layout(const char *header)
{
	FILE *f = fopen(header, "r");
	char line[256], name[64];
	unsigned long long v;

	if (!f)
		die("cannot read board header %s", header);
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "#define PART_END %llx", &v) == 1) {
			part_end = v;
		} else if (sscanf(line, "#define BOARD_ENV_SIZE %llx", &v) == 1) {
			env_size = v;
		} else if (sscanf(line, "#define PART_%63s %llx", name, &v) == 2 && nparts < MAX_PARTS) {
			size_t n = strlen(name);

			if (n < 5 || n > 30 || strcmp(name + n - 4, "_OFF"))
				continue;
			name[n - 4] = 0;
			for (char *p = name; *p; p++)
				*p = tolower((unsigned char)*p);
			strcpy(parts[nparts].name, strcmp(name, "main") ? name : "nanoboot");
			parts[nparts++].off = v;
		}
	}
	fclose(f);
	if (!nparts || !part_end || !env_size)
		die("%s: PART_*_OFF, PART_END or BOARD_ENV_SIZE definitions missing", header);
	qsort(parts, nparts, sizeof(parts[0]), by_offset);
	for (int i = 0; i < nparts; i++)
		parts[i].size = (i + 1 < nparts ? parts[i + 1].off : part_end) - parts[i].off;
}

static uint32_t crc32(const uint8_t *p, size_t len)
{
	uint32_t crc = ~0U;

	while (len--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
	}
	return ~crc;
}

static uint8_t *img;
static uint64_t img_size;
static int update;

static void put(const char *name, const uint8_t *data, size_t len)
{
	for (int i = 0; i < nparts; i++) {
		struct part *p = &parts[i];

		if (strcmp(p->name, name))
			continue;
		if (len > p->size)
			die("%s is %zu bytes, partition holds %llu", name, len, (unsigned long long)p->size);
		if (p->off + p->size > img_size)
			die("partition '%s' does not fit into a %llu byte image", name, (unsigned long long)img_size);
		if (update)
			memset(img + p->off, 0xff, p->size);
		memcpy(img + p->off, data, len);
		return;
	}
	fprintf(stderr, "mkflash: unknown partition '%s' (have:", name);
	for (int i = 0; i < nparts; i++)
		fprintf(stderr, " %s", parts[i].name);
	fprintf(stderr, ")\n");
	exit(1);
}

int main(int argc, char **argv)
{
	static const struct option opts[] = {
		{ "board", 1, 0, 'b' }, { "size", 1, 0, 's' }, { "output", 1, 0, 'o' }, { "env", 1, 0, 'e' },
		{ "otp-key", 1, 0, 'k' }, { "otp-secure", 0, 0, 'S' }, { "otp-rollback", 1, 0, 'r' },
		{ "update", 0, 0, 'u' }, { 0 }
	};
	const char *board = NULL, *out = NULL, *otp_key = NULL, *env[256];
	int nenv = 0, otp_secure = 0, otp_rollback = 0, c;

	while ((c = getopt_long(argc, argv, "o:", opts, NULL)) != -1) {
		switch (c) {
		case 'b': board = optarg; break;
		case 's': img_size = num(optarg); break;
		case 'o': out = optarg; break;
		case 'e':
			if (nenv < 256)
				env[nenv++] = optarg;
			break;
		case 'k': otp_key = optarg; break;
		case 'S': otp_secure = 1; break;
		case 'r': otp_rollback = num(optarg); break;
		case 'u': update = 1; break;
		default: board = NULL, optind = argc;
		}
	}
	if (!board || !out || (!img_size && !update)) {
		fprintf(stderr,
			"usage: mkflash --board BOARD.h --size SIZE -o FLASH.img [PART=FILE ...]\n"
			"               [--env KEY=VALUE ...] [--otp-key KEY.pem] [--otp-secure]\n"
			"               [--otp-rollback N] [--update]\n");
		return 1;
	}
	layout(board);
	if (update) {
		size_t len;

		img = read_file(out, &len);
		img_size = len;
	} else {
		img = malloc(img_size);
		if (!img)
			die("out of memory");
		memset(img, 0xff, img_size);
	}

	for (; optind < argc; optind++) {
		char name[64], *eq = strchr(argv[optind], '=');
		uint8_t *data;
		size_t len;

		if (!eq || eq == argv[optind] || (size_t)(eq - argv[optind]) >= sizeof(name))
			die("'%s': expected PART=FILE", argv[optind]);
		memcpy(name, argv[optind], eq - argv[optind]);
		name[eq - argv[optind]] = 0;
		data = read_file(eq + 1, &len);
		put(name, data, len);
		free(data);
	}
	if (nenv) { /* U-Boot redundant environment: crc32, active flag, "key=value\0"... "\0" */
		uint8_t *blob = calloc(1, env_size);
		size_t pos = 5;

		for (int i = 0; i < nenv; i++) {
			size_t n = strlen(env[i]) + 1;

			if (pos + n + 1 > env_size)
				die("environment does not fit into %llu bytes", (unsigned long long)env_size);
			memcpy(blob + pos, env[i], n);
			pos += n;
		}
		put_le32(blob, crc32(blob + 5, env_size - 5));
		blob[4] = 1;
		put("env", blob, env_size);
	}
	if (otp_key || otp_secure || otp_rollback) { /* emulated fuses: programmed bits are 0 */
		uint8_t otp[0x41], hash[32];

		memset(otp, 0xff, sizeof(otp));
		if (otp_key) {
			key_hash(load_key(otp_key), hash);
			for (int i = 0; i < 32; i++)
				otp[i] = ~hash[i];
			otp[0x40] &= ~1;
		}
		if (otp_secure)
			otp[0x40] &= ~2;
		if (otp_rollback > 256)
			die("rollback counter is limited to 256");
		for (int i = 0; i < otp_rollback; i++)
			otp[0x20 + i / 8] &= ~(1 << (i % 8));
		put("otp", otp, sizeof(otp));
	}
	write_file(out, img, img_size);
	return 0;
}
