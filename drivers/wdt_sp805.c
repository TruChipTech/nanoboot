// SPDX-License-Identifier: MIT
/* ARM SP805 watchdog. For real hardware; QEMU 'virt' has none (untested there). */
#include <nanoboot.h>
#include <board.h>

#ifndef BOARD_SP805_CLK
#define BOARD_SP805_CLK 32768
#endif
#define WDT(x) ((ulong)CONFIG_WDT_SP805_BASE + (x))
#define LOAD 0x000
#define CTRL 0x008
#define INTCLR 0x00c
#define LOCK 0xc00
#define PID0 0xfe0

static u32 load;

static int sp805_probe(void)
{
	return (readl(WDT(PID0)) & 0xff) == 0x05 ? 0 : -1;
}

static void sp805_kick(void)
{
	if (!load)
		return;
	writel(0x1acce551, WDT(LOCK));
	writel(load, WDT(LOAD));
	writel(0, WDT(LOCK));
}

static void sp805_start(u32 seconds)
{
	load = seconds * (BOARD_SP805_CLK / 2); /* resets on the second expiry */
	writel(0x1acce551, WDT(LOCK));
	writel(load, WDT(LOAD));
	writel(1, WDT(INTCLR));
	writel(3, WDT(CTRL)); /* INTEN | RESEN */
	writel(0, WDT(LOCK));
}

static void sp805_stop(void)
{
	writel(0x1acce551, WDT(LOCK));
	writel(0, WDT(CTRL));
	writel(0, WDT(LOCK));
	load = 0;
}

const struct wdt_ops wdt_sp805_ops = { "sp805", sp805_probe, sp805_start, sp805_kick, sp805_stop, NULL };
