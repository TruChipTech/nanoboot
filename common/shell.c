// SPDX-License-Identifier: MIT
/* Minimal serial command shell (development builds). */
#include <nanoboot.h>

int readline(const char *prompt, char *buf, int len, bool echo)
{
	int n = 0;

	puts(prompt);
	for (;;) {
		int c = serial_getc();

		if (c == '\r' || c == '\n') {
			putc('\n');
			buf[n] = 0;
			return n;
		}
		if (c == 3) { /* ^C */
			puts("^C\n");
			buf[0] = 0;
			return -1;
		}
		if (c == '\b' || c == 0x7f) {
			if (n) {
				n--;
				if (echo)
					puts("\b \b");
			}
		} else if (c >= ' ' && c < 0x7f && n < len - 1) {
			buf[n++] = c;
			if (echo)
				putc(c);
		}
	}
}

int shell_exec(char *line)
{
	char *argv[12];
	int argc = 0;

	for (char *p = line; *p && argc < (int)ARRAY_SIZE(argv);) {
		while (*p == ' ')
			p++;
		if (!*p || *p == '#')
			break;
		if (*p == '"') {
			argv[argc++] = ++p;
			while (*p && *p != '"')
				p++;
		} else {
			argv[argc++] = p;
			while (*p && *p != ' ')
				p++;
		}
		if (*p)
			*p++ = 0;
	}
	if (!argc)
		return 0;
	for (int i = 0; i < cmd_count; i++)
		if (!strcmp(argv[0], cmd_table[i].name))
			return cmd_table[i].fn(argc, argv);
	printf("unknown command '%s' - try 'help'\n", argv[0]);
	return -1;
}

static void unlock(void)
{
#ifdef CONFIG_SHELL_PASSWORD_SHA256
	static const char want[] = CONFIG_SHELL_PASSWORD_SHA256;
	char pw[64], hex[65];
	u8 h[32];

	while (sizeof(want) == 65) {
		int n = readline("Password: ", pw, sizeof(pw), false);

		if (n < 0)
			continue;
		sha256(pw, n, h);
		for (int i = 0; i < 32; i++)
			snprintf(hex + 2 * i, 3, "%02x", h[i]);
		if (!strcasecmp(hex, want))
			return;
		mdelay(1000);
		printf("Access denied\n");
	}
#endif
}

void NORETURN shell_run(void)
{
	static char line[256];

	wdt_stop(); /* a human is at the console */
	unlock();
	printf("Type 'help' for commands.\n");
	for (;;) {
		if (readline("nanoboot> ", line, sizeof(line), true) > 0)
			shell_exec(line);
	}
}
