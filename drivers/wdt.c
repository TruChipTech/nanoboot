// SPDX-License-Identifier: MIT
#include <nanoboot.h>

static const struct wdt_ops *const drivers[] = {
#ifdef CONFIG_WDT_I6300ESB
	&wdt_i6300esb_ops,
#endif
#ifdef CONFIG_WDT_SP805
	&wdt_sp805_ops,
#endif
};
static const struct wdt_ops *wdt;
static bool reset_flag;

void wdt_init(void)
{
	for (unsigned i = 0; i < ARRAY_SIZE(drivers) && !wdt; i++) {
		if (drivers[i]->probe() == 0)
			wdt = drivers[i];
	}
	if (wdt && wdt->was_reset)
		reset_flag = wdt->was_reset();
}

bool wdt_present(void) { return wdt != NULL; }
bool wdt_was_reset(void) { return reset_flag; }

void wdt_start(u32 seconds)
{
	if (wdt)
		wdt->start(seconds);
}

void wdt_kick(void)
{
	if (wdt)
		wdt->kick();
}

void wdt_stop(void)
{
	if (wdt)
		wdt->stop();
}
