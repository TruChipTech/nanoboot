/* SPDX-License-Identifier: MIT */
/* QEMU 'virt' machine (arm, arm64, riscv64) hardware description. */
#ifndef BOARD_H
#define BOARD_H

#if defined(CONFIG_RISCV)
#define BOARD_UART_BASE     0x10000000UL  /* ns16550a */
#define BOARD_UART_SHIFT    0
#define BOARD_UART_CLK      3686400
#define BOARD_CLINT_BASE    0x02000000UL
#define BOARD_TIMER_HZ      10000000
#define BOARD_SYSCON_BASE   0x00100000UL  /* sifive,test */
#define BOARD_VIRTIO_BASE   0x10001000UL
#define BOARD_VIRTIO_STEP   0x1000
#define BOARD_VIRTIO_COUNT  8
#define BOARD_PCI_ECAM      0x30000000ULL
#define BOARD_PCI_MMIO      0x40000000UL
#define BOARD_FLASH_SIZE    0x02000000
#define BOARD_MAX_HARTS     8
#define BOARD_SBI_LOAD      0x80000000UL
#else
#define BOARD_UART_BASE     0x09000000UL  /* pl011 */
#define BOARD_UART_CLK      24000000
#define BOARD_VIRTIO_BASE   0x0a000000UL
#define BOARD_VIRTIO_STEP   0x200
#define BOARD_VIRTIO_COUNT  32
#ifdef CONFIG_ARM64
#define BOARD_PCI_ECAM      0x4010000000ULL
#else
#define BOARD_PCI_ECAM      0x3f000000ULL
#endif
#define BOARD_PCI_MMIO      0x10000000UL
#define BOARD_FLASH_SIZE    0x04000000
#endif

#define BOARD_UART_BAUD     115200
#define BOARD_PCI_BUSES     1
#define BOARD_FLASH_SECT    0x00040000    /* 256 KiB erase blocks */

/* Boot flash layout (offsets from CONFIG_FLASH_BASE) - see README */
#define PART_SPL_OFF        0x00000000
#define PART_MAIN_OFF       0x00040000
#define PART_ENV_OFF        0x00080000
#define PART_ENV2_OFF       0x000c0000
#define PART_OTP_OFF        0x00100000
#define PART_SBI_OFF        0x00140000
#define PART_FALCON_OFF     0x00200000
#define PART_SLOT_A_OFF     0x00800000
#define PART_SLOT_B_OFF     0x01000000
#define PART_RECOVERY_OFF   0x01800000
#define PART_END            0x02000000

#define BOARD_ENV_SIZE      0x2000        /* bytes used inside each env sector */

#endif
