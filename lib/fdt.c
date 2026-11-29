// SPDX-License-Identifier: MIT
/*
 * Minimal flattened device tree library: bounds-checked reading (FIT images
 * are parsed before their signature is known to be good) plus the handful
 * of editing operations needed to patch the tree handed to the OS.
 *
 * Node handles are offsets of the FDT_BEGIN_NODE token inside the structure
 * block (root = 0). Editing invalidates handles of later nodes.
 */
#include <nanoboot.h>

#define FDT_BEGIN_NODE 1
#define FDT_END_NODE 2
#define FDT_PROP 3
#define FDT_NOP 4
#define FDT_END 9

#define H_TOTALSIZE 4
#define H_OFF_STRUCT 8
#define H_OFF_STRINGS 12
#define H_OFF_RSVMAP 16
#define H_VERSION 20
#define H_LAST_COMP 24
#define H_SIZE_STRINGS 32
#define H_SIZE_STRUCT 36
#define HDR_SIZE 40

#define hdr(fdt, f) get_be32((const u8 *)(fdt) + (f))
#define set_hdr(fdt, f, v) put_be32((u8 *)(fdt) + (f), v)
#define ALIGN4(x) (((x) + 3U) & ~3U)

u32 fdt_totalsize(const void *fdt)
{
	return hdr(fdt, H_TOTALSIZE);
}

int fdt_check(const void *fdt)
{
	u32 total, so, ss, to, ts, ro;

	if (!fdt || hdr(fdt, 0) != FDT_MAGIC)
		return -1;
	total = hdr(fdt, H_TOTALSIZE);
	so = hdr(fdt, H_OFF_STRUCT);
	ss = hdr(fdt, H_SIZE_STRUCT);
	to = hdr(fdt, H_OFF_STRINGS);
	ts = hdr(fdt, H_SIZE_STRINGS);
	ro = hdr(fdt, H_OFF_RSVMAP);
	if (hdr(fdt, H_VERSION) < 17 || hdr(fdt, H_LAST_COMP) > 17)
		return -1;
	if (total < HDR_SIZE || so < HDR_SIZE || ro < HDR_SIZE || (so & 3) || (ss & 3) || ss < 16)
		return -1;
	if (so > total || ss > total - so || to > total || ts > total - to || ro > total - 16)
		return -1;
	if (ts && ((const char *)fdt)[to + ts - 1] != 0)
		return -1;
	/* the structure block must end with FDT_END */
	if (get_be32((const u8 *)fdt + so + ss - 4) != FDT_END)
		return -1;
	return 0;
}

/* Pointer to @len bytes at structure offset @off, NULL if out of range. */
static const u8 *sp(const void *fdt, u32 off, u32 len)
{
	u32 ss = hdr(fdt, H_SIZE_STRUCT);

	if (off > ss || len > ss - off)
		return NULL;
	return (const u8 *)fdt + hdr(fdt, H_OFF_STRUCT) + off;
}

/* Read the token at *off and advance *off past it and its payload. */
static u32 next_token(const void *fdt, u32 *off)
{
	const u8 *p = sp(fdt, *off, 4);
	u32 tag, o = *off + 4;

	if (!p)
		return FDT_END;
	tag = get_be32(p);
	switch (tag) {
	case FDT_BEGIN_NODE: {
		u32 ss = hdr(fdt, H_SIZE_STRUCT), n = 0;
		const char *name = (const char *)fdt + hdr(fdt, H_OFF_STRUCT) + o;

		while (o + n < ss && name[n])
			n++;
		if (o + n >= ss)
			return FDT_END;
		o += ALIGN4(n + 1);
		break;
	}
	case FDT_PROP: {
		const u8 *q = sp(fdt, o, 8);
		u32 len;

		if (!q)
			return FDT_END;
		len = get_be32(q);
		if (len > 0x7fffffff || !sp(fdt, o + 8, ALIGN4(len)))
			return FDT_END;
		o += 8 + ALIGN4(len);
		break;
	}
	case FDT_END_NODE:
	case FDT_NOP:
		break;
	default:
		return FDT_END;
	}
	*off = o;
	return tag;
}

/* Offset of the first token after the properties of @node. */
static u32 after_props(const void *fdt, int node)
{
	u32 off = node, prev, tag;

	if (next_token(fdt, &off) != FDT_BEGIN_NODE)
		return 0;
	do {
		prev = off;
		tag = next_token(fdt, &off);
	} while (tag == FDT_PROP || tag == FDT_NOP);
	return prev;
}

int fdt_first_subnode(const void *fdt, int parent)
{
	u32 off = after_props(fdt, parent), o = off;

	if (!off || next_token(fdt, &o) != FDT_BEGIN_NODE)
		return -1;
	return off;
}

int fdt_next_subnode(const void *fdt, int node)
{
	u32 off = node, prev, tag;
	int depth = 0;

	do {
		tag = next_token(fdt, &off);
		if (tag == FDT_BEGIN_NODE)
			depth++;
		else if (tag == FDT_END_NODE)
			depth--;
		else if (tag == FDT_END)
			return -1;
	} while (depth > 0);
	do {
		prev = off;
		tag = next_token(fdt, &off);
	} while (tag == FDT_NOP);
	return tag == FDT_BEGIN_NODE ? (int)prev : -1;
}

const char *fdt_node_name(const void *fdt, int node)
{
	u32 off = node;

	if (node < 0 || next_token(fdt, &off) != FDT_BEGIN_NODE)
		return "";
	return (const char *)fdt + hdr(fdt, H_OFF_STRUCT) + node + 4;
}

static bool name_eq(const char *node_name, const char *want, size_t len)
{
	bool unit = false;

	for (size_t i = 0; i < len; i++)
		unit |= want[i] == '@';
	if (strncmp(node_name, want, len))
		return false;
	/* "uart" matches "uart@1000" unless the query carries a unit address */
	return node_name[len] == 0 || (node_name[len] == '@' && !unit);
}

static int subnode_len(const void *fdt, int parent, const char *name, size_t len)
{
	for (int n = fdt_first_subnode(fdt, parent); n >= 0; n = fdt_next_subnode(fdt, n))
		if (name_eq(fdt_node_name(fdt, n), name, len))
			return n;
	return -1;
}

int fdt_subnode(const void *fdt, int parent, const char *name)
{
	return subnode_len(fdt, parent, name, strlen(name));
}

int fdt_path_offset(const void *fdt, const char *path)
{
	int node = 0;

	while (*path == '/')
		path++;
	while (*path && node >= 0) {
		const char *e = strchr(path, '/');
		size_t len = e ? (size_t)(e - path) : strlen(path);

		node = subnode_len(fdt, node, path, len);
		path += len;
		while (*path == '/')
			path++;
	}
	return node;
}

static const char *prop_name(const void *fdt, u32 nameoff)
{
	if (nameoff >= hdr(fdt, H_SIZE_STRINGS))
		return "";
	return (const char *)fdt + hdr(fdt, H_OFF_STRINGS) + nameoff;
}

/* Locate property @name of @node: structure offset of its FDT_PROP token. */
static int find_prop(const void *fdt, int node, const char *name)
{
	u32 off = node, prev, tag;

	if (node < 0 || next_token(fdt, &off) != FDT_BEGIN_NODE)
		return -1;
	for (;;) {
		prev = off;
		tag = next_token(fdt, &off);
		if (tag == FDT_NOP)
			continue;
		if (tag != FDT_PROP)
			return -1;
		if (!strcmp(prop_name(fdt, get_be32(sp(fdt, prev + 8, 4))), name))
			return prev;
	}
}

const void *fdt_getprop(const void *fdt, int node, const char *name, int *len)
{
	int p = find_prop(fdt, node, name);
	const u8 *q;

	if (len)
		*len = -1;
	if (p < 0)
		return NULL;
	q = sp(fdt, p, 12);
	if (len)
		*len = get_be32(q + 4);
	return q + 12;
}

/* String property, guaranteed NUL terminated (NULL otherwise). */
const char *fdt_getstr(const void *fdt, int node, const char *name)
{
	int len;
	const char *s = fdt_getprop(fdt, node, name, &len);

	return (s && len > 0 && s[len - 1] == 0) ? s : NULL;
}

int fdt_get_u32(const void *fdt, int node, const char *name, u32 *val)
{
	int len;
	const void *p = fdt_getprop(fdt, node, name, &len);

	if (!p || len != 4)
		return -1;
	*val = get_be32(p);
	return 0;
}

/* Address-like property stored in one or two cells. */
int fdt_get_addr(const void *fdt, int node, const char *name, u64 *val)
{
	int len;
	const void *p = fdt_getprop(fdt, node, name, &len);

	if (!p || (len != 4 && len != 8))
		return -1;
	*val = len == 4 ? get_be32(p) : get_be64(p);
	return 0;
}

bool fdt_compatible(const void *fdt, int node, const char *compat)
{
	int len;
	const char *p = fdt_getprop(fdt, node, "compatible", &len);

	while (p && len > 0) {
		size_t l = 0;

		while (l < (size_t)len && p[l])
			l++;
		if (l == (size_t)len)
			break;
		if (!strcmp(p, compat))
			return true;
		p += l + 1;
		len -= l + 1;
	}
	return false;
}

/* ---------------------------------------------------------------- editing */

/* Re-pack @fdt into @buf (rsvmap, struct, strings) leaving free space at the end. */
int fdt_open_into(const void *fdt, void *buf, u32 bufsize)
{
	const u8 *src = fdt;
	u8 *dst = buf;
	u32 rsv_size = 0, ss, ts, ro, need;

	if (fdt_check(fdt))
		return -1;
	ro = hdr(fdt, H_OFF_RSVMAP);
	for (;;) {
		if (ro + rsv_size + 16 > hdr(fdt, H_TOTALSIZE))
			return -1;
		rsv_size += 16;
		if (!get_be64(src + ro + rsv_size - 16) && !get_be64(src + ro + rsv_size - 8))
			break;
	}
	ss = hdr(fdt, H_SIZE_STRUCT);
	ts = hdr(fdt, H_SIZE_STRINGS);
	need = HDR_SIZE + rsv_size + ss + ts;
	if (need > bufsize)
		return -1;
	memmove(dst + HDR_SIZE, src + ro, rsv_size);
	memmove(dst + HDR_SIZE + rsv_size, src + hdr(fdt, H_OFF_STRUCT), ss);
	memmove(dst + HDR_SIZE + rsv_size + ss, src + hdr(fdt, H_OFF_STRINGS), ts);
	set_hdr(dst, 0, FDT_MAGIC);
	set_hdr(dst, H_TOTALSIZE, bufsize);
	set_hdr(dst, H_OFF_STRUCT, HDR_SIZE + rsv_size);
	set_hdr(dst, H_OFF_STRINGS, HDR_SIZE + rsv_size + ss);
	set_hdr(dst, H_OFF_RSVMAP, HDR_SIZE);
	set_hdr(dst, H_VERSION, 17);
	set_hdr(dst, H_LAST_COMP, 16);
	set_hdr(dst, 28, hdr(fdt, 28));
	set_hdr(dst, H_SIZE_STRINGS, ts);
	set_hdr(dst, H_SIZE_STRUCT, ss);
	return 0;
}

static u32 used_size(const void *fdt)
{
	return hdr(fdt, H_OFF_STRINGS) + hdr(fdt, H_SIZE_STRINGS);
}

/* Replace @oldlen bytes at structure offset @off with a @newlen byte gap. */
static u8 *splice(void *fdt, u32 off, u32 oldlen, u32 newlen)
{
	u8 *base = (u8 *)fdt + hdr(fdt, H_OFF_STRUCT);
	u32 used = used_size(fdt), tail = hdr(fdt, H_OFF_STRUCT) + off + oldlen;

	if (hdr(fdt, H_OFF_STRINGS) != hdr(fdt, H_OFF_STRUCT) + hdr(fdt, H_SIZE_STRUCT))
		return NULL; /* not in fdt_open_into() layout */
	if (used - oldlen + newlen > hdr(fdt, H_TOTALSIZE))
		return NULL;
	memmove(base + off + newlen, base + off + oldlen, used - tail);
	set_hdr(fdt, H_SIZE_STRUCT, hdr(fdt, H_SIZE_STRUCT) - oldlen + newlen);
	set_hdr(fdt, H_OFF_STRINGS, hdr(fdt, H_OFF_STRINGS) - oldlen + newlen);
	return base + off;
}

static int add_string(void *fdt, const char *s)
{
	char *tab = (char *)fdt + hdr(fdt, H_OFF_STRINGS);
	u32 size = hdr(fdt, H_SIZE_STRINGS), l = strlen(s) + 1;

	for (u32 o = 0; o < size; o += strlen(tab + o) + 1)
		if (!strcmp(tab + o, s))
			return o;
	if (used_size(fdt) + l > hdr(fdt, H_TOTALSIZE))
		return -1;
	memcpy(tab + size, s, l);
	set_hdr(fdt, H_SIZE_STRINGS, size + l);
	return size;
}

int fdt_setprop(void *fdt, int node, const char *name, const void *val, int len)
{
	int p = find_prop(fdt, node, name);
	u8 *q;

	if (p >= 0) {
		u32 old = get_be32(sp(fdt, p + 4, 4));

		q = splice(fdt, p + 12, ALIGN4(old), ALIGN4(len));
		if (!q)
			return -1;
		put_be32(q - 8, len);
	} else {
		int nameoff = add_string(fdt, name);
		u32 off = node;

		if (nameoff < 0 || next_token(fdt, &off) != FDT_BEGIN_NODE)
			return -1;
		q = splice(fdt, off, 0, 12 + ALIGN4(len));
		if (!q)
			return -1;
		put_be32(q, FDT_PROP);
		put_be32(q + 4, len);
		put_be32(q + 8, nameoff);
		q += 12;
	}
	memset(q, 0, ALIGN4(len));
	memcpy(q, val, len);
	return 0;
}

int fdt_setprop_string(void *fdt, int node, const char *name, const char *s)
{
	return fdt_setprop(fdt, node, name, s, strlen(s) + 1);
}

int fdt_setprop_u64(void *fdt, int node, const char *name, u64 v)
{
	u8 b[8];

	put_be64(b, v);
	return fdt_setprop(fdt, node, name, b, 8);
}

int fdt_delprop(void *fdt, int node, const char *name)
{
	int p = find_prop(fdt, node, name);

	if (p < 0)
		return 0;
	return splice(fdt, p, 12 + ALIGN4(get_be32(sp(fdt, p + 4, 4))), 0) ? 0 : -1;
}

int fdt_add_subnode(void *fdt, int parent, const char *name)
{
	int node = fdt_subnode(fdt, parent, name);
	u32 off, nl = ALIGN4(strlen(name) + 1);
	u8 *q;

	if (node >= 0)
		return node;
	off = after_props(fdt, parent);
	if (!off)
		return -1;
	q = splice(fdt, off, 0, 8 + nl);
	if (!q)
		return -1;
	put_be32(q, FDT_BEGIN_NODE);
	memset(q + 4, 0, nl);
	memcpy(q + 4, name, strlen(name));
	put_be32(q + 4 + nl, FDT_END_NODE);
	return off;
}

int fdt_add_mem_rsv(void *fdt, u64 addr, u64 size)
{
	u8 *p = (u8 *)fdt + hdr(fdt, H_OFF_RSVMAP);
	u32 used = used_size(fdt);

	if (used + 16 > hdr(fdt, H_TOTALSIZE))
		return -1;
	while (get_be64(p) || get_be64(p + 8)) {
		if (get_be64(p) == addr)
			return 0;
		p += 16;
	}
	memmove(p + 16, p, (u8 *)fdt + used - p);
	put_be64(p, addr);
	put_be64(p + 8, size);
	set_hdr(fdt, H_OFF_STRUCT, hdr(fdt, H_OFF_STRUCT) + 16);
	set_hdr(fdt, H_OFF_STRINGS, hdr(fdt, H_OFF_STRINGS) + 16);
	return 0;
}

/* Trim the blob to its contents plus @slack bytes of room for later fixups. */
void fdt_shrink(void *fdt, u32 slack)
{
	set_hdr(fdt, H_TOTALSIZE, ALIGN_UP(used_size(fdt) + slack, 8));
}
