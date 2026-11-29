// SPDX-License-Identifier: MIT
#include <nanoboot.h>
#include <board.h>

#define DR   0x00
#define FR   0x18
#define IBRD 0x24
#define FBRD 0x28
#define LCRH 0x2c
#define CR   0x30
#define FR_TXFF 0x20
#define FR_RXFE 0x10

static int pending = -1; /* character that was waiting when we initialised */

void serial_init(void)
{
	u32 div = (u32)(((u64)BOARD_UART_CLK * 4) / BOARD_UART_BAUD); /* 16.6 fixed point */

	/* Already set up by the previous stage: leave it alone, keep typed-ahead input. */
	if ((readl(BOARD_UART_BASE + CR) & 0x301) == 0x301 && (readl(BOARD_UART_BASE + LCRH) & 0x70) == 0x70)
		return;
	/* Enabling the FIFO flushes it: rescue a key that is being held down at reset. */
	while (!(readl(BOARD_UART_BASE + FR) & FR_RXFE))
		pending = readl(BOARD_UART_BASE + DR) & 0xff;
	writel(0, BOARD_UART_BASE + CR);
	writel(div >> 6, BOARD_UART_BASE + IBRD);
	writel(div & 0x3f, BOARD_UART_BASE + FBRD);
	writel(0x70, BOARD_UART_BASE + LCRH);  /* 8N1, FIFO */
	writel(0x301, BOARD_UART_BASE + CR);   /* UARTEN | TXE | RXE */
}

void serial_putc(char c)
{
	while (readl(BOARD_UART_BASE + FR) & FR_TXFF)
		;
	writel((u8)c, BOARD_UART_BASE + DR);
}

int serial_tstc(void)
{
	return pending >= 0 || !(readl(BOARD_UART_BASE + FR) & FR_RXFE);
}

int serial_getc(void)
{
	int c = pending;

	pending = -1;
	if (c >= 0)
		return c;
	while (!serial_tstc())
		wdt_kick();
	return readl(BOARD_UART_BASE + DR) & 0xff;
}
