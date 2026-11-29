// SPDX-License-Identifier: MIT
/*
 * Image locations:
 *   flash:<partition>        raw image in a boot-flash partition
 *   <blkdev>:<part>          raw image in a disk partition (0 = whole disk)
 *   <blkdev>:<part>:<path>   file on a FAT / ext4 filesystem
 */
#include <nanoboot.h>

struct loc {
	const struct flash_part *fp;
	struct part part;
	const char *path;
};

static int parse(const char *src, struct loc *l)
{
	char dev[16];
	const char *c = strchr(src, ':'), *c2;

	memset(l, 0, sizeof(*l));
	if (!c || (size_t)(c - src) >= sizeof(dev))
		goto bad;
	strlcpy(dev, src, c - src + 1);
	if (!strcmp(dev, "flash")) {
		l->fp = flash_part(c + 1);
		if (!l->fp)
			err("no flash partition '%s'\n", c + 1);
		return l->fp ? 0 : -1;
	}
	c2 = strchr(c + 1, ':');
	l->path = c2 ? c2 + 1 : NULL;
	return part_open(dev, strtoull(c + 1, NULL, 10), &l->part);
bad:
	err("bad image location '%s'\n", src);
	return -1;
}

/* Size of a self-describing image (FIT or NanoBoot container), 0 if unknown. */
static ulong image_size(const u8 *h)
{
	if (get_be32(h) == FDT_MAGIC)
		return get_be32(h + 4);
	if (get_le32(h) == NBIMG_MAGIC)
		return NBIMG_HDR_SIZE + get_le32(h + 40) + get_le32(h + 44);
	return 0;
}

int image_load(const char *src, void *addr, ulong max, ulong *len)
{
	struct loc l;
	ulong size;

	if (parse(src, &l))
		return -1;
	if (l.fp) {
		size = image_size(flash_ptr(l.fp->off));
		if (!size || size > l.fp->size || size > max) {
			err("%s: no valid image\n", src);
			return -1;
		}
		memcpy(addr, flash_ptr(l.fp->off), size);
	} else if (l.path) {
		if (fs_read(&l.part, l.path, addr, max, &size))
			return -1;
	} else {
		if (part_read(&l.part, 0, 1, addr))
			return -1;
		size = image_size(addr);
		if (!size || size > max || ALIGN_UP(size, 512) / 512 > l.part.size) {
			err("%s: no valid image\n", src);
			return -1;
		}
		if (size > 512 && part_read(&l.part, 1, (ALIGN_UP(size, 512) / 512) - 1, (u8 *)addr + 512))
			return -1;
	}
	*len = size;
	return 0;
}

int image_store(const char *src, const void *addr, ulong len)
{
	struct loc l;

	if (parse(src, &l))
		return -1;
	if (l.fp) {
		if (len > l.fp->size)
			return -1;
		return flash_write(l.fp->off, addr, len);
	}
	if (l.path) {
		err("%s: cannot write files (read-only filesystems)\n", src);
		return -1;
	}
	return part_write(&l.part, 0, ALIGN_UP(len, 512) / 512, addr);
}
