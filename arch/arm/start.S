/* SPDX-License-Identifier: MIT */
/* ARMv7-A entry for both stages (SVC or HYP mode). */
	.syntax	unified
	.arch	armv7-a
	.arch_extension virt
	.arch_extension sec
	.arm
	.section .text.start, "ax"
	.globl _start
_start:
vectors:
	b	reset
	b	exc_und
	b	exc_svc
	b	exc_pabt
	b	exc_dabt
	b	exc_hyp
	b	exc_irq
	b	exc_fiq
reset:
	cpsid	aif
	mov	r4, r0
	mov	r5, r1
	ldr	r1, =vectors
	mrs	r0, cpsr
	and	r0, r0, #0x1f
	cmp	r0, #0x1a
	mcreq	p15, 4, r1, c12, c0, 0		@ HVBAR
	mcrne	p15, 0, r1, c12, c0, 0		@ VBAR
	isb
#ifdef SPL_BUILD
	ldr	r0, =__data_start
	ldr	r1, =__data_load
	ldr	r2, =__data_end
1:	cmp	r0, r2
	ldrlo	r3, [r1], #4
	strlo	r3, [r0], #4
	blo	1b
#endif
	ldr	r0, =__bss_start
	ldr	r1, =__bss_end
	mov	r2, #0
2:	cmp	r0, r1
	strlo	r2, [r0], #4
	blo	2b
	ldr	sp, =__stack_top
	mov	r0, r4
	mov	r1, r5
	bl	nb_entry
	b	.

	.macro	exc name, n
\name:
	ldr	sp, =__stack_top
	mov	r0, #\n
	mov	r1, lr
	bl	arch_exception
	b	.
	.endm
	exc exc_und, 1
	exc exc_svc, 2
	exc exc_pabt, 3
	exc exc_dabt, 4
	exc exc_hyp, 5
	exc exc_irq, 6
	exc exc_fiq, 7

/* void arch_jump(ulong entry, ulong a0, ulong a1) */
	.globl arch_jump
	.type arch_jump, %function
arch_jump:
	mov	r12, r0
	mov	r0, r1
	mov	r1, r2
	mov	r2, #0
	bx	r12

/* void arm_jump_kernel(ulong entry, ulong r0, ulong r1, ulong r2) */
	.globl arm_jump_kernel
	.type arm_jump_kernel, %function
arm_jump_kernel:
	mov	r12, r0
	mov	r0, r1
	mov	r1, r2
	mov	r2, r3
	bx	r12

/* long arm_smccc(u32 fn, ulong a1, ulong a2, ulong a3, int use_hvc) */
	.globl arm_smccc
	.type arm_smccc, %function
arm_smccc:
	ldr	r12, [sp]
	cmp	r12, #0
	bne	1f
	smc	#0
	bx	lr
1:	hvc	#0
	bx	lr
	.ltorg
