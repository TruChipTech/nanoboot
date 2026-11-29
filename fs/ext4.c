// SPDX-License-Identifier: MIT
/* Read-only ext2/ext3/ext4: extents and classic block maps, linear directory scan. */
#include <nanoboot.h>

#define EXT4_MAX_BS 4096
#define INCOMPAT_META_BG 0x0010
#define INCOMPAT_64BIT 0x0080
#define INCOMPAT_INLINE_DATA 0x8000
#define EXTENTS_FL 0x80000

static struct {
	struct part *p;
	u32 bs, inodes_per_group, inode_size, desc_size, first_data_block;
	bool is64;
} fs;
static u8 xbuf[EXT4_MAX_BS], dbuf[EXT4_MAX_BS];
static u8 inode[160];

static int rd_block(u64 blk, void *buf)
{
	return part_read_bytes(fs.p, blk * fs.bs, buf, fs.bs);
}

static int mount(struct part *p)
{
	u8 sb[512];
	u32 incompat;

	if (part_read_bytes(p, 1024, sb, sizeof(sb)) || get_le16(sb + 56) != 0xef53)
		return -2;
	if (get_le32(sb + 24) > 2) {
		err("ext4: block size above 4 KiB is not supported\n");
		return -1;
	}
	fs.p = p;
	fs.bs = 1024U << get_le32(sb + 24);
	fs.first_data_block = get_le32(sb + 20);
	fs.inodes_per_group = get_le32(sb + 40);
	fs.inode_size = get_le32(sb + 76) ? get_le16(sb + 88) : 128;
	incompat = get_le32(sb + 96);
	fs.is64 = incompat & INCOMPAT_64BIT;
	fs.desc_size = fs.is64 ? get_le16(sb + 254) : 32;
	if (fs.bs > EXT4_MAX_BS || !fs.inodes_per_group || fs.desc_size < 32 || fs.inode_size < 128 ||
	    (incompat & (INCOMPAT_META_BG | INCOMPAT_INLINE_DATA))) {
		err("ext4: unsupported filesystem features\n");
		return -1;
	}
	return 0;
}

static int read_inode(u32 ino)
{
	u32 group = (ino - 1) / fs.inodes_per_group, index = (ino - 1) % fs.inodes_per_group;
	u8 desc[64];
	u64 table;

	if (!ino || part_read_bytes(fs.p, (u64)(fs.first_data_block + 1) * fs.bs + (u64)group * fs.desc_size,
				    desc, MIN(fs.desc_size, 64U)))
		return -1;
	table = get_le32(desc + 8);
	if (fs.is64 && fs.desc_size >= 64)
		table |= (u64)get_le32(desc + 40) << 32;
	return part_read_bytes(fs.p, table * fs.bs + (u64)index * fs.inode_size, inode, sizeof(inode));
}

static u64 inode_size(void)
{
	return get_le32(inode + 4) | (u64)get_le32(inode + 108) << 32;
}

/* Map logical block @lblk: *pblk (0 = hole) and the number of contiguous blocks. */
static int bmap(u32 lblk, u64 *pblk, u32 *run)
{
	const u8 *node = inode + 40;
	u32 ptrs = fs.bs / 4;

	*pblk = 0;
	*run = 1;
	if (get_le32(inode + 32) & EXTENTS_FL) {
		for (int level = 0; level < 6; level++) {
			u32 entries = get_le16(node + 2), depth = get_le16(node + 6), i;
			const u8 *e = node + 12;

			if (get_le16(node) != 0xf30a || entries > (level ? (fs.bs - 12) / 12 : 4))
				return -1;
			if (depth == 0) {
				for (i = 0; i < entries; i++, e += 12) {
					u32 start = get_le32(e), len = get_le16(e + 4);
					bool unwritten = len > 32768;

					if (unwritten)
						len -= 32768;
					if (lblk < start) { /* hole before this extent */
						*run = start - lblk;
						return 0;
					}
					if (lblk - start < len) {
						*run = len - (lblk - start);
						if (!unwritten)
							*pblk = ((u64)get_le16(e + 6) << 32 | get_le32(e + 8)) +
								(lblk - start);
						return 0;
					}
				}
				return 0; /* hole after the last extent */
			}
			for (i = 0; i + 1 < entries && get_le32(e + 12) <= lblk; i++)
				e += 12;
			if (!entries || rd_block((u64)get_le16(e + 8) << 32 | get_le32(e + 4), xbuf))
				return -1;
			node = xbuf;
		}
		return -1;
	}
	if (lblk < 12) {
		*pblk = get_le32(node + 4 * lblk);
		return 0;
	}
	lblk -= 12;
	if (lblk < ptrs) {
		if (!get_le32(node + 48))
			return 0;
		if (rd_block(get_le32(node + 48), xbuf))
			return -1;
		*pblk = get_le32(xbuf + 4 * lblk);
		return 0;
	}
	lblk -= ptrs;
	if (lblk / ptrs < ptrs) {
		u32 l1;

		if (!get_le32(node + 52))
			return 0;
		if (rd_block(get_le32(node + 52), xbuf))
			return -1;
		l1 = get_le32(xbuf + 4 * (lblk / ptrs));
		if (!l1)
			return 0;
		if (rd_block(l1, xbuf))
			return -1;
		*pblk = get_le32(xbuf + 4 * (lblk % ptrs));
		return 0;
	}
	err("ext4: triple indirect blocks are not supported\n");
	return -1;
}

/* Scan the directory in the current inode. Returns the inode number of @want. */
static int scan_dir(const char *want, size_t wl, u32 *found)
{
	u64 size = inode_size();
	u8 dir_inode[sizeof(inode)];

	memcpy(dir_inode, inode, sizeof(inode));
	for (u32 lblk = 0; (u64)lblk * fs.bs < size; lblk++) {
		u64 pblk;
		u32 run;

		memcpy(inode, dir_inode, sizeof(inode));
		if (bmap(lblk, &pblk, &run))
			return -1;
		if (!pblk)
			continue;
		if (rd_block(pblk, dbuf))
			return -1;
		for (u32 off = 0; off + 8 <= fs.bs;) {
			const u8 *e = dbuf + off;
			u32 ino = get_le32(e), rec = get_le16(e + 4), nl = e[6];

			if (rec < 8 || off + rec > fs.bs || nl > rec - 8)
				break;
			if (ino && !want) {
				printf("%c %.*s\n", e[7] == 2 ? 'd' : '-', (int)nl, (const char *)e + 8);
			} else if (ino && nl == wl && !memcmp(e + 8, want, wl)) {
				*found = ino;
				return 0;
			}
			off += rec;
		}
	}
	return want ? -1 : 0;
}

int ext4_read(struct part *p, const char *path, void *buf, ulong max, ulong *len, bool ls)
{
	u32 ino = 2;
	u64 size, done = 0;
	u8 *dst = buf;
	int rc = mount(p);

	if (rc)
		return rc;
	if (read_inode(ino))
		return -1;
	while (*path == '/')
		path++;
	while (*path) {
		const char *e = strchr(path, '/');
		size_t l = e ? (size_t)(e - path) : strlen(path);

		if ((get_le16(inode) & 0xf000) != 0x4000 || scan_dir(path, l, &ino) || read_inode(ino)) {
			err("ext4: file not found\n");
			return -1;
		}
		path += l;
		while (*path == '/')
			path++;
	}
	if (ls)
		return (get_le16(inode) & 0xf000) == 0x4000 ? scan_dir(NULL, 0, NULL) : -1;
	size = inode_size();
	if ((get_le16(inode) & 0xf000) != 0x8000 || size > max) {
		err("ext4: not a regular file or too large\n");
		return -1;
	}
	while (done < size) {
		u64 pblk, bytes;
		u32 run;

		if (bmap(done / fs.bs, &pblk, &run))
			return -1;
		bytes = MIN((u64)run * fs.bs, size - done);
		if (!pblk)
			memset(dst + done, 0, bytes);
		else if (part_read_bytes(fs.p, pblk * fs.bs, dst + done, bytes))
			return -1;
		done += bytes;
	}
	*len = size;
	return 0;
}
