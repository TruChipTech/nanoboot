// SPDX-License-Identifier: MIT
#include <nanoboot.h>

/* Nibble-wise CRC-32 (IEEE, reflected): 64 bytes of table instead of 1 KiB. */
static const u32 crc_tab[16] = {
	0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
	0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c,
};

u32 crc32(u32 crc, const void *buf, size_t len)
{
	const u8 *p = buf;

	crc = ~crc;
	while (len--) {
		crc ^= *p++;
		crc = crc_tab[crc & 15] ^ (crc >> 4);
		crc = crc_tab[crc & 15] ^ (crc >> 4);
	}
	return ~crc;
}

/* CRC-16/XMODEM used by YMODEM */
u16 crc16_ccitt(u16 crc, const u8 *buf, size_t len)
{
	while (len--) {
		crc ^= (u16)*buf++ << 8;
		for (int i = 0; i < 8; i++)
			crc = (crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1;
	}
	return crc;
}
