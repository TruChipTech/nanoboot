/* SPDX-License-Identifier: MIT */
/* RV64 entry for both stages. NanoBoot runs entirely in M-mode. */
#include <board.h>
	.option	norvc
	.section .text.start, "ax"
	.globl _start
_start:
	csrw	mie, zero
	csrci	mstatus, 8
	la	t0, trap_vector
	csrw	mtvec, t0
#ifdef SPL_BUILD
	/* a0 = hart id, a1 = device tree from the boot ROM */
	bnez	a0, secondary_wait
	mv	s0, a0
	mv	s1, a1
	la	t0, __data_start
	la	t1, __data_load
	la	t2, __data_end
1:	bgeu	t0, t2, 2f
	ld	t3, 0(t1)
	sd	t3, 0(t0)
	addi	t0, t0, 8
	addi	t1, t1, 8
	j	1b
2:	mv	a0, s1
	mv	a1, s0
#endif
	/* a0 = device tree, a1 = boot hart id */
	la	t0, __bss_start
	la	t1, __bss_end
3:	bgeu	t0, t1, 4f
	sd	zero, 0(t0)
	addi	t0, t0, 8
	j	3b
4:	la	sp, __stack_top
	call	nb_entry
5:	j	5b

#ifdef SPL_BUILD
/*
 * Secondary harts sleep here (executing from flash) until the boot hart
 * has placed the parking loop in RAM and sent us a software interrupt.
 */
secondary_wait:
	li	t0, 8
	csrw	mie, t0
1:	wfi
	csrr	t0, mip
	andi	t0, t0, 8
	beqz	t0, 1b
	li	t1, BOARD_CLINT_BASE
	slli	t2, a0, 2
	add	t1, t1, t2
	sw	zero, 0(t1)
	csrw	mie, zero
	li	t0, CONFIG_NV_ADDR + 0x100
	jr	t0
#endif

/*
 * Position independent parking loop copied to CONFIG_NV_ADDR + 0x100.
 * Layout must match struct park in arch.c: entry, fdt, info follow the code.
 */
	.globl riscv_park_stub, riscv_park_stub_end
	.balign	8
riscv_park_stub:
	lla	t0, 9f
1:	ld	t1, 0(t0)
	beqz	t1, 1b
	ld	a1, 8(t0)
	ld	a2, 16(t0)
	jr	t1
	.balign	8
9:
riscv_park_stub_end:

/* int riscv_probe_write32(ulong addr, u32 val): -1 if the store faults */
	.globl riscv_probe_write32
riscv_probe_write32:
probe_insn:
	sw	a1, 0(a0)
	li	a0, 0
	ret
probe_fail:
	li	a0, -1
	ret

	.balign	4
trap_vector:
	csrr	t0, mepc
	la	t1, probe_insn
	bne	t0, t1, 1f
	la	t0, probe_fail
	csrw	mepc, t0
	mret
1:	la	sp, __stack_top
	csrr	a0, mcause
	csrr	a1, mepc
	csrr	a2, mtval
	call	arch_exception
2:	j	2b

/* void arch_jump(ulong entry, ulong a0, ulong a1) */
	.globl arch_jump
arch_jump:
	mv	t0, a0
	mv	a0, a1
	mv	a1, a2
	jr	t0

/* void riscv_jump3(ulong entry, ulong a0, ulong a1, ulong a2) */
	.globl riscv_jump3
riscv_jump3:
	mv	t0, a0
	mv	a0, a1
	mv	a1, a2
	mv	a2, a3
	jr	t0
