/* SPDX-License-Identifier: MIT */
/*
 * One linker script for all architectures.
 * SPL:  text/rodata execute in place from flash, data/bss/stack in SRAM.
 * main: everything in DRAM at CONFIG_TEXT_BASE.
 */
#ifdef SPL_BUILD
MEMORY {
	ROM (rx)  : ORIGIN = CONFIG_SPL_TEXT_BASE, LENGTH = 0x40000
	RAM (rwx) : ORIGIN = CONFIG_SPL_RAM_BASE, LENGTH = CONFIG_SPL_RAM_SIZE
}
#define STACK_SIZE 0x4000
#elif defined(PAYLOAD_BUILD)
MEMORY {
	RAM (rwx) : ORIGIN = PAYLOAD_BASE, LENGTH = 0x100000
}
#define ROM RAM
#define STACK_SIZE 0x4000
#else
MEMORY {
	RAM (rwx) : ORIGIN = CONFIG_TEXT_BASE, LENGTH = 0x100000
}
#define ROM RAM
#define STACK_SIZE CONFIG_STACK_SIZE
#endif

ENTRY(_start)

SECTIONS {
	.text : {
		__text_start = .;
		KEEP(*(.text.start))
		*(.text .text.*)
	} > ROM
	.rodata : ALIGN(8) {
		*(.rodata .rodata.* .srodata .srodata.*)
		*(.ARM.exidx* .ARM.extab*)
		. = ALIGN(8);
	} > ROM
	.data : ALIGN(8) {
		__data_start = .;
		*(.data .data.* .sdata .sdata.*)
		. = ALIGN(8);
		__data_end = .;
	} > RAM AT> ROM
	__data_load = LOADADDR(.data);
	.bss (NOLOAD) : ALIGN(8) {
		__bss_start = .;
		*(.bss .bss.* .sbss .sbss.* COMMON)
		. = ALIGN(8);
		__bss_end = .;
	} > RAM
	.stack (NOLOAD) : ALIGN(16) {
		. += STACK_SIZE;
		__stack_top = .;
	} > RAM
	__image_end = .;
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.riscv.attributes) *(.ARM.attributes) }
}
