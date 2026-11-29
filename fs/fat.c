// SPDX-License-Identifier: MIT
/* Read-only FAT12/16/32 with long file names. */
#include <nanoboot.h>

static struct {
	struct part *p;
	u32 bps, cluster_bytes, type, root_clus, root_ents, clusters;
	u64 fat_off, root_off, data_off;
	u64 cache_sec;
	u8 cache[512];
} fs;

struct dirent {
	char name[256];
	u32 clus, size;
	bool dir;
};

static int mount(struct part *p)
{
	u8 b[512];
	u32 spc, rsvd, nfats, fatsz, total, root_secs;

	if (part_read(p, 0, 1, b))
		return -1;
	fs.bps = get_le16(b + 11);
	spc = b[13];
	nfats = b[16];
	if (get_le16(b + 510) != 0xaa55 || (b[0] != 0xeb && b[0] != 0xe9) || !nfats || !spc ||
	    (spc & (spc - 1)) || (fs.bps != 512 && fs.bps != 1024 && fs.bps != 2048 && fs.bps != 4096))
		return -2;
	rsvd = get_le16(b + 14);
	fs.root_ents = get_le16(b + 17);
	fatsz = get_le16(b + 22) ? get_le16(b + 22) : get_le32(b + 36);
	total = get_le16(b + 19) ? get_le16(b + 19) : get_le32(b + 32);
	root_secs = (fs.root_ents * 32 + fs.bps - 1) / fs.bps;
	if (!fatsz || total < rsvd + nfats * fatsz + root_secs)
		return -2;
	fs.clusters = (total - (rsvd + nfats * fatsz + root_secs)) / spc;
	fs.type = fs.clusters < 4085 ? 12 : fs.clusters < 65525 ? 16 : 32;
	fs.root_clus = fs.type == 32 ? get_le32(b + 44) : 0;
	fs.cluster_bytes = spc * fs.bps;
	fs.fat_off = (u64)rsvd * fs.bps;
	fs.root_off = fs.fat_off + (u64)nfats * fatsz * fs.bps;
	fs.data_off = fs.root_off + (u64)root_secs * fs.bps;
	fs.cache_sec = ~0ULL;
	fs.p = p;
	return 0;
}

static int fat_byte(u64 off)
{
	if (fs.cache_sec != off / 512) {
		if (part_read(fs.p, off / 512, 1, fs.cache))
			return -1;
		fs.cache_sec = off / 512;
	}
	return fs.cache[off % 512];
}

/* Next cluster in the chain; 0 = end of chain or error. */
static u32 fat_next(u32 c)
{
	u32 v = 0, n = fs.type == 12 ? 2 : fs.type / 8;
	u64 off = fs.fat_off + (fs.type == 12 ? c + c / 2 : c * (u64)n);

	for (u32 i = 0; i < n; i++) {
		int b = fat_byte(off + i);

		if (b < 0)
			return 0;
		v |= (u32)b << (8 * i);
	}
	if (fs.type == 12)
		v = (c & 1) ? v >> 4 : v & 0xfff;
	else if (fs.type == 32)
		v &= 0x0fffffff;
	return (v >= 2 && v < fs.clusters + 2) ? v : 0;
}

static u64 clus_off(u32 c)
{
	return fs.data_off + (u64)(c - 2) * fs.cluster_bytes;
}

/*
 * Walk a directory (clus 0 = FAT12/16 root). If @want is set, return 0 with
 * *out filled when found; otherwise print a listing.
 */
static int walk(u32 clus, const char *want, struct dirent *out)
{
	static struct dirent d;
	u8 e[32], sum = 0;
	u32 idx = 0, lfn_left = 0;
	bool fixed = clus == 0, have_lfn = false;

	for (;; idx++) {
		u64 off;

		if (fixed) {
			if (idx >= fs.root_ents)
				break;
			off = fs.root_off + idx * 32;
		} else {
			u32 per = fs.cluster_bytes / 32;

			if (idx && idx % per == 0 && !(clus = fat_next(clus)))
				break;
			off = clus_off(clus) + (idx % per) * 32;
		}
		if (part_read_bytes(fs.p, off, e, 32))
			return -1;
		if (e[0] == 0)
			break;
		if (e[0] == 0xe5)
			continue;
		if (e[11] == 0x0f) { /* long name fragment */
			static const u8 pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
			u32 seq = e[0] & 0x3f;

			if (e[0] & 0x40) {
				memset(d.name, 0, sizeof(d.name));
				lfn_left = seq;
				sum = e[13];
				have_lfn = true;
			}
			if (!seq || seq != lfn_left || seq > 19 || e[13] != sum) {
				lfn_left = 0;
				have_lfn = false;
				continue;
			}
			for (int i = 0; i < 13; i++) {
				u16 ch = get_le16(e + pos[i]);

				d.name[(seq - 1) * 13 + i] = (ch == 0xffff) ? 0 : ch < 0x80 ? ch : '?';
			}
			lfn_left--;
			continue;
		}
		if (e[11] & 0x08) { /* volume label */
			lfn_left = 0;
			have_lfn = false;
			continue;
		}
		{
			u8 s = 0;
			int n = 0;

			for (int i = 0; i < 11; i++)
				s = ((s & 1) << 7) + (s >> 1) + e[i];
			if (lfn_left != 0 || !have_lfn || !d.name[0] || s != sum) {
				/* no (valid) long name: build one from the 8.3 entry */
				for (int i = 0; i < 8 && e[i] != ' '; i++)
					d.name[n++] = (e[12] & 0x08) && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i];
				if (e[8] != ' ')
					d.name[n++] = '.';
				for (int i = 8; i < 11 && e[i] != ' '; i++)
					d.name[n++] = (e[12] & 0x10) && e[i] >= 'A' && e[i] <= 'Z' ? e[i] + 32 : e[i];
				d.name[n] = 0;
			}
		}
		d.dir = e[11] & 0x10;
		d.clus = (u32)get_le16(e + 20) << 16 | get_le16(e + 26);
		d.size = get_le32(e + 28);
		if (!want)
			printf("%10u %s%s\n", d.size, d.name, d.dir ? "/" : "");
		else if (!strcasecmp(d.name, want)) {
			*out = d;
			return 0;
		}
		d.name[0] = 0;
		lfn_left = 0;
		have_lfn = false;
	}
	return want ? -1 : 0;
}

int fat_read(struct part *p, const char *path, void *buf, ulong max, ulong *len, bool ls)
{
	static struct dirent d;
	char comp[256];
	u32 clus, left;
	u8 *dst = buf;
	int rc = mount(p);

	if (rc)
		return rc;
	d.clus = fs.root_clus;
	d.dir = true;
	while (*path == '/')
		path++;
	while (*path) {
		const char *e = strchr(path, '/');
		size_t l = e ? (size_t)(e - path) : strlen(path);

		if (!d.dir || l >= sizeof(comp))
			goto notfound;
		strlcpy(comp, path, l + 1);
		if (walk(d.clus, comp, &d))
			goto notfound;
		if (d.dir && d.clus == 0)
			d.clus = fs.root_clus; /* ".." of a first-level directory */
		path += l;
		while (*path == '/')
			path++;
	}
	if (ls)
		return d.dir ? walk(d.clus, NULL, NULL) : -1;
	if (d.dir || d.size > max) {
		err("fat: '%s' is %s\n", comp, d.dir ? "a directory" : "too large");
		return -1;
	}
	for (clus = d.clus, left = d.size; left;) {
		u32 first = clus, n = 1, bytes;

		if (clus < 2)
			return -1;
		/* coalesce physically contiguous clusters into one read */
		while ((u64)n * fs.cluster_bytes < left && (clus = fat_next(clus)) == first + n)
			n++;
		if ((u64)n * fs.cluster_bytes >= left)
			clus = 0;
		bytes = MIN((u64)n * fs.cluster_bytes, left);
		if (part_read_bytes(fs.p, clus_off(first), dst, bytes))
			return -1;
		dst += bytes;
		left -= bytes;
		if (left && !clus)
			return -1; /* chain shorter than the file size */
	}
	*len = d.size;
	return 0;
notfound:
	err("fat: file not found\n");
	return -1;
}
