// SPDX-License-Identifier: MIT
/*
 * CFI parallel NOR flash, Intel/Sharp command set (0x0001), 32-bit bus made
 * of two 16-bit chips - the layout of QEMU's pflash and of many real boards.
 * Reads are plain memory accesses (see flash_ptr()).
 */
#include <nanoboot.h>
#include <board.h>

#define CMD(c) ((u32)(c) * 0x00010001U)
#define FLASH(off) ((ulong)CONFIG_FLASH_BASE + (off))
#define ST_READY CMD(0x80)
#define ST_ERROR CMD(0x3a)

const struct flash_part *flash_part(const char *name)
{
	for (const struct flash_part *p = board_flash_parts; p->name; p++)
		if (!strcmp(p->name, name))
			return p;
	return NULL;
}

static int wait_ready(ulong addr)
{
	u64 end = time_us() + 5000000;
	u32 st;

	do {
		st = readl(addr);
		if ((st & ST_READY) == ST_READY) {
			if (st & ST_ERROR) {
				writel(CMD(0x50), addr); /* clear status */
				return -1;
			}
			return 0;
		}
	} while (time_us() < end);
	return -1;
}

int flash_erase(u32 off, u32 len)
{
	int rc = 0;

	if ((off | len) & (BOARD_FLASH_SECT - 1) || off + len > BOARD_FLASH_SIZE)
		return -1;
	for (; len && !rc; off += BOARD_FLASH_SECT, len -= BOARD_FLASH_SECT) {
		writel(CMD(0x20), FLASH(off));
		writel(CMD(0xd0), FLASH(off));
		rc = wait_ready(FLASH(off));
		wdt_kick();
	}
	writel(CMD(0xff), FLASH(0)); /* back to read-array mode */
	return rc;
}

int flash_program(u32 off, const void *buf, u32 len)
{
	const u8 *p = buf;
	int rc = 0;

	if (off + len > BOARD_FLASH_SIZE)
		return -1;
	while (len && !rc) {
		u32 base = off & ~3U, skip = off & 3, n = MIN(4 - skip, len);
		u8 w[4] = { 0xff, 0xff, 0xff, 0xff }; /* 1 bits leave cells untouched */

		memcpy(w + skip, p, n);
		writel(CMD(0x40), FLASH(base));
		writel(get_le32(w), FLASH(base));
		rc = wait_ready(FLASH(base));
		off += n;
		p += n;
		len -= n;
		if ((off & 0xffff) == 0)
			wdt_kick();
	}
	writel(CMD(0xff), FLASH(0));
	if (!rc && memcmp(flash_ptr(off - (p - (const u8 *)buf)), buf, p - (const u8 *)buf))
		rc = -2; /* verify failed (programming over non-erased cells?) */
	return rc;
}

int flash_write(u32 off, const void *buf, u32 len)
{
	if (flash_erase(off, ALIGN_UP(len, BOARD_FLASH_SECT)))
		return -1;
	return flash_program(off, buf, len);
}
