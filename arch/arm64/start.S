/* SPDX-License-Identifier: MIT */
/* AArch64 entry for both stages. Runs at whatever EL we were entered in. */
	.section .text.start, "ax"
	.globl _start
_start:
	b	reset
	.balign	8
reset:
	msr	daifset, #0xf
	mov	x19, x0
	mov	x20, x1
	adr	x1, vectors
	mrs	x2, CurrentEL
	lsr	x2, x2, #2
	cmp	x2, #3
	b.eq	3f
	cmp	x2, #2
	b.eq	2f
	msr	vbar_el1, x1
	mov	x1, #(3 << 20)		/* never trap FP/SIMD (libgcc may use it) */
	msr	cpacr_el1, x1
	b	4f
2:	msr	vbar_el2, x1
	mov	x1, #0x33ff
	msr	cptr_el2, x1
	b	4f
3:	msr	vbar_el3, x1
	msr	cptr_el3, xzr
4:	isb
#ifdef SPL_BUILD
	ldr	x0, =__data_start
	ldr	x1, =__data_load
	ldr	x2, =__data_end
5:	cmp	x0, x2
	b.hs	6f
	ldr	x3, [x1], #8
	str	x3, [x0], #8
	b	5b
6:
#endif
	ldr	x0, =__bss_start
	ldr	x1, =__bss_end
7:	cmp	x0, x1
	b.hs	8f
	str	xzr, [x0], #8
	b	7b
8:	ldr	x0, =__stack_top
	mov	sp, x0
	mov	x0, x19
	mov	x1, x20
	bl	nb_entry
	b	.

/* void arch_jump(ulong entry, ulong a0, ulong a1) */
	.globl arch_jump
arch_jump:
	mov	x9, x0
	mov	x0, x1
	mov	x1, x2
	mov	x2, xzr
	mov	x3, xzr
	br	x9

/*
 * void arm64_leave_el3(ulong entry, ulong a0)
 * Enter the kernel in the highest non-secure level the CPU implements.
 */
	.globl arm64_leave_el3
arm64_leave_el3:
	mov	x9, #0x5b1		/* RW, HCE, SMD (no monitor left behind), RES1, NS */
	msr	scr_el3, x9
	msr	cptr_el3, xzr
	mrs	x9, id_aa64pfr0_el1
	ubfx	x9, x9, #8, #4
	cbz	x9, 1f
	ldr	x9, =0x30c50830		/* SCTLR_EL2 reset value: MMU/caches off */
	msr	sctlr_el2, x9
	msr	hcr_el2, xzr
	mov	x9, #0x3c9		/* EL2h, DAIF masked */
	b	2f
1:	ldr	x9, =0x30d00800		/* SCTLR_EL1 reset value */
	msr	sctlr_el1, x9
	mov	x9, #0x3c5		/* EL1h, DAIF masked */
2:	msr	spsr_el3, x9
	msr	elr_el3, x0
	mov	x0, x1
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	eret

/* long arm_smccc(u32 fn, ulong a1, ulong a2, ulong a3, int use_hvc) */
	.globl arm_smccc
arm_smccc:
	cbnz	x4, 1f
	smc	#0
	ret
1:	hvc	#0
	ret

	.macro	ventry n
	.balign	0x80
	mov	x0, #\n
	b	exc_common
	.endm

	.balign	0x800
vectors:
	ventry 0
	ventry 1
	ventry 2
	ventry 3
	ventry 4
	ventry 5
	ventry 6
	ventry 7
	ventry 8
	ventry 9
	ventry 10
	ventry 11
	ventry 12
	ventry 13
	ventry 14
	ventry 15
exc_common:
	ldr	x1, =__stack_top
	mov	sp, x1
	bl	arch_exception
	b	.
	.ltorg
