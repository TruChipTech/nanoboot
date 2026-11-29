/* SPDX-License-Identifier: MIT */
/* NanoBoot - single public header shared by the SPL and the main stage. */
#ifndef NANOBOOT_H
#define NANOBOOT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define NB_VERSION "1.0.0"

#ifndef CONFIG_WDT_TIMEOUT
#define CONFIG_WDT_TIMEOUT 0
#endif

/* Fixed-width types spelled so that printf formats are the same on every target. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef unsigned long long u64;
typedef int s32;
typedef long long s64;
typedef unsigned long ulong;

#define NORETURN __attribute__((noreturn))
#define PACKED __attribute__((packed))
#define ALIGNED(n) __attribute__((aligned(n)))
#define WEAK __attribute__((weak))
#define USED __attribute__((used))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ALIGN_UP(x, a) (((x) + ((a) - 1)) & ~((__typeof__(x))(a) - 1))
#define ALIGN_DOWN(x, a) ((x) & ~((__typeof__(x))(a) - 1))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define IS_ENABLED(x) __is_enabled(x)
#define __is_enabled(x) ___is_enabled(x)
#define ___is_enabled(x) (sizeof(#x) == 2 && #x[0] == '1')

/* ------------------------------------------------------------------ MMIO */
static inline u8 readb(ulong a) { return *(volatile u8 *)a; }
static inline u16 readw(ulong a) { return *(volatile u16 *)a; }
static inline u32 readl(ulong a) { return *(volatile u32 *)a; }
static inline void writeb(u8 v, ulong a) { *(volatile u8 *)a = v; }
static inline void writew(u16 v, ulong a) { *(volatile u16 *)a = v; }
static inline void writel(u32 v, ulong a) { *(volatile u32 *)a = v; }

/* ------------------------------------------- unaligned / endian accessors */
static inline u16 get_le16(const void *p) { const u8 *b = p; return b[0] | b[1] << 8; }
static inline u32 get_le32(const void *p)
{
	const u8 *b = p;
	return b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24;
}
static inline u64 get_le64(const void *p) { return get_le32(p) | (u64)get_le32((const u8 *)p + 4) << 32; }
static inline u16 get_be16(const void *p) { const u8 *b = p; return b[0] << 8 | b[1]; }
static inline u32 get_be32(const void *p)
{
	const u8 *b = p;
	return (u32)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}
static inline u64 get_be64(const void *p) { return (u64)get_be32(p) << 32 | get_be32((const u8 *)p + 4); }
static inline void put_be16(void *p, u16 v) { u8 *b = p; b[0] = v >> 8; b[1] = v; }
static inline void put_be32(void *p, u32 v)
{
	u8 *b = p;
	b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}
static inline void put_be64(void *p, u64 v) { put_be32(p, v >> 32); put_be32((u8 *)p + 4, v); }
static inline void put_le32(void *p, u32 v)
{
	u8 *b = p;
	b[0] = v; b[1] = v >> 8; b[2] = v >> 16; b[3] = v >> 24;
}

/* ------------------------------------------------------------------- lib */
void *memcpy(void *d, const void *s, size_t n);
void *memmove(void *d, const void *s, size_t n);
void *memset(void *d, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
int strcasecmp(const char *a, const char *b);
char *strchr(const char *s, int c);
char *strstr(const char *h, const char *n);
size_t strlcpy(char *d, const char *s, size_t n);
u64 strtoull(const char *s, const char **end, int base);

int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int snprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
void puts(const char *s);
void putc(char c);
void hexdump_line(const u8 *p, int n);

/* Informational output is compiled out of silent (production) builds. */
#ifdef CONFIG_SILENT
#define info(...) do { } while (0)
#else
#define info(...) printf(__VA_ARGS__)
#endif
#define err(...) printf("ERROR: " __VA_ARGS__)

u32 crc32(u32 crc, const void *buf, size_t len);
long gunzip(const void *src, ulong srclen, void *dst, ulong dstmax);
u16 crc16_ccitt(u16 crc, const u8 *buf, size_t len);

struct sha256_ctx {
	u32 h[8];
	u64 len;
	u8 buf[64];
};
void sha256_init(struct sha256_ctx *c);
void sha256_update(struct sha256_ctx *c, const void *data, size_t len);
void sha256_final(struct sha256_ctx *c, u8 out[32]);
void sha256(const void *data, size_t len, u8 out[32]);

/* ------------------------------------------------------------------- RSA */
#define RSA_MAX_WORDS 128 /* 4096 bit */
struct rsa_pubkey {
	u32 nwords;      /* modulus length in 32-bit words */
	u32 n0inv;       /* -1 / n[0] mod 2^32 */
	const u32 *n;    /* modulus, least significant word first */
	const u32 *rr;   /* R^2 mod n */
	const char *name;
};
extern const struct rsa_pubkey nb_pubkey;
/* PKCS#1 v1.5 / SHA-256 / e=65537. Returns 0 if the signature is valid. */
int rsa_verify(const struct rsa_pubkey *key, const u8 *sig, u32 sig_len, const u8 hash[32]);

/* -------------------------------------------------------- security policy */
void secure_init(void);
bool secure_enforced(void);
/* Verify @sig over @hash with the built-in key. 0 = good signature. */
int secure_verify(const u8 hash[32], const u8 *sig, u32 sig_len);
/* Apply policy to a verification result: 0 = may proceed. */
int secure_policy(int verify_rc, const char *what);

int otp_read_key_hash(u8 hash[32]);   /* 0: programmed, 1: blank, <0: error */
int otp_burn_key_hash(const u8 hash[32]);
u32 otp_read_rollback(void);
int otp_burn_rollback(u32 version);
bool otp_secure_enabled(void);
int otp_burn_secure(void);
#define OTP_ROLLBACK_MAX 128

/* -------------------------------------------------------- NanoBoot image */
#define NBIMG_MAGIC 0x4d49424e /* "NBIM" */
#define NBIMG_HDR_SIZE 1024
#define NBIMG_T_MAIN 1
#define NBIMG_T_FALCON 2
#define NBIMG_T_FIRMWARE 3 /* e.g. OpenSBI */
#define NBIMG_F_SIGNED 1
struct nbimg_hdr {
	u32 magic;
	u32 hdr_size;   /* payload offset */
	u32 type;
	u32 flags;
	u64 load;       /* payload 0 (code) */
	u64 entry;
	u64 load2;      /* payload 1 (device tree), follows payload 0 */
	u32 size;
	u32 size2;
	u32 rollback;
	u32 sig_len;
	u8 sha256[32];  /* over payload 0 || payload 1 */
	u8 sig[512];    /* RSA signature over sha256(header up to here) */
};
int nbimg_check(const struct nbimg_hdr *h, u32 type, u32 max_size);
/* Hash + signature (per policy) of payload already located at @payload. */
int nbimg_verify(const struct nbimg_hdr *h, const void *payload);

/* ------------------------------------------------- NV boot state register */
struct nv_state {
	u32 stage;  /* 0: active slot, 1: other slot, 2: recovery image, 3: recovery mode */
	u32 count;  /* hand-offs to the OS that were never confirmed */
};
void nv_get(struct nv_state *s);
void nv_set(const struct nv_state *s);
void board_nv_read(u32 w[2]);
void board_nv_write(const u32 w[2]);

/* ----------------------------------------------------------- arch / board */
extern const char arch_name[];
void arch_init(void);
u64 arch_timer_ticks(void);
u64 arch_timer_hz(void);
u64 time_us(void);
void udelay(u32 us);
void mdelay(u32 ms);
void NORETURN arch_jump(ulong entry, ulong a0, ulong a1);
int arch_boot_prepare(void);
void NORETURN arch_boot_linux(ulong entry, ulong fdt);
ulong arch_kernel_load_addr(const void *image, ulong size);
bool arch_kernel_magic_ok(const void *image);
const char *arch_boot_mode(void);
void NORETURN hang(void);

extern ulong boot_arg1;        /* RISC-V: boot hart id */
void board_early_init(void);
void board_dram_init(void);
void NORETURN board_reset(void);
void NORETURN board_poweroff(void);
const char *board_compatible(void);
ulong board_fw_fdt(ulong arg);

void serial_init(void);
void serial_putc(char c);
int serial_tstc(void);
int serial_getc(void);
int serial_getc_timeout(u32 ms); /* -1 on timeout */

/* -------------------------------------------------------------- watchdog */
struct wdt_ops {
	const char *name;
	int (*probe)(void);
	void (*start)(u32 seconds);
	void (*kick)(void);
	void (*stop)(void);
	bool (*was_reset)(void);
};
extern const struct wdt_ops wdt_i6300esb_ops, wdt_sp805_ops;
#ifdef CONFIG_WATCHDOG
void wdt_init(void);
void wdt_start(u32 seconds);
void wdt_kick(void);
void wdt_stop(void);
bool wdt_present(void);
bool wdt_was_reset(void);
#else
static inline void wdt_init(void) { }
static inline void wdt_start(u32 s) { }
static inline void wdt_kick(void) { }
static inline void wdt_stop(void) { }
static inline bool wdt_present(void) { return false; }
static inline bool wdt_was_reset(void) { return false; }
#endif

/* ------------------------------------------------------------------- PCI */
void pci_init(void);
int pci_find(u16 vendor, u16 device, u32 class_mask, u32 class_val, int index);
u32 pci_cfg_read(int bdf, int reg, int size);
void pci_cfg_write(int bdf, int reg, int size, u32 val);
ulong pci_bar(int bdf, int bar);

/* ----------------------------------------------------------------- flash */
struct flash_part {
	const char *name;
	u32 off;
	u32 size;
};
extern const struct flash_part board_flash_parts[];
const struct flash_part *flash_part(const char *name);
#define flash_ptr(off) ((const void *)((ulong)CONFIG_FLASH_BASE + (off)))
int flash_erase(u32 off, u32 len);
int flash_program(u32 off, const void *buf, u32 len); /* no erase: 1 -> 0 only */
int flash_write(u32 off, const void *buf, u32 len);   /* erase + program */

/* ------------------------------------------- environment (read-only core) */
const char *envro_select(u32 *flags);
const char *envro_get(const char *env, const char *key);

#ifndef SPL_BUILD
#include <nb_main.h>
#endif

#endif
