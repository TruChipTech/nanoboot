// SPDX-License-Identifier: MIT
/* Minimal PCI ECAM support: bus 0, function 0, memory BARs only. */
#include <nanoboot.h>
#include <board.h>

static ulong cfg(int bdf, int reg)
{
	return (ulong)BOARD_PCI_ECAM + ((ulong)bdf << 12) + reg;
}

u32 pci_cfg_read(int bdf, int reg, int size)
{
	return size == 1 ? readb(cfg(bdf, reg)) : size == 2 ? readw(cfg(bdf, reg)) : readl(cfg(bdf, reg));
}

void pci_cfg_write(int bdf, int reg, int size, u32 val)
{
	if (size == 1)
		writeb(val, cfg(bdf, reg));
	else if (size == 2)
		writew(val, cfg(bdf, reg));
	else
		writel(val, cfg(bdf, reg));
}

/*
 * Assign every memory BAR from the board's MMIO window. The allocation is
 * deterministic, so the SPL and the main stage arrive at the same layout.
 */
void pci_init(void)
{
	ulong next = BOARD_PCI_MMIO;

	for (int dev = 0; dev < 32; dev++) {
		int bdf = dev << 3;

		if (pci_cfg_read(bdf, 0, 2) == 0xffff)
			continue;
		if ((pci_cfg_read(bdf, 0x0e, 1) & 0x7f) != 0)
			continue; /* bridges are not supported */
		for (int bar = 0; bar < 6; bar++) {
			int reg = 0x10 + 4 * bar;
			u32 old = pci_cfg_read(bdf, reg, 4), mask, size;

			if (old & 1)
				continue; /* I/O space */
			pci_cfg_write(bdf, reg, 4, 0xffffffff);
			mask = pci_cfg_read(bdf, reg, 4) & ~0xfU;
			if (mask) {
				size = ~mask + 1;
				next = ALIGN_UP(next, MAX(size, 0x1000U));
				pci_cfg_write(bdf, reg, 4, next);
				next += size;
			}
			if ((old & 6) == 4)
				pci_cfg_write(bdf, reg + 4, 4, 0), bar++;
		}
		pci_cfg_write(bdf, 4, 2, pci_cfg_read(bdf, 4, 2) | 0x6); /* MEM | MASTER */
	}
}

int pci_find(u16 vendor, u16 device, u32 class_mask, u32 class_val, int index)
{
	for (int dev = 0; dev < 32; dev++) {
		int bdf = dev << 3;
		u32 id = pci_cfg_read(bdf, 0, 4);

		if ((id & 0xffff) == 0xffff)
			continue;
		if (vendor && id != ((u32)device << 16 | vendor))
			continue;
		if ((pci_cfg_read(bdf, 8, 4) & class_mask) != class_val)
			continue;
		if (index-- == 0)
			return bdf;
	}
	return -1;
}

ulong pci_bar(int bdf, int bar)
{
	return pci_cfg_read(bdf, 0x10 + 4 * bar, 4) & ~0xfUL;
}
