// SPDX-License-Identifier: MIT
/* NanoBoot main stage. */
#include <nanoboot.h>

const void *fw_fdt;

/* Keep our own copy of the hardware device tree: the OS may load over it. */
static void save_fw_fdt(ulong addr)
{
	void *copy = (void *)((ulong)CONFIG_FDT_ADDR + CONFIG_FDT_MAX_SIZE);
	const void *fdt = (const void *)addr;

	if (!addr || fdt_check(fdt) || fdt_totalsize(fdt) > CONFIG_FDT_MAX_SIZE)
		return;
	memmove(copy, fdt, fdt_totalsize(fdt));
	fw_fdt = copy;
}

#ifdef CONFIG_SHELL
static bool autoboot_aborted(long delay)
{
	if (delay < 0)
		return true;
	printf("Hit any key to stop autoboot: %ld ", delay);
	for (;;) {
		if (serial_getc_timeout(delay ? 1000 : 10) >= 0) {
			printf("\n");
			return true;
		}
		if (delay-- <= 0)
			break;
		printf("\b\b%ld ", delay);
	}
	printf("\n");
	return false;
}
#endif

void nb_entry(ulong fdt, ulong arg1)
{
	boot_arg1 = arg1;
	board_early_init();
	arch_init();
	serial_init();
	info("\nNanoBoot " NB_VERSION " (%s, %s)\n", arch_name, arch_boot_mode());
	save_fw_fdt(fdt);
	if (IS_ENABLED(CONFIG_PCI))
		pci_init();
	wdt_init();
	if (wdt_was_reset())
		printf("Reset cause: WATCHDOG\n");
	if (IS_ENABLED(CONFIG_WDT_BOOT_ENABLE))
		wdt_start(CONFIG_WDT_TIMEOUT);
	secure_init();
	env_init();

#ifdef CONFIG_RECOVERY_KEY
	if (serial_tstc() && serial_getc() == 'r')
		recovery_mode("requested from the console");
#endif
#ifdef CONFIG_SHELL
	if (!autoboot_aborted((long)env_get_ulong("bootdelay", CONFIG_BOOTDELAY)))
		bootflow_run();
	shell_run();
#else
	bootflow_run();
#ifdef CONFIG_RECOVERY
	recovery_mode("no bootable image");
#else
	err("no bootable image - resetting\n");
	mdelay(2000);
	board_reset();
#endif
#endif
}
