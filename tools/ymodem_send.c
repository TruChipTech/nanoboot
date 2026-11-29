// SPDX-License-Identifier: MIT
/*
 * Send one file with YMODEM (1K blocks, CRC-16) - for NanoBoot recovery / loady.
 *
 *   ymodem_send --port /dev/ttyUSB0 [--baud 115200] image.itb     real board
 *   ymodem_send --socket /tmp/serial.sock image.itb               QEMU -serial unix:...
 *
 * Any YMODEM sender works too, e.g.
 *   sb --ymodem image.itb < /dev/ttyUSB0 > /dev/ttyUSB0
 */
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>
#include "host.h"
#include "ymodem.h"

const char *progname = "ymodem_send";

static int fd_read_byte(void *ctx, int timeout_ms)
{
	struct pollfd p = { .fd = *(int *)ctx, .events = POLLIN };
	uint8_t b;

	if (poll(&p, 1, timeout_ms) <= 0 || read(p.fd, &b, 1) != 1)
		return -1;
	return b;
}

static int fd_write(void *ctx, const uint8_t *data, size_t len)
{
	struct pollfd p = { .fd = *(int *)ctx, .events = POLLOUT };

	while (len) {
		ssize_t n;

		if (poll(&p, 1, 5000) <= 0 || (n = write(p.fd, data, len)) <= 0)
			return -1;
		data += n;
		len -= n;
	}
	return 0;
}

static void progress(size_t done, size_t total)
{
	fprintf(stderr, "\r%3zu%%  %zu/%zu bytes", 100 * done / total, done, total);
}

static int open_tty(const char *port, int baud)
{
	static const struct { int baud; speed_t speed; } speeds[] = {
		{ 9600, B9600 }, { 19200, B19200 }, { 38400, B38400 }, { 57600, B57600 }, { 115200, B115200 },
		{ 230400, B230400 }, { 460800, B460800 }, { 921600, B921600 }, { 1000000, B1000000 },
		{ 1500000, B1500000 }, { 2000000, B2000000 }, { 3000000, B3000000 },
	};
	int fd = open(port, O_RDWR | O_NOCTTY);
	struct termios t;
	speed_t speed = 0;

	for (size_t i = 0; i < sizeof(speeds) / sizeof(speeds[0]); i++)
		if (speeds[i].baud == baud)
			speed = speeds[i].speed;
	if (!speed)
		die("unsupported baud rate %d", baud);
	if (fd < 0 || tcgetattr(fd, &t))
		die("cannot open serial port %s", port);
	cfmakeraw(&t);
	t.c_cflag = CS8 | CREAD | CLOCAL;
	cfsetispeed(&t, speed);
	cfsetospeed(&t, speed);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	if (tcsetattr(fd, TCSANOW, &t))
		die("cannot configure serial port %s", port);
	return fd;
}

int main(int argc, char **argv)
{
	static const struct option opts[] = { { "port", 1, 0, 'p' }, { "socket", 1, 0, 's' }, { "baud", 1, 0, 'b' }, { 0 } };
	const char *port = NULL, *sock = NULL, *err;
	struct ymodem_link link = { fd_read_byte, fd_write, progress, NULL };
	int baud = 115200, c, fd;
	uint8_t *data;
	size_t len;

	while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
		if (c == 'p')
			port = optarg;
		else if (c == 's')
			sock = optarg;
		else if (c == 'b')
			baud = atoi(optarg);
		else
			optind = argc;
	}
	if (!port == !sock || optind + 1 != argc) {
		fprintf(stderr, "usage: ymodem_send --port /dev/ttyUSB0 [--baud 115200] FILE\n"
				"       ymodem_send --socket /tmp/serial.sock FILE      (QEMU -serial unix:...)\n");
		return 1;
	}
	if (port) {
		fd = open_tty(port, baud);
	} else {
		struct sockaddr_un a = { .sun_family = AF_UNIX };

		snprintf(a.sun_path, sizeof(a.sun_path), "%s", sock);
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)))
			die("cannot connect to %s", sock);
	}
	link.ctx = &fd;
	data = read_file(argv[optind], &len);
	err = ymodem_send(&link, argv[optind], data, len, 60000);
	if (err)
		die("%s", err);
	fprintf(stderr, "\ndone\n");
	return 0;
}
