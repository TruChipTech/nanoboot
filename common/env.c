// SPDX-License-Identifier: MIT
/* Environment: compiled-in defaults overlaid with the redundant flash copy. */
#include <nanoboot.h>
#include <board.h>

#define ENV_DATA_SIZE (BOARD_ENV_SIZE - 5)
#define STR(x) #x
#define XSTR(x) STR(x)

static char env_data[ENV_DATA_SIZE];
static int env_copy = -1; /* flash copy currently in use */

static const char default_env[] =
	"bootargs=" CONFIG_BOOTARGS "\0"
	"boot_a=" CONFIG_BOOT_SLOT_A "\0"
	"boot_b=" CONFIG_BOOT_SLOT_B "\0"
	"boot_recovery=" CONFIG_BOOT_RECOVERY "\0"
	"slot=a\0"
	"bootlimit=" XSTR(CONFIG_BOOTLIMIT) "\0"
#ifdef CONFIG_SHELL
	"bootdelay=" XSTR(CONFIG_BOOTDELAY) "\0"
#endif
#ifdef CONFIG_FALCON
	"falcon=1\0"
#endif
	"loadaddr=" XSTR(CONFIG_LOAD_ADDR) "\0";

/* Boot state the bootloader (and the OS, via fw_setenv) must be able to change. */
static const char *const state_vars[] = { "slot", "bootcount", "upgrade_available", "falcon" };

bool env_writable(const char *key)
{
	if (!IS_ENABLED(CONFIG_ENV_LOCKDOWN))
		return true;
	for (unsigned i = 0; i < ARRAY_SIZE(state_vars); i++)
		if (!strcmp(key, state_vars[i]))
			return true;
	return false;
}

const char *env_get(const char *key)
{
	return envro_get(env_data, key);
}

ulong env_get_ulong(const char *key, ulong def)
{
	const char *v = env_get(key);

	return v ? (ulong)strtoull(v, NULL, 0) : def;
}

static int set_raw(const char *key, size_t kl, const char *val)
{
	char *p = env_data, *end;

	for (end = env_data; *end; end += strlen(end) + 1)
		;
	for (; *p; p += strlen(p) + 1) {
		if (!strncmp(p, key, kl) && p[kl] == '=') {
			size_t l = strlen(p) + 1;

			memmove(p, p + l, end + 1 - (p + l));
			end -= l;
			break;
		}
	}
	if (!val || !*val)
		return 0;
	if ((size_t)(end - env_data) + kl + strlen(val) + 3 > sizeof(env_data))
		return -1;
	memcpy(end, key, kl);
	end[kl] = '=';
	strlcpy(end + kl + 1, val, strlen(val) + 1);
	end[kl + strlen(val) + 2] = 0;
	return 0;
}

int env_set(const char *key, const char *val)
{
	if (!env_writable(key)) {
		err("environment is locked: '%s' cannot be changed\n", key);
		return -1;
	}
	if (!*key || strchr(key, '='))
		return -1;
	return set_raw(key, strlen(key), val);
}

int env_set_ulong(const char *key, ulong val)
{
	char b[24];

	snprintf(b, sizeof(b), "%lu", val);
	return env_set(key, b);
}

static void import(const char *src, bool filter)
{
	for (const char *p = src; p && *p; p += strlen(p) + 1) {
		const char *eq = strchr(p, '=');
		char key[64];

		if (!eq || (size_t)(eq - p) >= sizeof(key))
			continue;
		strlcpy(key, p, eq - p + 1);
		if (!filter || env_writable(key))
			set_raw(key, eq - p, eq + 1);
	}
}

void env_default(void)
{
	memset(env_data, 0, sizeof(env_data));
	import(default_env, false);
}

void env_init(void)
{
	u32 which = 0;
	const char *flash = envro_select(&which);

	env_default();
	if (flash) {
		env_copy = which;
		import(flash, IS_ENABLED(CONFIG_ENV_LOCKDOWN));
	}
	info("Env: %s%s\n", flash ? (which ? "flash copy 2" : "flash copy 1") : "defaults (flash empty)",
	     IS_ENABLED(CONFIG_ENV_LOCKDOWN) ? ", locked down" : "");
}

int env_save(void)
{
	static u8 blob[BOARD_ENV_SIZE];
	static const u32 offs[2] = { PART_ENV_OFF, PART_ENV2_OFF };
	int target = env_copy == 0 ? 1 : 0;
	u8 obsolete = 0;

	memcpy(blob + 5, env_data, ENV_DATA_SIZE);
	put_le32(blob, crc32(0, blob + 5, ENV_DATA_SIZE));
	blob[4] = 1; /* active */
	if (flash_write(offs[target], blob, sizeof(blob))) {
		err("environment write failed\n");
		return -1;
	}
	/* Only now retire the previous copy: a power cut never loses both. */
	if (env_copy >= 0)
		flash_program(offs[env_copy] + 4, &obsolete, 1);
	env_copy = target;
	return 0;
}

void env_print(void)
{
	for (const char *p = env_data; *p; p += strlen(p) + 1)
		printf("%s\n", p);
}
