// SPDX-License-Identifier: MIT
/* Intel 6300ESB watchdog (PCI 8086:25ab) - what QEMU's "-device i6300esb" models. */
#include <nanoboot.h>

#define ESB_CONFIG  0x60 /* PCI config, 16 bit */
#define ESB_LOCK    0x68 /* PCI config, 8 bit */
#define ESB_TIMER1  0x00
#define ESB_TIMER2  0x04
#define ESB_RELOAD  0x0c
#define ESB_WDT_ENABLE  0x02
#define ESB_WDT_RELOAD  0x0100
#define ESB_WDT_TIMEOUT 0x0200

static int bdf = -1;
static ulong base;
static bool running;

static void unlock(void)
{
	writew(0x80, base + ESB_RELOAD);
	writew(0x86, base + ESB_RELOAD);
}

static int esb_probe(void)
{
	bdf = pci_find(0x8086, 0x25ab, 0, 0, 0);
	if (bdf < 0)
		return -1;
	base = pci_bar(bdf, 0);
	/* A previous stage may have left it running */
	running = pci_cfg_read(bdf, ESB_LOCK, 1) & ESB_WDT_ENABLE;
	return base ? 0 : -1;
}

static void esb_kick(void)
{
	if (!running)
		return;
	unlock();
	writew(ESB_WDT_RELOAD, base + ESB_RELOAD);
}

static void esb_start(u32 seconds)
{
	/* 1 kHz prescaler: one count is 2^15 PCI clocks = 0.983 ms. Two stages. */
	u32 val = MIN(seconds * 509, 0xfffffU);

	pci_cfg_write(bdf, ESB_CONFIG, 2, 0x0003); /* reboot on 2nd stage, no IRQ */
	unlock();
	writel(val, base + ESB_TIMER1);
	unlock();
	writel(val, base + ESB_TIMER2);
	running = true;
	esb_kick();
	pci_cfg_write(bdf, ESB_LOCK, 1, ESB_WDT_ENABLE);
}

static void esb_stop(void)
{
	esb_kick();
	pci_cfg_write(bdf, ESB_LOCK, 1, 0);
	running = false;
}

static bool esb_was_reset(void)
{
	bool hit = readw(base + ESB_RELOAD) & ESB_WDT_TIMEOUT;

	/* The SPL only peeks: the main stage reports and clears the flag. */
	if (hit && !IS_ENABLED(SPL_BUILD)) {
		unlock();
		writew(ESB_WDT_TIMEOUT, base + ESB_RELOAD); /* write 1 to clear */
	}
	return hit;
}

const struct wdt_ops wdt_i6300esb_ops = {
	"i6300esb", esb_probe, esb_start, esb_kick, esb_stop, esb_was_reset,
};
