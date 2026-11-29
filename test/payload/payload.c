// SPDX-License-Identifier: MIT
/*
 * Test "kernel" booted by NanoBoot in the QEMU test-suite. It reports how it
 * was entered (registers, privilege level, device tree, command line, initrd)
 * and then behaves according to its personality, which the test harness
 * patches into the binary:
 *   ok       confirm the boot (clear the NV boot counter) and power off
 *   hang     never come up: spin until the watchdog fires
 *   noconf   power off without confirming
 *   reset    reboot without confirming
 */
#include <nanoboot.h>

/* Patched by test/run_tests.py - keep the marker intact */
static volatile struct {
	char marker[8];
	char tag[16];
	char behaviour[8];
} cfg = { "NBPAYCF", "default", "ok" };

#ifdef CONFIG_WATCHDOG
void wdt_kick(void) { }
#endif

#ifdef CONFIG_RISCV
long sbi_call(ulong ext, ulong fid, ulong arg0);
void serial_putc(char c) { sbi_call(1, 0, c); } /* legacy console putchar */
int serial_tstc(void) { return 0; }
int serial_getc(void) { return 0; }
static const char *mode(void) { return "S-mode"; }
static void power(bool reset)
{
	sbi_call(0x53525354, 0, reset ? 1 : 0); /* SRST */
}
#else
long psci_call(u32 fn, int use_hvc);
static const char *mode(void)
{
#ifdef CONFIG_ARM64
	static const char *const el[] = { "EL0", "EL1", "EL2", "EL3" };
	u64 v;

	__asm__ volatile("mrs %0, CurrentEL" : "=r"(v));
	return el[(v >> 2) & 3];
#else
	u32 v;

	__asm__ volatile("mrs %0, cpsr" : "=r"(v));
	return (v & 0x1f) == 0x1a ? "HYP" : (v & 0x1f) == 0x13 ? "SVC" : "?";
#endif
}
static void power(bool reset)
{
	const char *m = mode();

	psci_call(reset ? 0x84000009 : 0x84000008, !(m[2] == '2' || m[0] == 'H'));
}
#endif

static bool is(const char *b)
{
	return !strcmp((const char *)cfg.behaviour, b);
}

void payload_main(ulong a0, ulong a1, ulong a2)
{
#if defined(CONFIG_ARM64)
	const void *fdt = (const void *)a0;
#elif defined(CONFIG_ARM)
	const void *fdt = (const void *)a2;
#else
	const void *fdt = (const void *)a1;
#endif
	const char *tag = (const char *)cfg.tag, *args = NULL;
	u64 start = 0, end = 0;
	int chosen;

	printf("\nPAYLOAD[%s]: running in %s, args %lx %lx %lx\n", tag, mode(), a0, a1, a2);
#ifdef CONFIG_RISCV
	printf("PAYLOAD: SBI spec version %lx\n", sbi_call(0x10, 0, 0));
#endif
	if (fdt_check(fdt)) {
		printf("PAYLOAD: FDT INVALID at %p\n", fdt);
	} else {
		chosen = fdt_path_offset(fdt, "/chosen");
		args = fdt_getstr(fdt, chosen, "bootargs");
		printf("PAYLOAD: fdt ok, %u bytes, model '%s'\n", fdt_totalsize(fdt),
		       fdt_getstr(fdt, 0, "model") ?: fdt_getstr(fdt, 0, "compatible") ?: "?");
		printf("PAYLOAD: bootargs '%s'\n", args ? args : "(none)");
		if (!fdt_get_addr(fdt, chosen, "linux,initrd-start", &start) &&
		    !fdt_get_addr(fdt, chosen, "linux,initrd-end", &end) && end > start)
			printf("PAYLOAD: initrd %llu bytes crc32 %08x\n", end - start,
			       crc32(0, (const void *)(ulong)start, end - start));
	}
	if (is("hang")) {
		printf("PAYLOAD[%s]: simulating a kernel hang\n", tag);
		for (;;)
			;
	}
	if (is("ok")) {
		writel(0, CONFIG_NV_ADDR); /* what the OS does once it is healthy */
		writel(0, CONFIG_NV_ADDR + 4);
		printf("PAYLOAD[%s]: boot confirmed\n", tag);
	}
	printf("PAYLOAD[%s]: %s\n", tag, is("reset") ? "reboot" : "poweroff");
	power(is("reset"));
	for (;;)
		;
}
