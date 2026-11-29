// SPDX-License-Identifier: MIT
/*
 * SD / eMMC through a standard SD Host Controller (SDHCI), PIO mode.
 * The controller is found on PCI (class 0x0805); a platform SDHCI only needs
 * a different base address. SD cards are exercised in QEMU; the eMMC
 * initialisation path (CMD1) follows the JEDEC sequence but QEMU 8.x has no
 * eMMC model, so it is untested there.
 */
#include <nanoboot.h>

#define SDHCI_BLOCK_SIZE 0x04
#define SDHCI_BLOCK_COUNT 0x06
#define SDHCI_ARGUMENT 0x08
#define SDHCI_TRANSFER_MODE 0x0c
#define SDHCI_COMMAND 0x0e
#define SDHCI_RESPONSE 0x10
#define SDHCI_BUFFER 0x20
#define SDHCI_PRESENT_STATE 0x24
#define SDHCI_HOST_CONTROL 0x28
#define SDHCI_POWER_CONTROL 0x29
#define SDHCI_CLOCK_CONTROL 0x2c
#define SDHCI_TIMEOUT_CONTROL 0x2e
#define SDHCI_SOFTWARE_RESET 0x2f
#define SDHCI_INT_STATUS 0x30
#define SDHCI_INT_ENABLE 0x34
#define SDHCI_SIGNAL_ENABLE 0x38
#define SDHCI_CAPABILITIES 0x40

#define INT_CMD_DONE 0x0001
#define INT_XFER_DONE 0x0002
#define INT_WRITE_READY 0x0010
#define INT_READ_READY 0x0020
#define INT_ERROR 0x8000

#define RSP_NONE 0x00
#define RSP_R1 0x1a  /* 48 bit, CRC + index check */
#define RSP_R1B 0x1b
#define RSP_R2 0x09  /* 136 bit, CRC check */
#define RSP_R3 0x02  /* 48 bit, no checks */
#define CMD_DATA 0x20

static ulong base;
static struct blk_dev mmc;
static bool high_capacity, is_mmc;
static u32 rca;

static int wait_int(u32 mask, u32 timeout_ms)
{
	u64 end = time_us() + (u64)timeout_ms * 1000;

	for (;;) {
		u32 st = readl(base + SDHCI_INT_STATUS);

		if (st & INT_ERROR) {
			writel(st, base + SDHCI_INT_STATUS);
			writeb(0x06, base + SDHCI_SOFTWARE_RESET); /* reset CMD + DAT lines */
			return -1;
		}
		if (st & mask) {
			writel(mask, base + SDHCI_INT_STATUS);
			return 0;
		}
		if (time_us() > end)
			return -1;
	}
}

static int sd_cmd(u32 idx, u32 arg, u32 flags, void *data, u32 blocks, bool write, u32 *resp)
{
	u64 end = time_us() + 1000000;
	u32 inhibit = 1 | ((data || flags == RSP_R1B) ? 2 : 0);
	u32 *p = data;

	while (readl(base + SDHCI_PRESENT_STATE) & inhibit)
		if (time_us() > end)
			return -1;
	writel(0xffffffff, base + SDHCI_INT_STATUS);
	if (data) {
		writew(512, base + SDHCI_BLOCK_SIZE);
		writew(blocks, base + SDHCI_BLOCK_COUNT);
		/* block count enable, direction, multi block + auto CMD12 */
		writew(0x02 | (write ? 0 : 0x10) | (blocks > 1 ? 0x24 : 0), base + SDHCI_TRANSFER_MODE);
		flags |= CMD_DATA;
	} else {
		writew(0, base + SDHCI_TRANSFER_MODE);
	}
	writel(arg, base + SDHCI_ARGUMENT);
	writew(idx << 8 | flags, base + SDHCI_COMMAND);
	if (wait_int(INT_CMD_DONE, 1000))
		return -1;
	if (resp)
		for (int i = 0; i < 4; i++)
			resp[i] = readl(base + SDHCI_RESPONSE + 4 * i);
	for (; data && blocks; blocks--) {
		if (wait_int(write ? INT_WRITE_READY : INT_READ_READY, 2000))
			return -1;
		for (int i = 0; i < 128; i++, p++) {
			if (write)
				writel(get_le32(p), base + SDHCI_BUFFER);
			else
				put_le32(p, readl(base + SDHCI_BUFFER));
		}
	}
	if (data || flags == RSP_R1B)
		return wait_int(INT_XFER_DONE, 5000);
	return 0;
}

static int sd_rw(struct blk_dev *d, u64 lba, u32 n, void *buf, bool write)
{
	while (n) {
		u32 c = MIN(n, 1024U);
		u32 idx = write ? (c > 1 ? 25 : 24) : (c > 1 ? 18 : 17);

		if (sd_cmd(idx, high_capacity ? lba : lba * 512, RSP_R1, buf, c, write, NULL))
			return -1;
		lba += c;
		n -= c;
		buf = (u8 *)buf + c * 512;
	}
	return 0;
}

static int sd_read(struct blk_dev *d, u64 lba, u32 n, void *buf)
{
	return sd_rw(d, lba, n, buf, false);
}

static int sd_write(struct blk_dev *d, u64 lba, u32 n, const void *buf)
{
	return sd_rw(d, lba, n, (void *)buf, true);
}

static void set_clock(u32 khz)
{
	u32 base_khz = ((readl(base + SDHCI_CAPABILITIES) >> 8) & 0xff) * 1000, div = 0;
	u64 end = time_us() + 100000;

	if (!base_khz)
		base_khz = 50000;
	while (div < 0x3ff && base_khz / (div ? 2 * div : 1) > khz)
		div = div ? div + 1 : 1;
	writew(0, base + SDHCI_CLOCK_CONTROL);
	writew((div & 0xff) << 8 | (div >> 8) << 6 | 1, base + SDHCI_CLOCK_CONTROL);
	while (!(readw(base + SDHCI_CLOCK_CONTROL) & 2) && time_us() < end)
		;
	writew(readw(base + SDHCI_CLOCK_CONTROL) | 4, base + SDHCI_CLOCK_CONTROL);
}

/* Bit field of a 136-bit response as stored by SDHCI (CRC byte stripped). */
static u32 rbits(const u32 *r, int start, int len)
{
	u32 v = 0;

	start -= 8;
	for (int i = 0; i < len; i++)
		v |= ((r[(start + i) / 32] >> ((start + i) % 32)) & 1) << i;
	return v;
}

static int card_init(void)
{
	static u8 ext_csd[512] ALIGNED(8);
	u32 r[4], ocr = 0;
	int tries;

	sd_cmd(0, 0, RSP_NONE, NULL, 0, false, NULL);
	mdelay(2);
	is_mmc = false;
	if (sd_cmd(8, 0x1aa, RSP_R1, NULL, 0, false, r) == 0 && (r[0] & 0xff) != 0xaa)
		return -1;
	for (tries = 0; tries < 200; tries++) {
		if (sd_cmd(55, 0, RSP_R1, NULL, 0, false, r) ||
		    sd_cmd(41, 0x40300000, RSP_R3, NULL, 0, false, r))
			break;
		ocr = r[0];
		if (ocr & 0x80000000)
			break;
		mdelay(5);
	}
	if (!(ocr & 0x80000000)) {
		/* Not an SD card: try eMMC */
		sd_cmd(0, 0, RSP_NONE, NULL, 0, false, NULL);
		mdelay(2);
		for (tries = 0, ocr = 0; tries < 200; tries++) {
			if (sd_cmd(1, 0x40ff8080, RSP_R3, NULL, 0, false, r))
				return -1;
			ocr = r[0];
			if (ocr & 0x80000000)
				break;
			mdelay(5);
		}
		if (!(ocr & 0x80000000))
			return -1;
		is_mmc = true;
	}
	high_capacity = ocr & 0x40000000;
	if (sd_cmd(2, 0, RSP_R2, NULL, 0, false, r))
		return -1;
	if (is_mmc) {
		rca = 1 << 16;
		if (sd_cmd(3, rca, RSP_R1, NULL, 0, false, r))
			return -1;
	} else {
		if (sd_cmd(3, 0, RSP_R1, NULL, 0, false, r))
			return -1;
		rca = r[0] & 0xffff0000;
	}
	if (sd_cmd(9, rca, RSP_R2, NULL, 0, false, r))
		return -1;
	if (!is_mmc && rbits(r, 126, 2) == 1) /* CSD v2 */
		mmc.lba_count = ((u64)rbits(r, 48, 22) + 1) * 1024;
	else
		mmc.lba_count = ((u64)rbits(r, 62, 12) + 1) << (rbits(r, 47, 3) + 2 + rbits(r, 80, 4) - 9);
	if (sd_cmd(7, rca, RSP_R1B, NULL, 0, false, r))
		return -1;
	set_clock(25000);
	if (is_mmc) {
		if (high_capacity && !sd_cmd(8, 0, RSP_R1, ext_csd, 1, false, NULL))
			mmc.lba_count = get_le32(ext_csd + 212);
	} else if (!sd_cmd(55, rca, RSP_R1, NULL, 0, false, r) && !sd_cmd(6, 2, RSP_R1, NULL, 0, false, r)) {
		writeb(readb(base + SDHCI_HOST_CONTROL) | 0x02, base + SDHCI_HOST_CONTROL); /* 4-bit bus */
	}
	if (!high_capacity)
		sd_cmd(16, 512, RSP_R1, NULL, 0, false, r);
	return 0;
}

void sdhci_probe(void)
{
	int bdf = pci_find(0, 0, 0xffff0000, 0x08050000, 0);
	u64 end;

	if (bdf < 0)
		return;
	base = pci_bar(bdf, 0);
	writeb(0x01, base + SDHCI_SOFTWARE_RESET);
	for (end = time_us() + 100000; readb(base + SDHCI_SOFTWARE_RESET) & 1;)
		if (time_us() > end)
			return;
	if (!(readl(base + SDHCI_PRESENT_STATE) & 0x10000))
		return; /* no card in the slot */
	writeb(0x0f, base + SDHCI_POWER_CONTROL); /* 3.3 V, bus power on */
	writeb(0x0e, base + SDHCI_TIMEOUT_CONTROL);
	writel(0x01ff00fb, base + SDHCI_INT_ENABLE);
	writel(0, base + SDHCI_SIGNAL_ENABLE);
	set_clock(400);
	mdelay(2);
	if (card_init()) {
		err("mmc0: card initialisation failed\n");
		return;
	}
	mmc.name = "mmc0";
	mmc.read = sd_read;
	mmc.write = sd_write;
	blk_register(&mmc);
	info("mmc0: %s, %llu MiB\n", is_mmc ? "eMMC" : high_capacity ? "SDHC" : "SD",
	     (unsigned long long)(mmc.lba_count >> 11));
}
