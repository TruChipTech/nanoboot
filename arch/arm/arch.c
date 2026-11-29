// SPDX-License-Identifier: MIT
#include <nanoboot.h>

const char arch_name[] = "arm";

void NORETURN arm_jump_kernel(ulong entry, ulong r0, ulong r1, ulong r2);

void arch_init(void)
{
}

u64 arch_timer_hz(void)
{
	u32 hz;

	__asm__ volatile("mrc p15, 0, %0, c14, c0, 0" : "=r"(hz));
	return hz ? hz : 62500000;
}

u64 arch_timer_ticks(void)
{
	u32 lo, hi;

	__asm__ volatile("isb\n mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
	return (u64)hi << 32 | lo;
}

static u32 cpsr_mode(void)
{
	u32 v;

	__asm__ volatile("mrs %0, cpsr" : "=r"(v));
	return v & 0x1f;
}

const char *arch_boot_mode(void)
{
	return cpsr_mode() == 0x1a ? "HYP" : "SVC";
}

void arch_exception(ulong vec, ulong lr)
{
	u32 dfar, dfsr;

	__asm__ volatile("mrc p15, 0, %0, c6, c0, 0" : "=r"(dfar));
	__asm__ volatile("mrc p15, 0, %0, c5, c0, 0" : "=r"(dfsr));
	printf("\n*** EXCEPTION vec %lu  LR %08lx  DFAR %08x  DFSR %08x\n", vec, lr, dfar, dfsr);
	board_reset();
}

bool arch_kernel_magic_ok(const void *image)
{
	return get_le32((const u8 *)image + 0x24) == 0x016f2818; /* zImage */
}

ulong arch_kernel_load_addr(const void *image, ulong size)
{
	/* zImage is position independent; keep clear of the decompressed kernel */
	return CONFIG_RAM_BASE + 0x02000000;
}

int arch_boot_prepare(void)
{
	return 0;
}

void NORETURN arch_boot_linux(ulong entry, ulong fdt)
{
	__asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n isb" : : "r"(0)); /* ICIALLU */
	arm_jump_kernel(entry, 0, ~0UL, fdt);
}
