/*
 * Start, exception vectors and probing accesses of tlb.c
 *
 * Copyright (C) 2026 Alfonso Gamboa <gtxent@gmail.com>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

	.set noreorder
	.set noat
	.globl _start
	.section .text.start
_start:
	li	$8, 0x10000000
	mtc0	$8, $12
	ehb
	la	$29, _stack
	/* bss */
	la	$8, _bss
	la	$9, _ebss
1:	sw	$0, 0($8)
	addiu	$8, $8, 4
	bne	$8, $9, 1b
	nop
	jal	main
	nop
9:	b	9b
	nop

	.text
	/* refill: EntryHi/Context style, tables pt[asid*2048 + ((va>>13)&2047)*8/8] */
	.globl refill_vec, refill_end, gen_vec, gen_end
refill_vec:
	mfc0	$26, $8			/* BadVAddr */
	srl	$27, $26, 28
	bnez	$27, 2f			/* region 1: 64K pages; region c: kernel */
	 srl	$26, $26, 13
	andi	$26, $26, 0x7ff
	sll	$26, $26, 3
	mfc0	$27, $10
	andi	$27, $27, 0xff
	sll	$27, $27, 14
	addu	$27, $27, $26
	lui	$26, 0x8040		/* PT at 0x00400000 */
	addu	$27, $27, $26
	lw	$26, 0($27)
	lw	$27, 4($27)
	mtc0	$26, $2
	mtc0	$27, $3
	ehb
	tlbwr
	eret
2:	j	refill_slow
	 nop
refill_end:
refill_slow:
	mfc0	$26, $8
	li	$27, 0xc0000000
	sltu	$27, $26, $27
	beqz	$27, 3f
	 nop
	/* 64K: ptl[asid][ (va>>17)&31 ] at 0x00900000, 256 bytes an ASID */
	srl	$26, $26, 17
	andi	$26, $26, 31
	sll	$26, $26, 3
	mfc0	$27, $10
	andi	$27, $27, 0xff
	sll	$27, $27, 8
	addu	$27, $27, $26
	lui	$26, 0x8090
	addu	$27, $27, $26
	lw	$26, 0($27)
	lw	$27, 4($27)
	mtc0	$26, $2
	mtc0	$27, $3
	li	$26, 0x1e000
	mtc0	$26, $5
	ehb
	tlbwr
	ehb
	mtc0	$0, $5
	ehb
	eret
3:	/* kernel: ptk[(va>>13)&2047] at 0x00a00000 */
	srl	$26, $26, 13
	andi	$26, $26, 0x7ff
	sll	$26, $26, 3
	lui	$27, 0x80a0
	addu	$27, $27, $26
	lw	$26, 0($27)
	lw	$27, 4($27)
	mtc0	$26, $2
	mtc0	$27, $3
	ehb
	tlbwr
	eret

gen_vec:
	j	gen_slow
	 nop
gen_end:
gen_slow:
	mfc0	$26, $13
	andi	$26, $26, 0x7c
	beqz	$26, 5f
	 li	$27, 32			/* syscall */
	beq	$26, $27, 6f
	 nop
	la	$27, g_fault
	sw	$26, 0($27)
	mfc0	$26, $8
	sw	$26, 4($27)
	mfc0	$26, $14
	sw	$26, 8($27)
	lw	$26, 12($27)		/* resume address */
	bnez	$26, 1f
	 nop
	mfc0	$26, $13
	sw	$26, 16($27)
2:	j	fatal
	 nop
1:	mtc0	$26, $14
	/* back in kernel mode */
	mfc0	$26, $12
	ins	$26, $0, 3, 2
	mtc0	$26, $12
	ehb
	eret
6:	/* syscall: from user, back to the resume address in kernel mode */
	la	$27, g_fault
	lw	$26, 12($27)
	mtc0	$26, $14
	mfc0	$26, $12
	ins	$26, $0, 3, 2
	mtc0	$26, $12
	ehb
	eret
5:	/* interrupt */
	la	$27, g_irq
	lw	$26, 0($27)
	addiu	$26, $26, 1
	sw	$26, 0($27)
	mfc0	$26, $13
	andi	$26, $26, 0x300
	beqz	$26, 7f
	 nop
	lw	$26, 8($27)
	addiu	$26, $26, 1
	sw	$26, 8($27)
	mtc0	$0, $13
	ehb
	eret
	/* the timer: again if Count has passed the new Compare by now */
7:	lw	$26, 4($27)
	mfc0	$27, $9
	addu	$27, $27, $26
	mtc0	$27, $11
	ehb
	mfc0	$26, $9
	subu	$26, $26, $27
	bltz	$26, 8f
	 nop
	la	$27, g_irq
	b	7b
	 nop
8:	eret

	/* u32 a_rd(va): faults come back to 1: with v0 = -1 */
	.globl a_rd, a_wr, a_call, a_user, a_fpu
a_rd:	la	$8, g_fault
	la	$9, 1f
	sw	$0, 0($8)
	sw	$9, 12($8)
	li	$2, -1
	lw	$2, 0($4)
1:	jr	$31
	 sw	$0, 12($8)
a_wr:	la	$8, g_fault
	la	$9, 1f
	sw	$0, 0($8)
	sw	$9, 12($8)
	sw	$5, 0($4)
1:	jr	$31
	 sw	$0, 12($8)
	/* v0 | v1 << 16 of the code there */
a_call:	la	$8, g_fault
	la	$9, 1f
	sw	$0, 0($8)
	sw	$9, 12($8)
	move	$24, $31
	li	$2, 0
	li	$3, 0
	jalr	$4
	 nop
1:	sw	$0, 12($8)
	sll	$3, $3, 16
	jr	$24
	 or	$2, $2, $3
	/* a_user(pc, a0): user mode at pc, till its syscall or a fault */
a_user:	la	$8, g_fault
	la	$9, 1f
	sw	$0, 0($8)
	sw	$9, 12($8)
	move	$24, $31
	move	$25, $29
	mfc0	$10, $12
	ori	$11, $10, 0x12		/* UM | EXL */
	mtc0	$11, $12
	ehb
	mtc0	$4, $14
	ehb
	move	$4, $5
	li	$2, -1
	li	$3, 0
	eret
1:	mtc0	$10, $12
	ehb
	sw	$0, 12($8)
	jr	$24
	 move	$29, $25
