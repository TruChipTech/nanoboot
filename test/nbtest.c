// SPDX-License-Identifier: MIT
/*
 * Host helper of the NanoBoot test-suite (test/run_tests.sh).
 *
 *   nbtest con <socket> <log> <dir> [-v]   drive a QEMU serial console (see below)
 *   nbtest blob <file> <size> <seed>       write a pseudo-random file, print its crc32
 *   nbtest xor <file> <offset> <mask>      flip bits of one byte in a file
 *
 * 'con' connects to the unix socket of a QEMU serial port, appends everything
 * the guest prints to <log> and executes commands read from stdin, answering
 * each with one line ("OK" or "FAIL <reason>") on stdout:
 *
 *   expect <seconds> <regex>         wait for a POSIX extended regex; the text before the
 *                                    match goes to <dir>/before, the match to <dir>/match
 *   hold <seconds> <hex> <regex>     keep sending the bytes <hex> until <regex> shows up
 *   send <hex>                       send bytes
 *   ymodem <file>                    send a file with YMODEM
 *   waitexit <seconds>               wait until QEMU closes the console (power off)
 *   quit
 */
#include <errno.h>
#include <poll.h>
#include <regex.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "../tools/ymodem.h"

static int sock = -1, eof, verbose;
static FILE *logf;
static const char *dir;
static char *buf;		/* console output not yet consumed by expect, NUL terminated */
static size_t start, len, cap;	/* valid data is buf[start .. len) */

static int pump(int timeout_ms)
{
	struct pollfd p = { .fd = sock, .events = POLLIN };
	ssize_t n;

	if (eof) {
		if (timeout_ms > 0)
			usleep(timeout_ms * 1000);
		return 0;
	}
	if (poll(&p, 1, timeout_ms) <= 0)
		return 0;
	if (start && start == len)
		start = len = 0;
	if (len + 65536 + 1 > cap) {
		memmove(buf, buf + start, len - start);
		len -= start;
		start = 0;
		if (len + 65536 + 1 > cap) {
			cap = (len + 65536 + 1) * 2;
			buf = realloc(buf, cap);
			if (!buf)
				exit(2);
		}
	}
	n = read(sock, buf + len, 65536);
	if (n <= 0) {
		if (n == 0 || errno != EINTR)
			eof = 1;
		return 0;
	}
	fwrite(buf + len, 1, n, logf);
	fflush(logf);
	if (verbose)
		fwrite(buf + len, 1, n, stderr);
	for (ssize_t i = 0; i < n; i++) /* keep the buffer a C string for regexec() */
		if (!buf[len + i])
			buf[len + i] = ' ';
	len += n;
	buf[len] = 0;
	return 1;
}

static int sock_write(void *ctx, const uint8_t *data, size_t n)
{
	struct pollfd p = { .fd = sock, .events = POLLOUT };

	(void)ctx;
	while (n) {
		ssize_t w;

		if (poll(&p, 1, 5000) <= 0 || (w = write(sock, data, n)) <= 0)
			return -1;
		data += w;
		n -= w;
	}
	return 0;
}

static int link_read_byte(void *ctx, int timeout_ms)
{
	(void)ctx;
	if (start == len)
		pump(timeout_ms);
	return start == len ? -1 : (uint8_t)buf[start++];
}

static void save(const char *name, const char *data, size_t n)
{
	char path[4096];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "wb");
	if (f) {
		fwrite(data, 1, n, f);
		fclose(f);
	}
}

static size_t unhex(const char *hex, uint8_t *out, size_t max)
{
	size_t n = 0;
	unsigned v;

	for (; n < max && sscanf(hex, "%2x", &v) == 1 && strlen(hex) >= 2; hex += 2)
		out[n++] = v;
	return n;
}

/* Wait for @pattern, optionally "holding a key". Returns the answer line. */
static const char *expect(double seconds, const char *pattern, const uint8_t *key, size_t keylen)
{
	static char err[256];
	long end = ym_now_ms() + (long)(seconds * 1000);
	regmatch_t m;
	regex_t rx;

	if (regcomp(&rx, pattern, REG_EXTENDED | REG_NEWLINE)) {
		snprintf(err, sizeof(err), "FAIL bad regex");
		return err;
	}
	for (;;) {
		const char *s = buf ? buf + start : "";
		long left;

		if (!regexec(&rx, s, 1, &m, 0)) {
			save("before", s, m.rm_so);
			save("match", s + m.rm_so, m.rm_eo - m.rm_so);
			start += m.rm_eo;
			regfree(&rx);
			return "OK";
		}
		left = end - ym_now_ms();
		if (left <= 0 || (eof && !pump(0))) {
			size_t n = strlen(s);

			save("tail", n > 1500 ? s + n - 1500 : s, n > 1500 ? 1500 : n);
			regfree(&rx);
			return left <= 0 ? "FAIL timeout" : "FAIL QEMU exited";
		}
		if (key) {
			if (sock_write(NULL, key, keylen)) {
				regfree(&rx);
				return "FAIL serial console does not accept input (guest not reading)";
			}
			pump(5);
		} else {
			pump(left < 200 ? left : 200);
		}
	}
}

static int console(int argc, char **argv)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	char *line = NULL;
	size_t linecap = 0;
	ssize_t n;
	int i;

	if (argc < 3)
		return 2;
	dir = argv[2];
	verbose = argc > 3 && !strcmp(argv[3], "-v");
	setvbuf(stdout, NULL, _IOLBF, 0);
	logf = fopen(argv[1], "ab");
	if (!logf) {
		puts("FAIL cannot open the log file");
		return 1;
	}
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", argv[0]);
	sock = socket(AF_UNIX, SOCK_STREAM, 0);
	for (i = 0; i < 100 && connect(sock, (struct sockaddr *)&a, sizeof(a)); i++)
		usleep(50000);
	if (i == 100) {
		puts("FAIL cannot connect to the QEMU serial socket");
		return 1;
	}
	puts("OK");

	while ((n = getline(&line, &linecap, stdin)) > 0) {
		char *arg, *rest = NULL;
		uint8_t bytes[256];
		size_t nbytes;

		if (line[n - 1] == '\n')
			line[n - 1] = 0;
		arg = strchr(line, ' ');
		if (arg)
			*arg++ = 0;
		else
			arg = line + strlen(line);
		if (!strcmp(line, "quit")) {
			break;
		} else if (!strcmp(line, "expect")) {
			double t = strtod(arg, &rest);

			puts(expect(t, *rest ? rest + 1 : rest, NULL, 0));
		} else if (!strcmp(line, "hold")) {
			double t = strtod(arg, &rest);
			char *pat = *rest ? strchr(rest + 1, ' ') : NULL;

			if (!pat) {
				puts("FAIL usage: hold <seconds> <hex> <regex>");
				continue;
			}
			*pat++ = 0;
			nbytes = unhex(rest + 1, bytes, sizeof(bytes));
			puts(expect(t, pat, bytes, nbytes));
		} else if (!strcmp(line, "send")) {
			nbytes = unhex(arg, bytes, sizeof(bytes));
			puts(sock_write(NULL, bytes, nbytes) ? "FAIL serial console does not accept input (guest not reading)" : "OK");
		} else if (!strcmp(line, "ymodem")) {
			struct ymodem_link link = { link_read_byte, sock_write, NULL, NULL };
			FILE *f = fopen(arg, "rb");
			uint8_t *data = NULL;
			const char *err;
			long size = 0;

			if (f && !fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 0) {
				rewind(f);
				data = malloc(size + 1);
				if (data && fread(data, 1, size, f) != (size_t)size)
					data = NULL;
			}
			if (f)
				fclose(f);
			if (!data) {
				puts("FAIL cannot read the file to send");
				continue;
			}
			err = ymodem_send(&link, arg, data, size, 60000);
			free(data);
			if (err)
				printf("FAIL ymodem: %s\n", err);
			else
				puts("OK");
		} else if (!strcmp(line, "waitexit")) {
			long end = ym_now_ms() + (long)(atof(arg) * 1000);

			while (!eof && ym_now_ms() < end)
				pump(100);
			puts(eof ? "OK" : "FAIL QEMU did not power off");
		} else {
			puts("FAIL unknown command");
		}
	}
	return 0;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n)
{
	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = crc >> 1 ^ (crc & 1 ? 0xedb88320 : 0);
	}
	return crc;
}

int main(int argc, char **argv)
{
	if (argc >= 5 && !strcmp(argv[1], "con"))
		return console(argc - 2, argv + 2);
	if (argc == 5 && !strcmp(argv[1], "blob")) { /* deterministic pseudo-random file */
		unsigned long size = strtoul(argv[3], NULL, 0);
		uint32_t x = strtoul(argv[4], NULL, 0), crc = ~0U;
		FILE *f = fopen(argv[2], "wb");

		if (!f)
			return 1;
		for (unsigned long done = 0; done < size; done += 4) {
			uint8_t b[4];
			size_t n = size - done < 4 ? size - done : 4;

			x = x * 1103515245 + 12345;
			b[0] = x, b[1] = x >> 8, b[2] = x >> 16, b[3] = x >> 24;
			fwrite(b, 1, n, f);
			crc = crc32_update(crc, b, n);
		}
		printf("%08x\n", ~crc);
		return fclose(f) ? 1 : 0;
	}
	if (argc == 5 && !strcmp(argv[1], "xor")) {
		FILE *f = fopen(argv[2], "r+b");
		int c;

		if (!f || fseek(f, strtol(argv[3], NULL, 0), SEEK_SET) || (c = fgetc(f)) == EOF)
			return 1;
		fseek(f, -1, SEEK_CUR);
		fputc(c ^ (int)strtol(argv[4], NULL, 0), f);
		return fclose(f) ? 1 : 0;
	}
	fprintf(stderr, "usage: nbtest con <socket> <log> <dir> [-v] | blob <file> <size> <seed> | xor <file> <offset> <mask>\n");
	return 2;
}
