// SPDX-License-Identifier: MIT
#include <nanoboot.h>

struct out {
	char *buf;
	size_t n, pos;
};

static void emit(struct out *o, char c)
{
	if (!o->buf)
		putc(c);
	else if (o->pos + 1 < o->n)
		o->buf[o->pos] = c;
	o->pos++;
}

static void emit_num(struct out *o, u64 v, int base, int width, char pad, bool neg, bool upper)
{
	char tmp[24];
	int i = 0;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	do {
		tmp[i++] = digits[v % base];
		v /= base;
	} while (v);
	if (neg && pad == '0') {
		emit(o, '-');
		width--;
	} else if (neg) {
		tmp[i++] = '-';
	}
	while (width-- > i)
		emit(o, pad);
	while (i--)
		emit(o, tmp[i]);
}

static int do_printf(struct out *o, const char *fmt, va_list ap)
{
	for (; *fmt; fmt++) {
		int width = 0, lng = 0, prec = -1;
		char pad = ' ';
		bool left = false;

		if (*fmt != '%') {
			emit(o, *fmt);
			continue;
		}
		fmt++;
		if (*fmt == '-') {
			left = true;
			fmt++;
		}
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9')
			width = width * 10 + *fmt++ - '0';
		if (*fmt == '.') {
			prec = 0;
			fmt++;
			if (*fmt == '*') {
				prec = va_arg(ap, int);
				fmt++;
			}
			while (*fmt >= '0' && *fmt <= '9')
				prec = prec * 10 + *fmt++ - '0';
		}
		while (*fmt == 'l' || *fmt == 'z') {
			lng += (*fmt == 'z') ? (sizeof(size_t) > 4 ? 2 : 1) : 1;
			fmt++;
		}
		switch (*fmt) {
		case 'd': {
			s64 v = lng >= 2 ? va_arg(ap, s64) : lng ? va_arg(ap, long) : va_arg(ap, int);

			emit_num(o, v < 0 ? -(u64)v : (u64)v, 10, width, pad, v < 0, false);
			break;
		}
		case 'u':
		case 'x':
		case 'X': {
			u64 v = lng >= 2 ? va_arg(ap, u64) : lng ? va_arg(ap, ulong) : va_arg(ap, unsigned);

			emit_num(o, v, *fmt == 'u' ? 10 : 16, width, pad, false, *fmt == 'X');
			break;
		}
		case 'p':
			emit_num(o, (ulong)va_arg(ap, void *), 16, sizeof(ulong) * 2, '0', false, false);
			break;
		case 's': {
			const char *s = va_arg(ap, const char *);
			int l = 0;

			if (!s)
				s = "(null)";
			while (s[l] && (prec < 0 || l < prec))
				l++;
			for (int i = l; !left && i < width; i++)
				emit(o, ' ');
			for (int i = 0; i < l; i++)
				emit(o, s[i]);
			for (int i = l; left && i < width; i++)
				emit(o, ' ');
			break;
		}
		case 'c':
			emit(o, va_arg(ap, int));
			break;
		case 0:
			return o->pos;
		default:
			emit(o, *fmt);
		}
	}
	return o->pos;
}

int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap)
{
	struct out o = { buf, n, 0 };

	do_printf(&o, fmt, ap);
	if (n)
		buf[MIN(o.pos, n - 1)] = 0;
	return o.pos;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
	va_list ap;
	int r;

	va_start(ap, fmt);
	r = vsnprintf(buf, n, fmt, ap);
	va_end(ap);
	return r;
}

int printf(const char *fmt, ...)
{
	struct out o = { NULL, 0, 0 };
	va_list ap;

	va_start(ap, fmt);
	do_printf(&o, fmt, ap);
	va_end(ap);
	return o.pos;
}

void putc(char c)
{
	if (c == '\n')
		serial_putc('\r');
	serial_putc(c);
}

void puts(const char *s)
{
	while (*s)
		putc(*s++);
}

void hexdump_line(const u8 *p, int n)
{
	for (int i = 0; i < n; i++)
		printf("%02x", p[i]);
}

/* ---- time helpers built on the architecture timer ---- */
u64 time_us(void)
{
	u64 hz = arch_timer_hz(), t = arch_timer_ticks();

	return (t / hz) * 1000000 + (t % hz) * 1000000 / hz;
}

void udelay(u32 us)
{
	u64 end = time_us() + us;

	while (time_us() < end)
		;
}

void mdelay(u32 ms)
{
	while (ms--) {
		udelay(1000);
		if ((ms & 0x3f) == 0)
			wdt_kick();
	}
}

int serial_getc_timeout(u32 ms)
{
	u64 end = time_us() + (u64)ms * 1000;

	do {
		if (serial_tstc())
			return serial_getc();
	} while (time_us() < end);
	return -1;
}

void NORETURN hang(void)
{
	puts("### halted ###\n");
	for (;;)
		;
}
