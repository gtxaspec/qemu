/*
 * Start, exception vectors and the probing load of smp.c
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
	la	$8, _bss
	la	$9, _ebss
1:	sw	$0, 0($8)
	addiu	$8, $8, 4
	bne	$8, $9, 1b
	 nop
	jal	main
	 li	$4, 0
9:	b	9b
	 nop
	.globl start1
	.balign 256
start1:
	li	$8, 0x10000000
	mtc0	$8, $12
	ehb
	la	$29, _stack - 0x8000
	jal	main
	 li	$4, 1
9:	b	9b
	 nop
	.text
	.globl refill_vec, refill_end, gen_vec, gen_end
	/* pt of this core: 0x80400000 + cpu * 0x200000 + asid * 16K; kernel ptk 0x80a00000 */
refill_vec:
	mfc0	$26, $8
	bltz	$26, 2f
	 srl	$26, $26, 13
	andi	$26, $26, 0x7ff
	sll	$26, $26, 3
	mfc0	$27, $10
	andi	$27, $27, 0x7f
	sll	$27, $27, 14
	addu	$26, $27, $26
	mfc0	$27, $15, 1
	andi	$27, $27, 1
	sll	$27, $27, 21
	addu	$27, $27, $26
	lui	$26, 0x8040
	addu	$27, $27, $26
3:	lw	$26, 0($27)
	lw	$27, 4($27)
	mtc0	$26, $2
	mtc0	$27, $3
	ehb
	tlbwr
	eret
2:	andi	$26, $26, 0x7ff
	sll	$26, $26, 3
	lui	$27, 0x80a0
	b	3b
	 addu	$27, $27, $26
refill_end:
gen_vec:
	j	gen_slow
	 nop
gen_end:
#define SAVE(r) sw $r, 4*r($29)
#define REST(r) lw $r, 4*r($29)
gen_slow:
	mfc0	$26, $13
	andi	$26, $26, 0x7c
	bnez	$26, 4f
	 move	$27, $29
	addiu	$29, $29, -256
	sw	$27, 4*29($29)
	SAVE(1); SAVE(2); SAVE(3); SAVE(4); SAVE(5); SAVE(6); SAVE(7); SAVE(8); SAVE(9); SAVE(10); SAVE(11); SAVE(12); SAVE(13); SAVE(14); SAVE(15)
	SAVE(16); SAVE(17); SAVE(18); SAVE(19); SAVE(20); SAVE(21); SAVE(22); SAVE(23); SAVE(24); SAVE(25); SAVE(28); SAVE(30); SAVE(31)
	mfhi	$8
	mflo	$9
	sw	$8, 160($29)
	sw	$9, 164($29)
	jal	irq
	 nop
	lw	$8, 160($29)
	lw	$9, 164($29)
	mthi	$8
	mtlo	$9
	REST(1); REST(2); REST(3); REST(4); REST(5); REST(6); REST(7); REST(8); REST(9); REST(10); REST(11); REST(12); REST(13); REST(14); REST(15)
	REST(16); REST(17); REST(18); REST(19); REST(20); REST(21); REST(22); REST(23); REST(24); REST(25); REST(28); REST(30); REST(31)
	REST(29)
	eret
4:	/* a fault of a_rd(): resume at $9 with the code in $10 */
	mfc0	$10, $13
	andi	$10, $10, 0x7c
	mfc0	$11, $8
	li	$26, 0x5afe
	bne	$12, $26, fatal
	 nop
	mtc0	$9, $14
	ehb
	eret
	.globl a_rd
a_rd:	la	$9, 1f
	li	$10, 0
	li	$12, 0x5afe
	li	$2, -1
	lw	$2, 0($4)
1:	sw	$10, 0($5)
	jr	$31
	 li	$12, 0
