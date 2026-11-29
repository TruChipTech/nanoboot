// SPDX-License-Identifier: MIT
/* MBR and GPT partition tables. Partition numbers start at 1. */
#include <nanoboot.h>

static u8 sect[512] ALIGNED(8);

static int gpt_entry(struct blk_dev *d, int partno, u64 *start, u64 *size)
{
	u64 lba;
	u32 count, esize;

	if (d->read(d, 1, 1, sect) || memcmp(sect, "EFI PART", 8))
		return -1;
	lba = get_le64(sect + 72);
	count = get_le32(sect + 80);
	esize = get_le32(sect + 84);
	if (partno < 1 || (u32)partno > count || esize < 128 || esize > 512 || 512 % esize)
		return -1;
	if (d->read(d, lba + (u64)(partno - 1) * esize / 512, 1, sect))
		return -1;
	const u8 *e = sect + ((partno - 1) * esize) % 512;
	if (!get_le64(e) && !get_le64(e + 8))
		return -1; /* unused entry */
	*start = get_le64(e + 32);
	*size = get_le64(e + 40) - *start + 1;
	return 0;
}

int part_lookup(struct blk_dev *d, int partno, u64 *start, u64 *size)
{
	const u8 *e;

	if (d->read(d, 0, 1, sect) || get_le16(sect + 510) != 0xaa55)
		return -1;
	if (sect[446 + 4] == 0xee) /* protective MBR */
		return gpt_entry(d, partno, start, size);
	if (partno < 1 || partno > 4)
		return -1;
	e = sect + 446 + 16 * (partno - 1);
	if (!e[4] || !get_le32(e + 12))
		return -1;
	*start = get_le32(e + 8);
	*size = get_le32(e + 12);
	return (*start + *size <= d->lba_count) ? 0 : -1;
}

void part_list(struct blk_dev *d)
{
	u64 start, size;

	for (int i = 1; i <= 16; i++)
		if (!part_lookup(d, i, &start, &size))
			printf("  %s:%d  start %llu, %llu MiB\n", d->name, i, (unsigned long long)start,
			       (unsigned long long)(size >> 11));
}
