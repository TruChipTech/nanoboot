// SPDX-License-Identifier: MIT
/*
 * NanoBoot SPL: executes in place from the boot flash with only a few KiB
 * of SRAM, brings up DRAM, then either jumps straight into the OS (falcon
 * mode) or loads and verifies the main stage.
 */
#include <nanoboot.h>
#include <board.h>

#ifdef CONFIG_FALCON
static void try_falcon(void)
{
	const struct flash_part *p = flash_part("falcon");
	const struct nbimg_hdr *h = flash_ptr(p->off);
	const u8 *payload = (const u8 *)h + NBIMG_HDR_SIZE;
	const char *env = envro_select(NULL), *v;
	struct nv_state nv;

	if (nbimg_check(h, NBIMG_T_FALCON, p->size))
		return;
	v = envro_get(env, "falcon");
	if (!v || v[0] != '1')
		return;
	v = envro_get(env, "upgrade_available");
	if (v && v[0] == '1') {
		info("SPL: update pending, falcon skipped\n");
		return;
	}
	if (serial_getc_timeout(CONFIG_FALCON_ABORT_MS) >= 0) {
		info("SPL: key pressed, falcon skipped\n");
		return;
	}
	nv_get(&nv);
	if (nv.stage != 0 || nv.count >= CONFIG_BOOTLIMIT) {
		info("SPL: %u unconfirmed boots, falcon skipped\n", nv.count);
		return;
	}
	if (nbimg_verify(h, payload))
		return;
	if (IS_ENABLED(CONFIG_ANTI_ROLLBACK) && h->rollback < otp_read_rollback()) {
		err("falcon image rollback index %u below fuse value\n", h->rollback);
		return;
	}
	memcpy((void *)(ulong)h->load, payload, h->size);
	memcpy((void *)(ulong)h->load2, payload + h->size, h->size2);
	if (arch_boot_prepare())
		return;
	if (IS_ENABLED(CONFIG_BOOTCOUNT_NV)) {
		nv.count++;
		nv_set(&nv);
	}
	wdt_start(CONFIG_WDT_TIMEOUT);
	info("SPL: falcon boot, kernel @%lx fdt @%lx\n", (ulong)h->entry, (ulong)h->load2);
	arch_boot_linux(h->entry, h->load2);
}
#endif

void nb_entry(ulong fdt, ulong arg1)
{
	const struct flash_part *p = flash_part("nanoboot");
	const struct nbimg_hdr *h = flash_ptr(p->off);

	boot_arg1 = arg1;
	board_early_init();
	arch_init();
	serial_init();
	info("\nNanoBoot SPL " NB_VERSION " (%s, %s)\n", arch_name, arch_boot_mode());
	board_dram_init();
	if (IS_ENABLED(CONFIG_PCI))
		pci_init();
	wdt_init();
	if (IS_ENABLED(CONFIG_WDT_BOOT_ENABLE))
		wdt_start(CONFIG_WDT_TIMEOUT);
	secure_init();
#ifdef CONFIG_FALCON
	try_falcon();
#endif
	if (nbimg_check(h, NBIMG_T_MAIN, p->size)) {
		err("SPL: no main stage in flash\n");
		hang();
	}
	if (nbimg_verify(h, (const u8 *)h + NBIMG_HDR_SIZE)) {
		err("SPL: main stage rejected\n");
		hang();
	}
	memcpy((void *)(ulong)h->load, (const u8 *)h + NBIMG_HDR_SIZE, h->size);
	arch_jump(h->entry, board_fw_fdt(fdt), arg1);
}
