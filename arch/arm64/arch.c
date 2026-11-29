// SPDX-License-Identifier: MIT
#include <nanoboot.h>

const char arch_name[] = "arm64";

void NORETURN arm64_leave_el3(ulong entry, ulong a0);
long arm_smccc(u32 fn, ulong a1, ulong a2, ulong a3, int use_hvc);

#define sysreg_read(r) ({ u64 __v; __asm__ volatile("mrs %0, " #r : "=r"(__v)); __v; })

static unsigned current_el(void)
{
	return (sysreg_read(CurrentEL) >> 2) & 3;
}

void arch_init(void)
{
}

u64 arch_timer_hz(void)
{
	u64 hz = sysreg_read(cntfrq_el0);

	return hz ? hz : 62500000;
}

u64 arch_timer_ticks(void)
{
	__asm__ volatile("isb");
	return sysreg_read(cntpct_el0);
}

const char *arch_boot_mode(void)
{
	static const char *const el[] = { "EL0", "EL1", "EL2", "EL3" };

	return el[current_el()];
}

void arch_exception(ulong vec)
{
	u64 esr, elr, far;

	switch (current_el()) {
	case 3:
		esr = sysreg_read(esr_el3); elr = sysreg_read(elr_el3); far = sysreg_read(far_el3);
		break;
	case 2:
		esr = sysreg_read(esr_el2); elr = sysreg_read(elr_el2); far = sysreg_read(far_el2);
		break;
	default:
		esr = sysreg_read(esr_el1); elr = sysreg_read(elr_el1); far = sysreg_read(far_el1);
	}
	printf("\n*** EXCEPTION vec %lu  ESR %08llx  ELR %016llx  FAR %016llx\n", vec,
	       (unsigned long long)esr, (unsigned long long)elr, (unsigned long long)far);
	board_reset();
}

/* Linux arm64 Image header (Documentation/arch/arm64/booting.rst) */
struct arm64_image {
	u32 code0, code1;
	u64 text_offset, image_size, flags, res2, res3, res4;
	u32 magic, res5;
};

bool arch_kernel_magic_ok(const void *image)
{
	return get_le32((const u8 *)image + 56) == 0x644d5241; /* "ARM\x64" */
}

ulong arch_kernel_load_addr(const void *image, ulong size)
{
	u64 off = arch_kernel_magic_ok(image) ? get_le64((const u8 *)image + 8) : 0;

	return ALIGN_UP((ulong)CONFIG_RAM_BASE, 0x200000) + (off & 0x1fffff);
}

int arch_boot_prepare(void)
{
	return 0;
}

void NORETURN arch_boot_linux(ulong entry, ulong fdt)
{
	__asm__ volatile("ic iallu\n dsb sy\n isb");
	if (current_el() == 3)
		arm64_leave_el3(entry, fdt);
	arch_jump(entry, fdt, 0);
}
