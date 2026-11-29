// SPDX-License-Identifier: MIT
/* Boot-state NV register and the read-only view of the flash environment. */
#include <nanoboot.h>
#include <board.h>

#define NV_MAGIC 0x4e420000

/* Default backend: two words of DRAM that survive a warm reset. */
WEAK void board_nv_read(u32 w[2])
{
	w[0] = readl(CONFIG_NV_ADDR);
	w[1] = readl(CONFIG_NV_ADDR + 4);
}

WEAK void board_nv_write(const u32 w[2])
{
	writel(w[0], CONFIG_NV_ADDR);
	writel(w[1], CONFIG_NV_ADDR + 4);
}

void nv_get(struct nv_state *s)
{
	u32 w[2];

	board_nv_read(w);
	if (w[1] != ~w[0] || (w[0] & 0xffff0000) != NV_MAGIC)
		w[0] = NV_MAGIC; /* cold boot */
	s->stage = (w[0] >> 8) & 0xff;
	s->count = w[0] & 0xff;
}

void nv_set(const struct nv_state *s)
{
	u32 w[2];

	w[0] = NV_MAGIC | (s->stage & 0xff) << 8 | (s->count & 0xff);
	w[1] = ~w[0];
	board_nv_write(w);
}

/*
 * U-Boot compatible redundant environment (boolean flag scheme used on NOR):
 *   u32 crc32 (LE) | u8 flags (1 active, 0 obsolete) | "key=value\0" ... "\0"
 * so Linux can use fw_printenv/fw_setenv on it.
 */
#define ENV_DATA_SIZE (BOARD_ENV_SIZE - 5)

static bool env_valid(const u8 *e)
{
	return get_le32(e) == crc32(0, e + 5, ENV_DATA_SIZE);
}

/* Returns the data area of the valid copy (NULL: none); *which = 0 or 1. */
const char *envro_select(u32 *which)
{
	const u8 *e1 = flash_ptr(PART_ENV_OFF), *e2 = flash_ptr(PART_ENV2_OFF);
	bool v1 = env_valid(e1), v2 = env_valid(e2);
	u32 sel;

	if (!v1 && !v2)
		return NULL;
	if (v1 != v2)
		sel = v2;
	else if (e1[4] == 1 && e2[4] == 0)
		sel = 0;
	else if (e1[4] == 0 && e2[4] == 1)
		sel = 1;
	else
		sel = (e1[4] != e2[4] && e2[4] == 0xff);
	if (which)
		*which = sel;
	return (const char *)(sel ? e2 : e1) + 5;
}

const char *envro_get(const char *env, const char *key)
{
	size_t kl = strlen(key);

	for (const char *p = env; env && *p && p < env + ENV_DATA_SIZE; p += strlen(p) + 1) {
		if (!strncmp(p, key, kl) && p[kl] == '=')
			return p + kl + 1;
	}
	return NULL;
}
