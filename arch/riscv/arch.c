// SPDX-License-Identifier: MIT
#include <nanoboot.h>
#include <board.h>

const char arch_name[] = "riscv64";

extern const u8 riscv_park_stub[], riscv_park_stub_end[];
int riscv_probe_write32(ulong addr, u32 val);
void NORETURN riscv_jump3(ulong entry, ulong a0, ulong a1, ulong a2);

/* Parking area for secondary harts, lives in the reserved NV page. */
#define PARK_ADDR ((ulong)CONFIG_NV_ADDR + 0x100)
struct park {
	volatile u64 entry, fdt, info;
};
#define PARK_VARS ((struct park *)(PARK_ADDR + (riscv_park_stub_end - riscv_park_stub)))

/* OpenSBI FW_DYNAMIC hand-over block */
static struct fw_dynamic_info {
	ulong magic, version, next_addr, next_mode, options, boot_hart;
} dyn_info;

void arch_init(void)
{
#ifdef SPL_BUILD
	/* Move the other harts out of the flash before anybody can touch it. */
	memcpy((void *)PARK_ADDR, riscv_park_stub, riscv_park_stub_end - riscv_park_stub);
	PARK_VARS->entry = 0;
	__asm__ volatile("fence.i");
	for (ulong h = 0; h < BOARD_MAX_HARTS; h++) {
		if (h != boot_arg1 && riscv_probe_write32(BOARD_CLINT_BASE + 4 * h, 1))
			break;
	}
#endif
}

u64 arch_timer_hz(void)
{
	return BOARD_TIMER_HZ;
}

u64 arch_timer_ticks(void)
{
	return *(volatile u64 *)(BOARD_CLINT_BASE + 0xbff8);
}

const char *arch_boot_mode(void)
{
	return "M-mode";
}

void arch_exception(ulong cause, ulong epc, ulong tval)
{
	printf("\n*** EXCEPTION mcause %lx  mepc %lx  mtval %lx\n", cause, epc, tval);
	board_reset();
}

bool arch_kernel_magic_ok(const void *image)
{
	return get_le32((const u8 *)image + 0x38) == 0x05435352; /* "RSC\x05" */
}

ulong arch_kernel_load_addr(const void *image, ulong size)
{
	u64 off = arch_kernel_magic_ok(image) ? get_le64((const u8 *)image + 8) : 0x200000;

	return CONFIG_RAM_BASE + (off ? off : 0x200000);
}

/*
 * Linux needs an SBI implementation underneath it: load OpenSBI (fw_dynamic)
 * from the 'sbi' flash partition. It is verified like every other stage.
 */
static ulong sbi_entry;

int arch_boot_prepare(void)
{
	const struct flash_part *p = flash_part("sbi");
	const struct nbimg_hdr *h;

	if (!p)
		return -1;
	h = flash_ptr(p->off);
	if (nbimg_check(h, NBIMG_T_FIRMWARE, p->size)) {
		err("no SBI firmware in flash partition 'sbi'\n");
		return -1;
	}
	memcpy((void *)(ulong)h->load, (const u8 *)h + h->hdr_size, h->size);
	if (nbimg_verify(h, (void *)(ulong)h->load)) {
		err("SBI firmware verification failed\n");
		return -1;
	}
	sbi_entry = h->entry;
	return 0;
}

void NORETURN arch_boot_linux(ulong entry, ulong fdt)
{
	dyn_info.magic = 0x4942534f; /* "OSBI" */
	dyn_info.version = 2;
	dyn_info.next_addr = entry;
	dyn_info.next_mode = 1;      /* S-mode */
	dyn_info.options = 0;
	dyn_info.boot_hart = boot_arg1;
	__asm__ volatile("fence.i");
	PARK_VARS->fdt = fdt;
	PARK_VARS->info = (ulong)&dyn_info;
	PARK_VARS->entry = sbi_entry; /* releases the secondary harts */
	riscv_jump3(sbi_entry, boot_arg1, fdt, (ulong)&dyn_info);
}
