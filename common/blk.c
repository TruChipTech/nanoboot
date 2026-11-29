// SPDX-License-Identifier: MIT
/* Block device registry, partition access and filesystem dispatch. */
#include <nanoboot.h>

static struct blk_dev *devs;
static bool probed;

int part_lookup(struct blk_dev *d, int partno, u64 *start, u64 *size);

void blk_register(struct blk_dev *d)
{
	struct blk_dev **pp = &devs;

	while (*pp)
		pp = &(*pp)->next;
	d->next = NULL;
	*pp = d;
}

void storage_init(void)
{
	if (probed)
		return;
	probed = true;
#ifdef CONFIG_VIRTIO_BLK
	virtio_blk_probe();
#endif
#ifdef CONFIG_SDHCI
	sdhci_probe();
#endif
}

/* Quiesce DMA capable devices before the OS takes over. */
void storage_shutdown(void)
{
#ifdef CONFIG_VIRTIO_MMIO
	virtio_reset_all();
#endif
#ifdef CONFIG_VIRTIO_NET
	virtio_net_stop();
#endif
	devs = NULL;
	probed = false;
}

struct blk_dev *blk_find(const char *name)
{
	storage_init();
	for (struct blk_dev *d = devs; d; d = d->next)
		if (!strcmp(d->name, name))
			return d;
	return NULL;
}

void blk_list(void)
{
	storage_init();
	if (!devs)
		printf("no block devices\n");
	for (struct blk_dev *d = devs; d; d = d->next) {
		printf("%s: %llu MiB\n", d->name, (unsigned long long)(d->lba_count >> 11));
#ifdef CONFIG_PARTITIONS
		part_list(d);
#endif
	}
}

int part_open(const char *dev, int partno, struct part *p)
{
	p->dev = blk_find(dev);
	if (!p->dev) {
		err("no such block device '%s'\n", dev);
		return -1;
	}
	p->start = 0;
	p->size = p->dev->lba_count;
	if (partno == 0)
		return 0;
#ifdef CONFIG_PARTITIONS
	if (!part_lookup(p->dev, partno, &p->start, &p->size))
		return 0;
#endif
	err("%s: partition %d not found\n", dev, partno);
	return -1;
}

int part_read(struct part *p, u64 lba, u32 n, void *buf)
{
	if (lba > p->size || n > p->size - lba)
		return -1;
	while (n) {
		u32 c = MIN(n, 2048U); /* 1 MiB per request keeps the watchdog fed */

		if (p->dev->read(p->dev, p->start + lba, c, buf))
			return -1;
		wdt_kick();
		lba += c;
		n -= c;
		buf = (u8 *)buf + c * 512;
	}
	return 0;
}

int part_write(struct part *p, u64 lba, u32 n, const void *buf)
{
	if (lba > p->size || n > p->size - lba || !p->dev->write)
		return -1;
	while (n) {
		u32 c = MIN(n, 2048U);

		if (p->dev->write(p->dev, p->start + lba, c, buf))
			return -1;
		wdt_kick();
		lba += c;
		n -= c;
		buf = (const u8 *)buf + c * 512;
	}
	return 0;
}

/* Byte granular read through a one-sector bounce buffer. */
int part_read_bytes(struct part *p, u64 off, void *buf, u32 len)
{
	static u8 sect[512] ALIGNED(8);
	u8 *d = buf;

	while (len) {
		u32 o = off & 511, n = MIN(512 - o, len);

		if (o == 0 && len >= 512) {
			n = len & ~511U;
			if (part_read(p, off >> 9, n >> 9, d))
				return -1;
		} else {
			if (part_read(p, off >> 9, 1, sect))
				return -1;
			memcpy(d, sect + o, n);
		}
		off += n;
		d += n;
		len -= n;
	}
	return 0;
}

static int fs_op(struct part *p, const char *path, void *buf, ulong max, ulong *len, bool ls)
{
	int rc = -2; /* -2: filesystem not recognised */

#ifdef CONFIG_FS_FAT
	rc = fat_read(p, path, buf, max, len, ls);
#endif
#ifdef CONFIG_FS_EXT4
	if (rc == -2)
		rc = ext4_read(p, path, buf, max, len, ls);
#endif
	if (rc == -2)
		err("no supported filesystem (FAT/ext4) on partition\n");
	return rc;
}

int fs_read(struct part *p, const char *path, void *buf, ulong max, ulong *len)
{
	return fs_op(p, path, buf, max, len, false);
}

int fs_ls(struct part *p, const char *path)
{
	return fs_op(p, path, NULL, 0, NULL, true);
}
