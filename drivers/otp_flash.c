// SPDX-License-Identifier: MIT
/*
 * OTP fuse emulation in a NOR flash sector. NOR cells can only be programmed
 * from 1 to 0 without an erase, and this driver never erases, so the sector
 * behaves like a fuse bank:
 *   0x00  32 bytes  root key hash (stored inverted)
 *   0x20  16 bytes  rollback counter, unary (number of 0 bits)
 *   0x40   1 byte   lifecycle: bit0=0 key hash valid, bit1=0 secure boot enforced
 */
#include <nanoboot.h>
#include <board.h>

#define OTP ((const u8 *)flash_ptr(PART_OTP_OFF))
#define OTP_ROLLBACK 0x20
#define OTP_LIFECYCLE 0x40

int otp_read_key_hash(u8 hash[32])
{
	if (OTP[OTP_LIFECYCLE] & 1)
		return 1;
	for (int i = 0; i < 32; i++)
		hash[i] = ~OTP[i];
	return 0;
}

bool otp_secure_enabled(void)
{
	return !(OTP[OTP_LIFECYCLE] & 2);
}

u32 otp_read_rollback(void)
{
	u32 n = 0;

	for (int i = 0; i < OTP_ROLLBACK_MAX; i++)
		n += !(OTP[OTP_ROLLBACK + i / 8] & (1 << (i % 8)));
	return n;
}

#ifndef SPL_BUILD
static int burn_lifecycle(u8 clear_mask)
{
	u8 v = ~clear_mask;

	return flash_program(PART_OTP_OFF + OTP_LIFECYCLE, &v, 1);
}

int otp_burn_key_hash(const u8 hash[32])
{
	u8 inv[32];

	if (!(OTP[OTP_LIFECYCLE] & 1))
		return -1; /* already programmed */
	for (int i = 0; i < 32; i++)
		inv[i] = ~hash[i];
	if (flash_program(PART_OTP_OFF, inv, 32))
		return -1;
	return burn_lifecycle(1);
}

int otp_burn_secure(void)
{
	return burn_lifecycle(2);
}

int otp_burn_rollback(u32 version)
{
	u8 bits[OTP_ROLLBACK_MAX / 8];

	if (version > OTP_ROLLBACK_MAX)
		return -1;
	if (version <= otp_read_rollback())
		return 0;
	memset(bits, 0xff, sizeof(bits));
	for (u32 i = 0; i < version; i++)
		bits[i / 8] &= ~(1 << (i % 8));
	return flash_program(PART_OTP_OFF + OTP_ROLLBACK, bits, sizeof(bits));
}
#endif
