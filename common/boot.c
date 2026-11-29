// SPDX-License-Identifier: MIT
/* OS hand-off: FIT -> verified kernel + patched device tree -> jump. */
#include <nanoboot.h>
#include <board.h>

#define FDT_SLACK 0x4000

static bool overlaps(ulong a, ulong alen, ulong b, ulong blen)
{
	return a < b + blen && b < a + alen;
}

/* A load destination must be free RAM: not the staged FIT, not NanoBoot. */
static int check_dest(const char *what, ulong dst, ulong size, ulong fit, ulong fit_len)
{
	if (dst < CONFIG_RAM_BASE || dst + size > CONFIG_FDT_ADDR || dst + size < dst ||
	    overlaps(dst, size, fit, fit_len)) {
		err("%s load address %lx..%lx is not free memory (move loadaddr?)\n", what, dst, dst + size);
		return -1;
	}
	return 0;
}

/* Build the device tree for the OS at CONFIG_FDT_ADDR. */
static int prepare_fdt(const struct fit_conf *c, const char *slot, ulong initrd, ulong initrd_len)
{
	void *fdt = (void *)(ulong)CONFIG_FDT_ADDR;
	const void *src = c->has_fdt ? c->fdt.data : fw_fdt;
	char args[512];
	const char *bootargs;
	int chosen;

	if (!src || fdt_check(src)) {
		err("no device tree: FIT has none and no firmware device tree was passed\n");
		return -1;
	}
	if (fdt_open_into(src, fdt, MIN(fdt_totalsize(src) + 0x10000, (u32)CONFIG_FDT_MAX_SIZE))) {
		err("device tree too large\n");
		return -1;
	}
	info("FDT: %s, %u bytes\n", c->has_fdt ? c->fdt.name : "from firmware", fdt_totalsize(src));
	if (!IS_ENABLED(CONFIG_OF_PATCH))
		return 0;

	chosen = fdt_add_subnode(fdt, 0, "chosen");
	if (chosen < 0)
		goto fail;
	/* bootargs_<slot> overrides bootargs so each slot can name its own rootfs */
	snprintf(args, sizeof(args), "bootargs_%s", slot);
	bootargs = env_get(args);
	if (!bootargs)
		bootargs = env_get("bootargs");
	snprintf(args, sizeof(args), "%s%snanoboot.slot=%s", bootargs ? bootargs : "", bootargs ? " " : "", slot);
	if (fdt_setprop_string(fdt, chosen, "bootargs", args))
		goto fail;
	if (initrd_len) {
		if (fdt_setprop_u64(fdt, chosen, "linux,initrd-start", initrd) ||
		    fdt_setprop_u64(fdt, chosen, "linux,initrd-end", initrd + initrd_len))
			goto fail;
	} else {
		fdt_delprop(fdt, chosen, "linux,initrd-start");
		fdt_delprop(fdt, chosen, "linux,initrd-end");
	}
	/* Keep the OS away from the boot-state word (and RISC-V hart parking loop) */
	if ((IS_ENABLED(CONFIG_BOOTCOUNT_NV) || IS_ENABLED(CONFIG_RISCV)) &&
	    fdt_add_mem_rsv(fdt, CONFIG_NV_ADDR & ~0xfffUL, 0x1000))
		goto fail;
	return 0;
fail:
	err("device tree patching failed (out of space)\n");
	return -1;
}

/* SPL-bootable copy of exactly what we were about to start (falcon mode). */
static int falcon_save(const struct fit_conf *c, ulong load, ulong ksize, ulong entry, void *scratch)
{
	const struct flash_part *p = flash_part("falcon");
	struct nbimg_hdr *h = scratch;
	void *fdt = (void *)(ulong)CONFIG_FDT_ADDR;
	u8 *payload = (u8 *)scratch + NBIMG_HDR_SIZE;

	if (c->has_ramdisk) {
		err("falcon: configurations with a ramdisk are not supported\n");
		return -1;
	}
	fdt_shrink(fdt, FDT_SLACK);
	memset(h, 0, NBIMG_HDR_SIZE);
	h->magic = NBIMG_MAGIC;
	h->hdr_size = NBIMG_HDR_SIZE;
	h->type = NBIMG_T_FALCON;
	h->load = load;
	h->entry = entry;
	h->load2 = CONFIG_FDT_ADDR;
	h->size = ALIGN_UP(ksize, 8);
	h->size2 = fdt_totalsize(fdt);
	h->rollback = c->rollback;
	if (!p || NBIMG_HDR_SIZE + h->size + h->size2 > p->size) {
		err("falcon: image does not fit the falcon partition\n");
		return -1;
	}
	memset(payload, 0, h->size);
	memcpy(payload, (void *)load, ksize); /* the kernel was already placed (and unpacked) */
	memcpy(payload + h->size, fdt, h->size2);
	sha256(payload, h->size + h->size2, h->sha256);
	if (flash_write(p->off, h, NBIMG_HDR_SIZE + h->size + h->size2))
		return -1;
	printf("falcon: saved kernel '%s' + device tree (%u bytes, unsigned)\n", c->kernel.name,
	       NBIMG_HDR_SIZE + h->size + h->size2);
	if (secure_enforced())
		printf("falcon: NOTE signatures are enforced - the SPL only accepts a container\n"
		       "        signed on the build host (tools/bin/nbimage --type falcon --key)\n");
	return 0;
}

int boot_fit(void *fit, ulong len, const char *slot, int stage, int flags)
{
	struct fit_conf c;
	ulong load, entry, ksize, kend, initrd = 0, initrd_len = 0;
	u32 floor = otp_read_rollback();
	struct nv_state nv;

	if (fit_open(fit, len, NULL, &c))
		return -1;
	len = fdt_totalsize(fit);
	info("FIT: configuration '%s', kernel '%s' (%u bytes%s), rollback index %u\n", c.name,
	     c.kernel.name, c.kernel.size, c.kernel.gzip ? ", gzip" : "", c.rollback);
	if (fit_verify(&c))
		return -1;
	if (IS_ENABLED(CONFIG_ANTI_ROLLBACK) && c.rollback < floor) {
		err("rollback index %u is below the fuse value %u - refused\n", c.rollback, floor);
		return -1;
	}
	if (c.kernel.gzip && !c.kernel.has_load) {
		err("a compressed kernel needs a load address in the FIT\n");
		return -1;
	}
	load = c.kernel.has_load ? (ulong)c.kernel.load : arch_kernel_load_addr(c.kernel.data, c.kernel.size);
	entry = c.kernel.has_entry ? (ulong)c.kernel.entry : load;
	/* free memory available at the load address: up to the staged FIT or the FDT area */
	kend = load < (ulong)fit ? (ulong)fit : CONFIG_FDT_ADDR;
	if (c.has_ramdisk) {
		initrd = (ulong)c.ramdisk.data; /* used in place unless a load address is given */
		initrd_len = c.ramdisk.size;
		if (c.ramdisk.has_load) {
			initrd = c.ramdisk.load;
			if (check_dest("ramdisk", initrd, initrd_len, (ulong)fit, len))
				return -1;
			if (initrd >= load && initrd < kend)
				kend = initrd;
		}
	}
	ksize = c.kernel.gzip ? 1 : c.kernel.size;
	if (check_dest("kernel", load, ksize, (ulong)fit, len) || load + ksize > kend ||
	    (c.has_ramdisk && overlaps(initrd, initrd_len, load, ksize))) {
		err("kernel does not fit at %lx\n", load);
		return -1;
	}
	if (prepare_fdt(&c, slot, initrd, initrd_len))
		return -1;

	/* Place the images. Destinations never overlap the staged FIT, so this can be repeated. */
	if (c.has_ramdisk && c.ramdisk.has_load)
		memmove((void *)initrd, c.ramdisk.data, initrd_len);
	if (c.kernel.gzip) {
		long n = gunzip(c.kernel.data, c.kernel.size, (void *)load, kend - load);

		if (n < 0) {
			err("kernel decompression failed (corrupt, or larger than %lu bytes)\n", kend - load);
			return -1;
		}
		ksize = n;
		info("Kernel: unpacked to %lu bytes\n", ksize);
	} else {
		memmove((void *)load, c.kernel.data, ksize);
	}
	if (!arch_kernel_magic_ok((void *)load))
		printf("WARNING: kernel does not carry a Linux %s image header\n", arch_name);
	if (flags & BOOT_F_FALCON_SAVE)
		return falcon_save(&c, load, ksize, entry, (u8 *)fit + ALIGN_UP(len, 0x1000));
	if (arch_boot_prepare())
		return -1;

	/* A confirmed (non-trial) slot may raise the anti-rollback floor. */
	if (IS_ENABLED(CONFIG_ANTI_ROLLBACK) && c.signature_ok && c.rollback > floor && stage == 0 &&
	    env_get_ulong("upgrade_available", 0) != 1) {
		info("Secure: raising rollback floor %u -> %u\n", floor, c.rollback);
		otp_burn_rollback(c.rollback);
	}
	if (IS_ENABLED(CONFIG_BOOTCOUNT_NV)) {
		nv_get(&nv);
		nv.stage = stage;
		nv.count++;
		nv_set(&nv);
	}
	storage_shutdown();
	if (IS_ENABLED(CONFIG_WATCHDOG)) {
		if (wdt_present())
			info("Watchdog: armed, %d s\n", CONFIG_WDT_TIMEOUT);
		wdt_start(CONFIG_WDT_TIMEOUT);
	}
	info("Starting kernel at %lx (fdt %lx, slot %s) ...\n\n", entry, (ulong)CONFIG_FDT_ADDR, slot);
	arch_boot_linux(entry, CONFIG_FDT_ADDR);
}

int boot_source(const char *src, const char *slot, int stage, int flags)
{
	void *addr = (void *)env_get_ulong("loadaddr", CONFIG_LOAD_ADDR);
	ulong len = 0;

	if (!src || !*src)
		return -1;
	info("Boot: slot %s from %s\n", slot, src);
	if (image_load(src, addr, CONFIG_LOAD_MAX_SIZE, &len))
		return -1;
#ifdef CONFIG_FIT
	return boot_fit(addr, len, slot, stage, flags);
#else
	err("no image format enabled\n");
	return -1;
#endif
}
