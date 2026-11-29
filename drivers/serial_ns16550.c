// SPDX-License-Identifier: MIT
#include <nanoboot.h>
#include <board.h>

#define REG(n) (BOARD_UART_BASE + ((n) << BOARD_UART_SHIFT))
#define THR 0
#define DLL 0
#define DLM 1
#define FCR 2
#define LCR 3
#define MCR 4
#define LSR 5

static int pending = -1; /* character that was waiting when we initialised */

void serial_init(void)
{
	u32 div = BOARD_UART_CLK / (16 * BOARD_UART_BAUD);

	/* Already set up by the previous stage (FIFOs on, 8N1): keep typed-ahead input. */
	if ((readb(REG(FCR)) & 0xc0) == 0xc0 && readb(REG(LCR)) == 0x03)
		return;
	/* Resetting the FIFO loses a key that is being held down at reset: rescue it. */
	while (readb(REG(LSR)) & 1)
		pending = readb(REG(THR));
	writeb(0x00, REG(1));          /* no interrupts */
	writeb(0x80, REG(LCR));        /* DLAB */
	writeb(div & 0xff, REG(DLL));
	writeb(div >> 8, REG(DLM));
	writeb(0x03, REG(LCR));        /* 8N1 */
	writeb(0x07, REG(FCR));        /* FIFO on, cleared */
	writeb(0x03, REG(MCR));
}

void serial_putc(char c)
{
	while (!(readb(REG(LSR)) & 0x20))
		;
	writeb(c, REG(THR));
}

int serial_tstc(void)
{
	return pending >= 0 || (readb(REG(LSR)) & 1);
}

int serial_getc(void)
{
	int c = pending;

	pending = -1;
	if (c >= 0)
		return c;
	while (!serial_tstc())
		wdt_kick();
	return readb(REG(THR));
}
