/* SPDX-License-Identifier: MIT */
/* Main-stage only interfaces. */
#ifndef NB_MAIN_H
#define NB_MAIN_H

/* ------------------------------------------------------------ environment */
void env_init(void);
const char *env_get(const char *key);
ulong env_get_ulong(const char *key, ulong def);
int env_set(const char *key, const char *val);
int env_set_ulong(const char *key, ulong val);
int env_save(void);
void env_print(void);
void env_default(void);
bool env_writable(const char *key);

/* ------------------------------------------------------------ device tree */
#define FDT_MAGIC 0xd00dfeed
int fdt_check(const void *fdt);
u32 fdt_totalsize(const void *fdt);
int fdt_path_offset(const void *fdt, const char *path);
int fdt_subnode(const void *fdt, int parent, const char *name);
int fdt_first_subnode(const void *fdt, int parent);
int fdt_next_subnode(const void *fdt, int node);
const char *fdt_node_name(const void *fdt, int node);
const void *fdt_getprop(const void *fdt, int node, const char *name, int *len);
const char *fdt_getstr(const void *fdt, int node, const char *name);
int fdt_get_u32(const void *fdt, int node, const char *name, u32 *val);
int fdt_get_addr(const void *fdt, int node, const char *name, u64 *val);
bool fdt_compatible(const void *fdt, int node, const char *compat);
/* Editing (the blob must first be given slack with fdt_open_into) */
int fdt_open_into(const void *fdt, void *buf, u32 bufsize);
int fdt_setprop(void *fdt, int node, const char *name, const void *val, int len);
int fdt_setprop_string(void *fdt, int node, const char *name, const char *s);
int fdt_setprop_u64(void *fdt, int node, const char *name, u64 v);
int fdt_delprop(void *fdt, int node, const char *name);
int fdt_add_subnode(void *fdt, int parent, const char *name);
int fdt_add_mem_rsv(void *fdt, u64 addr, u64 size);
void fdt_shrink(void *fdt, u32 slack);

extern const void *fw_fdt; /* device tree handed over by the previous stage */

/* ------------------------------------------------------------------- FIT */
struct fit_image {
	const void *data;
	u32 size;
	u64 load, entry;
	bool has_load, has_entry, gzip;
	u8 sha[32];
	int node;
	const char *name;
};
struct fit_conf {
	const void *fit;
	int node;
	const char *name;
	u32 rollback;
	struct fit_image kernel, fdt, ramdisk;
	bool has_fdt, has_ramdisk;
	bool signature_ok;
};
int fit_open(const void *fit, ulong len, const char *conf_name, struct fit_conf *c);
int fit_verify(struct fit_conf *c);
void fit_print(const void *fit);

/* ----------------------------------------------------------- block layer */
struct blk_dev {
	const char *name;
	u64 lba_count;
	int (*read)(struct blk_dev *d, u64 lba, u32 n, void *buf);
	int (*write)(struct blk_dev *d, u64 lba, u32 n, const void *buf);
	void *priv;
	struct blk_dev *next;
};
struct part {
	struct blk_dev *dev;
	u64 start, size; /* in 512-byte sectors */
};
void storage_init(void);
void storage_shutdown(void);
void blk_register(struct blk_dev *d);
struct blk_dev *blk_find(const char *name);
void blk_list(void);
int part_open(const char *dev, int partno, struct part *p);
void part_list(struct blk_dev *d);
int part_read(struct part *p, u64 lba, u32 n, void *buf);
int part_write(struct part *p, u64 lba, u32 n, const void *buf);
int part_read_bytes(struct part *p, u64 off, void *buf, u32 len);
int fs_read(struct part *p, const char *path, void *buf, ulong max, ulong *len);
int fs_ls(struct part *p, const char *path);
int fat_read(struct part *p, const char *path, void *buf, ulong max, ulong *len, bool ls);
int ext4_read(struct part *p, const char *path, void *buf, ulong max, ulong *len, bool ls);
void virtio_blk_probe(void);
void sdhci_probe(void);
void virtio_reset_all(void);

/* -------------------------------------------------------- image loading */
/* Parsed "flash:name" | "dev:part" | "dev:part:/path" location. */
int image_load(const char *src, void *addr, ulong max, ulong *len);
int image_store(const char *src, const void *addr, ulong len);

/* ----------------------------------------------------------------- boot */
#define BOOT_F_FALCON_SAVE 1 /* write falcon container instead of booting */
int boot_fit(void *fit, ulong len, const char *slot, int stage, int flags);
int boot_source(const char *src, const char *slot, int stage, int flags);
int bootflow_run(void);
int bootflow_slot(const char *slot);
void NORETURN recovery_mode(const char *why);
int recovery_install(void *img, ulong len);
int ymodem_receive(void *buf, ulong max, ulong *len, char *name, int name_len);

/* ---------------------------------------------------------------- shell */
struct cmd {
	const char *name;
	int (*fn)(int argc, char **argv);
	const char *help;
};
extern const struct cmd cmd_table[];
extern const int cmd_count;
void NORETURN shell_run(void);
int shell_exec(char *line);
int readline(const char *prompt, char *buf, int len, bool echo);

/* ------------------------------------------------------------------ net */
int net_dhcp(void);
int net_tftp(const char *file, void *addr, ulong max, ulong *len);
int virtio_net_init(u8 mac[6]);
int virtio_net_send(const void *pkt, u32 len);
int virtio_net_recv(void *pkt, u32 max);
void virtio_net_stop(void);

#endif
