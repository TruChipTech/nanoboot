// SPDX-License-Identifier: MIT
/* QEMU 'virt' board support for arm, arm64 and riscv64. */
#include <nanoboot.h>
#include <board.h>

ulong boot_arg1;

const struct flash_part board_flash_parts[] = {
	{ "spl",      PART_SPL_OFF,      PART_MAIN_OFF - PART_SPL_OFF },
	{ "nanoboot", PART_MAIN_OFF,     PART_ENV_OFF - PART_MAIN_OFF },
	{ "env",      PART_ENV_OFF,      PART_ENV2_OFF - PART_ENV_OFF },
	{ "env2",     PART_ENV2_OFF,     PART_OTP_OFF - PART_ENV2_OFF },
	{ "otp",      PART_OTP_OFF,      PART_SBI_OFF - PART_OTP_OFF },
	{ "sbi",      PART_SBI_OFF,      PART_FALCON_OFF - PART_SBI_OFF },
	{ "falcon",   PART_FALCON_OFF,   PART_SLOT_A_OFF - PART_FALCON_OFF },
	{ "slot_a",   PART_SLOT_A_OFF,   PART_SLOT_B_OFF - PART_SLOT_A_OFF },
	{ "slot_b",   PART_SLOT_B_OFF,   PART_RECOVERY_OFF - PART_SLOT_B_OFF },
	{ "recovery", PART_RECOVERY_OFF, PART_END - PART_RECOVERY_OFF },
	{ NULL, 0, 0 },
};

void board_early_init(void)
{
}

/* DRAM is always there on QEMU. A real board trains its DDR PHY here. */
void board_dram_init(void)
{
}

/* Where the previous stage (here: QEMU itself) left the hardware device tree. */
ulong board_fw_fdt(ulong arg)
{
#ifdef CONFIG_RISCV
	return arg;               /* passed in a1 by the reset vector */
#else
	return arg ? arg : CONFIG_RAM_BASE; /* QEMU puts it at the start of RAM */
#endif
}

const char *board_compatible(void)
{
#ifdef CONFIG_RISCV
	return "riscv-virtio";
#else
	return "linux,dummy-virt";
#endif
}

#ifdef CONFIG_RISCV
void NORETURN board_reset(void)
{
	writel(0x7777, BOARD_SYSCON_BASE);
	hang();
}

void NORETURN board_poweroff(void)
{
	writel(0x5555, BOARD_SYSCON_BASE);
	hang();
}
#else
long arm_smccc(u32 fn, ulong a1, ulong a2, ulong a3, int use_hvc);

/*
 * QEMU emulates PSCI itself: the conduit is SMC when the guest owns EL2,
 * HVC otherwise. With EL3 enabled (secure=on) there is no PSCI at all.
 */
static void psci(u32 fn)
{
	const char *mode = arch_boot_mode();

	if (mode[2] != '3')
		arm_smccc(fn, 0, 0, 0, !(mode[2] == '2' || mode[0] == 'H'));
}

void NORETURN board_reset(void)
{
	psci(0x84000009);
	hang();
}

void NORETURN board_poweroff(void)
{
	psci(0x84000008);
	hang();
}
#endif
