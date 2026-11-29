// SPDX-License-Identifier: MIT
/*
 * Boot policy: A/B slots with trial boots, automatic fallback and the
 * golden recovery image.
 *
 *   Trial boot (set by the updater: upgrade_available=1, slot=<new>)
 *     Every attempt increments 'bootcount' in the environment. When it
 *     exceeds 'bootlimit' the previous slot is made active again.
 *     The OS confirms an update with: fw_setenv upgrade_available 0
 *
 *   Unconfirmed boots (CONFIG_BOOTCOUNT_NV)
 *     Every hand-off increments a counter in the NV register which the OS
 *     clears once it is healthy. After 'bootlimit' hand-offs that were never
 *     confirmed (watchdog resets, crashes) the next source is used:
 *       stage 0: active slot -> 1: other slot -> 2: recovery image -> 3: recovery mode
 *     An image that cannot be loaded or verified falls through immediately.
 */
#include <nanoboot.h>

static const char *slot_source(const char *slot)
{
	char key[24];

	snprintf(key, sizeof(key), "boot_%s", slot);
	return env_get(key);
}

int bootflow_slot(const char *slot)
{
	return boot_source(slot_source(slot), slot, 0, 0);
}

int bootflow_run(void)
{
	const char *order[3];
	ulong limit = env_get_ulong("bootlimit", CONFIG_BOOTLIMIT);
	const char *s = env_get("slot");
	bool b_active = s && s[0] == 'b';
	struct nv_state nv;

	nv_get(&nv);
	if (IS_ENABLED(CONFIG_AB_UPDATE) && env_get_ulong("upgrade_available", 0) == 1) {
		ulong count = env_get_ulong("bootcount", 0) + 1;

		if (count > limit) {
			printf("Boot: slot %s failed %lu trial boots - rolling back to slot %s\n",
			       b_active ? "b" : "a", limit, b_active ? "a" : "b");
			b_active = !b_active;
			env_set("slot", b_active ? "b" : "a");
			env_set("upgrade_available", "0");
			env_set("bootcount", "0");
			nv.stage = nv.count = 0;
			nv_set(&nv);
		} else {
			info("Boot: trial boot %lu/%lu of slot %s\n", count, limit, b_active ? "b" : "a");
			env_set_ulong("bootcount", count);
		}
		env_save();
	}
	if (IS_ENABLED(CONFIG_BOOTCOUNT_NV) && nv.count >= limit) {
		printf("Boot: %u unconfirmed boots at stage %u - falling back\n", nv.count, nv.stage);
		nv.stage++;
		nv.count = 0;
		nv_set(&nv);
	}

	order[0] = b_active ? "b" : "a";
	order[1] = b_active ? "a" : "b";
	order[2] = "recovery";
	for (u32 i = nv.stage; i < ARRAY_SIZE(order); i++) {
		if (i == 1 && !IS_ENABLED(CONFIG_AB_UPDATE))
			continue;
		boot_source(slot_source(order[i]), order[i], i, 0);
		printf("Boot: slot %s is not bootable\n", order[i]);
		if (nv.stage != i + 1) {
			nv.stage = i + 1;
			nv.count = 0;
			nv_set(&nv);
		}
	}
	return -1;
}
