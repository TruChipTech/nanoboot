/* SPDX-License-Identifier: MIT */
/*
 * Test "kernel": carries the genuine Linux image header of each architecture
 * so NanoBoot treats it exactly like a real kernel.
 */
	.section .text.start, "ax"
	.globl _start
#if defined(CONFIG_ARM64)
_start:
	b	1f
	.long	0
	.quad	0			/* text_offset */
	.quad	__image_end - _start	/* image_size */
	.quad	0xa			/* LE, 4K pages, load anywhere */
	.quad	0, 0, 0
	.ascii	"ARM\x64"
	.long	0
1:	msr	daifset, #0xf
	ldr	x9, =__bss_start
	ldr	x10, =__bss_end
2:	cmp	x9, x10
	b.hs	3f
	str	xzr, [x9], #8
	b	2b
3:	ldr	x9, =__stack_top
	mov	sp, x9
	bl	payload_main
	b	.
	.globl psci_call
psci_call:			/* (fn, use_hvc) */
	cbnz	x1, 4f
	smc	#0
	ret
4:	hvc	#0
	ret
	.ltorg
#elif defined(CONFIG_ARM)
	.syntax	unified
	.arch	armv7-a
	.arch_extension virt
	.arch_extension sec
	.arm
_start:
	.rept	8
	mov	r0, r0
	.endr
	b	1f
	.word	0x016f2818		/* zImage magic */
	.word	0
	.word	__image_end - _start
1:	cpsid	aif
	ldr	r4, =__bss_start
	ldr	r5, =__bss_end
	mov	r6, #0
2:	cmp	r4, r5
	strlo	r6, [r4], #4
	blo	2b
	ldr	sp, =__stack_top
	bl	payload_main
	b	.
	.globl psci_call
	.type psci_call, %function
psci_call:
	cmp	r1, #0
	bne	4f
	smc	#0
	bx	lr
4:	hvc	#0
	bx	lr
	.ltorg
#else /* RISC-V */
	.option	norvc
_start:
	j	1f
	.word	0
	.dword	0x200000		/* text offset */
	.dword	__image_end - _start
	.dword	0
	.word	2
	.word	0
	.dword	0
	.ascii	"RISCV\0\0\0"
	.ascii	"RSC\x05"
	.word	0
1:	la	t0, __bss_start
	la	t1, __bss_end
2:	bgeu	t0, t1, 3f
	sd	zero, 0(t0)
	addi	t0, t0, 8
	j	2b
3:	la	sp, __stack_top
	call	payload_main
4:	j	4b
	.globl sbi_call
sbi_call:			/* (ext, fid, arg0) -> value, or -1 on error */
	mv	a7, a0
	mv	a6, a1
	mv	a0, a2
	ecall
	bnez	a0, 5f
	mv	a0, a1
	ret
5:	li	a0, -1
	ret
#endif
