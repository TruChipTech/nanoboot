// SPDX-License-Identifier: MIT
/*
 * Emergency recovery over the serial console: receive a FIT with YMODEM,
 * verify it under the normal signature policy and install it into slot A.
 */
#include <nanoboot.h>

int recovery_install(void *img, ulong len)
{
	struct nv_state nv = { 0, 0 };
	struct fit_conf c;
	const char *dst = env_get("boot_a");

	if (fit_open(img, len, NULL, &c) || fit_verify(&c))
		return -1;
	if (IS_ENABLED(CONFIG_ANTI_ROLLBACK) && c.rollback < otp_read_rollback()) {
		err("rollback index %u is below the fuse value %u\n", c.rollback, otp_read_rollback());
		return -1;
	}
	printf("Recovery: installing '%s' (%u bytes) to %s ...\n", c.name, fdt_totalsize(img), dst);
	if (image_store(dst, img, fdt_totalsize(img))) {
		err("writing %s failed\n", dst);
		return -1;
	}
	env_set("slot", "a");
	env_set("upgrade_available", "0");
	env_set("bootcount", "0");
	if (env_save())
		return -1;
	nv_set(&nv);
	return 0;
}

void NORETURN recovery_mode(const char *why)
{
	void *addr = (void *)(ulong)CONFIG_LOAD_ADDR;
	char name[64];
	ulong len;

	wdt_stop();
	for (;;) {
		printf("\n*** RECOVERY MODE (%s) ***\n", why);
		printf("Send a%s FIT image with YMODEM now (tools/bin/ymodem_send or 'sb').\n",
		       secure_enforced() ? " signed" : "");
		if (ymodem_receive(addr, CONFIG_LOAD_MAX_SIZE, &len, name, sizeof(name))) {
			mdelay(500);
			continue;
		}
		mdelay(200);
		printf("\nRecovery: received '%s', %lu bytes\n", name, len);
		if (!recovery_install(addr, len)) {
			printf("Recovery: done, resetting\n");
			mdelay(100);
			board_reset();
		}
		printf("Recovery: image rejected\n");
	}
}
