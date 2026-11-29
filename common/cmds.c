// SPDX-License-Identifier: MIT
/* Shell commands. */
#include <nanoboot.h>
#include <board.h>

#define LOADADDR ((void *)env_get_ulong("loadaddr", CONFIG_LOAD_ADDR))
static ulong last_len;

static ulong num(const char *s)
{
	return (ulong)strtoull(s, NULL, 16);
}

static int cmd_help(int argc, char **argv)
{
	for (int i = 0; i < cmd_count; i++)
		printf("  %-9s %s\n", cmd_table[i].name, cmd_table[i].help);
	return 0;
}

static int cmd_version(int argc, char **argv)
{
	printf("NanoBoot " NB_VERSION " (%s, %s)\n", arch_name, arch_boot_mode());
	return 0;
}

static int cmd_printenv(int argc, char **argv)
{
	if (argc < 2) {
		env_print();
		return 0;
	}
	if (!env_get(argv[1])) {
		printf("'%s' is not set\n", argv[1]);
		return -1;
	}
	printf("%s=%s\n", argv[1], env_get(argv[1]));
	return 0;
}

static int cmd_setenv(int argc, char **argv)
{
	char val[256] = "";

	if (argc < 2)
		return -1;
	for (int i = 2; i < argc; i++)
		snprintf(val + strlen(val), sizeof(val) - strlen(val), "%s%s", i > 2 ? " " : "", argv[i]);
	return env_set(argv[1], val);
}

static int cmd_saveenv(int argc, char **argv)
{
	int rc = env_save();

	if (!rc)
		printf("environment saved\n");
	return rc;
}

static int cmd_reset(int argc, char **argv)
{
	printf("resetting ...\n");
	board_reset();
}

static int cmd_poweroff(int argc, char **argv)
{
	board_poweroff();
}

#ifdef CONFIG_CMD_MEMORY
static int cmd_md(int argc, char **argv)
{
	ulong addr, count = argc > 2 ? num(argv[2]) : 0x40;

	if (argc < 2) {
		printf("usage: md <addr> [words]\n");
		return -1;
	}
	addr = num(argv[1]) & ~3UL;
	for (ulong i = 0; i < count; i++, addr += 4) {
		if (i % 4 == 0)
			printf("%s%08lx:", i ? "\n" : "", addr);
		printf(" %08x", readl(addr));
	}
	printf("\n");
	return 0;
}

static int cmd_mw(int argc, char **argv)
{
	ulong addr, count = argc > 3 ? num(argv[3]) : 1;

	if (argc < 3) {
		printf("usage: mw <addr> <value> [count]\n");
		return -1;
	}
	for (addr = num(argv[1]) & ~3UL; count--; addr += 4)
		writel(num(argv[2]), addr);
	return 0;
}
#endif

static int cmd_boot(int argc, char **argv)
{
	struct nv_state nv = { 0, 0 };

	nv_set(&nv); /* a manual boot starts with a clean slate */
	if (argc < 2)
		return bootflow_run();
	if (!strcmp(argv[1], "a") || !strcmp(argv[1], "b") || !strcmp(argv[1], "recovery"))
		return bootflow_slot(argv[1]);
	return boot_source(argv[1], "manual", 0, 0);
}

static int cmd_slot(int argc, char **argv)
{
	struct nv_state nv;

	if (argc > 1) {
		if (strcmp(argv[1], "a") && strcmp(argv[1], "b")) {
			printf("usage: slot [a|b]\n");
			return -1;
		}
		env_set("slot", argv[1]);
		return env_save();
	}
	nv_get(&nv);
	printf("active slot       %s\n", env_get("slot") ?: "a");
	printf("upgrade_available %lu\n", env_get_ulong("upgrade_available", 0));
	printf("bootcount/limit   %lu/%lu\n", env_get_ulong("bootcount", 0),
	       env_get_ulong("bootlimit", CONFIG_BOOTLIMIT));
	printf("unconfirmed boots %u (stage %u)\n", nv.count, nv.stage);
	return 0;
}

static int cmd_confirm(int argc, char **argv)
{
	struct nv_state nv = { 0, 0 };

	nv_set(&nv);
	env_set("upgrade_available", "0");
	env_set("bootcount", "0");
	return env_save();
}

#ifdef CONFIG_FIT
static int cmd_bootfit(int argc, char **argv)
{
	void *addr = argc > 1 ? (void *)num(argv[1]) : LOADADDR;

	if (fdt_check(addr)) {
		printf("no FIT image at %p\n", addr);
		return -1;
	}
	return boot_fit(addr, fdt_totalsize(addr), "manual", 0, 0);
}

static int cmd_fitinfo(int argc, char **argv)
{
	fit_print(argc > 1 ? (void *)num(argv[1]) : LOADADDR);
	return 0;
}
#endif

#ifdef CONFIG_CMD_STORAGE
static int cmd_load(int argc, char **argv)
{
	void *addr = argc > 2 ? (void *)num(argv[2]) : LOADADDR;

	if (argc < 2) {
		printf("usage: load <flash:part | dev:part[:/path]> [addr]\n");
		return -1;
	}
	if (image_load(argv[1], addr, CONFIG_LOAD_MAX_SIZE, &last_len))
		return -1;
	printf("%lu bytes loaded to %p\n", last_len, addr);
	return 0;
}

static int cmd_ls(int argc, char **argv)
{
	struct part p;
	char dev[16];
	const char *c = argc > 1 ? strchr(argv[1], ':') : NULL;

	if (!c || (size_t)(c - argv[1]) >= sizeof(dev)) {
		printf("usage: ls <dev:part> [/dir]\n");
		return -1;
	}
	strlcpy(dev, argv[1], c - argv[1] + 1);
	if (part_open(dev, strtoull(c + 1, NULL, 10), &p))
		return -1;
	return fs_ls(&p, argc > 2 ? argv[2] : "/");
}

static int cmd_blk(int argc, char **argv)
{
	blk_list();
	return 0;
}

static int cmd_flash(int argc, char **argv)
{
	const struct flash_part *p = argc > 2 ? flash_part(argv[2]) : NULL;

	if (argc > 1 && !strcmp(argv[1], "info")) {
		printf("boot flash @%lx, %u MiB, %u KiB sectors\n", (ulong)CONFIG_FLASH_BASE,
		       BOARD_FLASH_SIZE >> 20, BOARD_FLASH_SECT >> 10);
		for (p = board_flash_parts; p->name; p++)
			printf("  %-9s %08x  %5u KiB\n", p->name, p->off, p->size >> 10);
		return 0;
	}
	if (!p)
		goto usage;
	if (!strcmp(argv[1], "erase"))
		return flash_erase(p->off, p->size);
	if (!strcmp(argv[1], "write") && argc > 3) {
		ulong len = argc > 4 ? num(argv[4]) : last_len;

		if (!len || len > p->size) {
			printf("bad length\n");
			return -1;
		}
		printf("writing %lu bytes to '%s' ...\n", len, p->name);
		return flash_write(p->off, (void *)num(argv[3]), len);
	}
usage:
	printf("usage: flash info | erase <part> | write <part> <addr> [len]\n");
	return -1;
}
#endif

#ifdef CONFIG_OTP
static int cmd_otp(int argc, char **argv)
{
	u8 h[32];

	if (argc > 1 && !strcmp(argv[1], "rollback") && argc > 2)
		return otp_burn_rollback(strtoull(argv[2], NULL, 10));
	if (argc > 1 && !strcmp(argv[1], "secure"))
		return otp_burn_secure();
#ifdef CONFIG_SIGNATURE
	if (argc > 1 && !strcmp(argv[1], "key")) {
		struct sha256_ctx c;
		u8 e[4] = { 1, 0, 1, 0 };

		sha256_init(&c);
		sha256_update(&c, nb_pubkey.n, nb_pubkey.nwords * 4);
		sha256_update(&c, e, 4);
		sha256_final(&c, h);
		return otp_burn_key_hash(h);
	}
#endif
	if (argc > 1) {
		printf("usage: otp [key | secure | rollback <n>]   (burning is IRREVERSIBLE)\n");
		return -1;
	}
	printf("key hash   ");
	if (otp_read_key_hash(h) == 0)
		hexdump_line(h, 32);
	else
		printf("(not programmed)");
	printf("\nsecure     %s\nrollback   %u\n", otp_secure_enabled() ? "enforced" : "open",
	       otp_read_rollback());
	return 0;
}
#endif

#ifdef CONFIG_WATCHDOG
static int cmd_wdt(int argc, char **argv)
{
	if (!wdt_present()) {
		printf("no watchdog found\n");
		return -1;
	}
	if (argc > 2 && !strcmp(argv[1], "start"))
		wdt_start(strtoull(argv[2], NULL, 10));
	else if (argc > 1 && !strcmp(argv[1], "stop"))
		wdt_stop();
	else if (argc > 1 && !strcmp(argv[1], "kick"))
		wdt_kick();
	else
		printf("usage: wdt start <seconds> | stop | kick\n");
	return 0;
}
#endif

static int cmd_falcon(int argc, char **argv)
{
	const struct flash_part *p = flash_part("falcon");
	const struct nbimg_hdr *h = p ? flash_ptr(p->off) : NULL;
	const char *slot = env_get("slot") ?: "a";
	char key[16];

	if (!p)
		return -1;
	if (argc > 1 && !strcmp(argv[1], "save")) {
		snprintf(key, sizeof(key), "boot_%s", slot);
		return boot_source(argc > 2 ? argv[2] : env_get(key), slot, 0, BOOT_F_FALCON_SAVE);
	}
	if (argc > 1 && !strcmp(argv[1], "clear"))
		return flash_erase(p->off, BOARD_FLASH_SECT);
	if (argc > 1 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off"))) {
		env_set("falcon", argv[1][1] == 'n' ? "1" : "0");
		return env_save();
	}
	if (argc > 1) {
		printf("usage: falcon [save [src] | clear | on | off]\n");
		return -1;
	}
	printf("SPL falcon support %s, env falcon=%s\n", IS_ENABLED(CONFIG_FALCON) ? "built in" : "NOT built in",
	       env_get("falcon") ?: "(unset)");
	if (nbimg_check(h, NBIMG_T_FALCON, p->size))
		printf("falcon partition: empty\n");
	else
		printf("falcon partition: kernel %u bytes @%lx, fdt %u bytes, %s, rollback %u\n", h->size,
		       (ulong)h->load, h->size2, h->flags & NBIMG_F_SIGNED ? "signed" : "unsigned", h->rollback);
	return 0;
}

#ifdef CONFIG_NET
static int cmd_dhcp(int argc, char **argv)
{
	return net_dhcp();
}

static int cmd_tftp(int argc, char **argv)
{
	const char *file = argc > 1 ? argv[1] : env_get("bootfile");
	void *addr = argc > 2 ? (void *)num(argv[2]) : LOADADDR;

	if (!file) {
		printf("usage: tftp <file> [addr]\n");
		return -1;
	}
	if (net_tftp(file, addr, CONFIG_LOAD_MAX_SIZE, &last_len))
		return -1;
	printf("%lu bytes loaded to %p\n", last_len, addr);
	return 0;
}
#endif

#ifdef CONFIG_RECOVERY
#ifdef CONFIG_CMD_LOADY
static int cmd_loady(int argc, char **argv)
{
	void *addr = argc > 1 ? (void *)num(argv[1]) : LOADADDR;
	char name[64];
	int rc;

	printf("Ready for YMODEM transfer to %p (Ctrl-C to abort) ...\n", addr);
	rc = ymodem_receive(addr, CONFIG_LOAD_MAX_SIZE, &last_len, name, sizeof(name));
	mdelay(200);
	if (rc)
		printf("\ntransfer failed (%d)\n", rc);
	else
		printf("\n'%s': %lu bytes loaded to %p\n", name, last_len, addr);
	return rc;
}
#endif

static int cmd_recovery(int argc, char **argv)
{
	recovery_mode("requested from the shell");
}
#endif

const struct cmd cmd_table[] = {
	{ "help", cmd_help, "list commands" },
	{ "version", cmd_version, "show version" },
	{ "boot", cmd_boot, "[a|b|recovery|<src>] run the boot flow / boot one source" },
#ifdef CONFIG_FIT
	{ "bootfit", cmd_bootfit, "[addr] boot the FIT image in memory" },
	{ "fitinfo", cmd_fitinfo, "[addr] describe the FIT image in memory" },
#endif
	{ "slot", cmd_slot, "[a|b] show A/B state / select the active slot" },
	{ "confirm", cmd_confirm, "mark the current boot good (clear counters)" },
	{ "falcon", cmd_falcon, "[save|clear|on|off] falcon (direct kernel boot) image" },
	{ "printenv", cmd_printenv, "[name] show environment" },
	{ "setenv", cmd_setenv, "<name> [value] set / delete a variable" },
	{ "saveenv", cmd_saveenv, "write environment to flash" },
#ifdef CONFIG_CMD_MEMORY
	{ "md", cmd_md, "<addr> [words] memory display" },
	{ "mw", cmd_mw, "<addr> <value> [count] memory write" },
#endif
#ifdef CONFIG_CMD_STORAGE
	{ "load", cmd_load, "<src> [addr] load image/file to memory" },
	{ "ls", cmd_ls, "<dev:part> [/dir] list files" },
	{ "blk", cmd_blk, "list block devices and partitions" },
	{ "flash", cmd_flash, "info | erase <part> | write <part> <addr> [len]" },
#endif
#ifdef CONFIG_NET
	{ "dhcp", cmd_dhcp, "configure the network with DHCP" },
	{ "tftp", cmd_tftp, "<file> [addr] download a file" },
#endif
#ifdef CONFIG_RECOVERY
#ifdef CONFIG_CMD_LOADY
	{ "loady", cmd_loady, "[addr] receive a file with YMODEM" },
#endif
	{ "recovery", cmd_recovery, "enter serial recovery mode" },
#endif
#ifdef CONFIG_OTP
	{ "otp", cmd_otp, "[key|secure|rollback <n>] show / burn fuses" },
#endif
#ifdef CONFIG_WATCHDOG
	{ "wdt", cmd_wdt, "start <s> | stop | kick" },
#endif
	{ "reset", cmd_reset, "reset the board" },
	{ "poweroff", cmd_poweroff, "power off" },
};
const int cmd_count = ARRAY_SIZE(cmd_table);
