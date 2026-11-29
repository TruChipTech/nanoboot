// SPDX-License-Identifier: MIT
#include <nanoboot.h>

void *memcpy(void *d, const void *s, size_t n)
{
	u8 *dp = d;
	const u8 *sp = s;

	if ((((ulong)dp | (ulong)sp) & (sizeof(ulong) - 1)) == 0) {
		for (; n >= sizeof(ulong); n -= sizeof(ulong), dp += sizeof(ulong), sp += sizeof(ulong))
			*(ulong *)dp = *(const ulong *)sp;
	}
	while (n--)
		*dp++ = *sp++;
	return d;
}

void *memmove(void *d, const void *s, size_t n)
{
	u8 *dp = d;
	const u8 *sp = s;

	if (dp <= sp || dp >= sp + n)
		return memcpy(d, s, n);
	dp += n;
	sp += n;
	if ((((ulong)dp | (ulong)sp) & (sizeof(ulong) - 1)) == 0) {
		for (; n >= sizeof(ulong); n -= sizeof(ulong)) {
			dp -= sizeof(ulong);
			sp -= sizeof(ulong);
			*(ulong *)dp = *(const ulong *)sp;
		}
	}
	while (n--)
		*--dp = *--sp;
	return d;
}

void *memset(void *d, int c, size_t n)
{
	u8 *dp = d;

	while (n && ((ulong)dp & (sizeof(ulong) - 1))) {
		*dp++ = c;
		n--;
	}
	if (n >= sizeof(ulong)) {
		ulong v = (u8)c * (ulong)0x0101010101010101ULL;

		for (; n >= sizeof(ulong); n -= sizeof(ulong), dp += sizeof(ulong))
			*(ulong *)dp = v;
	}
	while (n--)
		*dp++ = c;
	return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const u8 *x = a, *y = b;

	for (; n--; x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

size_t strlen(const char *s)
{
	const char *p = s;

	while (*p)
		p++;
	return p - s;
}

int strcmp(const char *a, const char *b)
{
	while (*a && *a == *b)
		a++, b++;
	return (u8)*a - (u8)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
	for (; n; n--, a++, b++) {
		if (*a != *b)
			return (u8)*a - (u8)*b;
		if (!*a)
			break;
	}
	return 0;
}

static int lower(int c)
{
	return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

int strcasecmp(const char *a, const char *b)
{
	while (*a && lower(*a) == lower(*b))
		a++, b++;
	return lower((u8)*a) - lower((u8)*b);
}

char *strchr(const char *s, int c)
{
	for (;; s++) {
		if (*s == (char)c)
			return (char *)s;
		if (!*s)
			return NULL;
	}
}

char *strstr(const char *h, const char *n)
{
	size_t l = strlen(n);

	for (; *h; h++)
		if (!strncmp(h, n, l))
			return (char *)h;
	return l ? NULL : (char *)h;
}

size_t strlcpy(char *d, const char *s, size_t n)
{
	size_t l = strlen(s);

	if (n) {
		size_t c = MIN(l, n - 1);

		memcpy(d, s, c);
		d[c] = 0;
	}
	return l;
}

u64 strtoull(const char *s, const char **end, int base)
{
	u64 v = 0;

	while (*s == ' ')
		s++;
	if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		s += 2;
		base = 16;
	}
	if (base == 0)
		base = 10;
	for (;; s++) {
		int c = lower(*s), d;

		if (c >= '0' && c <= '9')
			d = c - '0';
		else if (c >= 'a' && c <= 'f')
			d = c - 'a' + 10;
		else
			break;
		if (d >= base)
			break;
		v = v * base + d;
	}
	if (end)
		*end = s;
	return v;
}
