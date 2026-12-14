/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Trampolines for the LR/SC backoff hooks
 *
 * A hook in an atomic operation calls a trampoline with the address in t1
 * and the return address in t0. The trampoline preserves every register
 * except t0, so the hook does not change the code generated around it.
 */
#include <linux/export.h>
#include <linux/linkage.h>
#include <asm/asm.h>

.macro lrsc_backoff_tramp name, func
SYM_CODE_START(\name)
	addi	sp, sp, -(16 * SZREG)
	REG_S	ra,  0 * SZREG(sp)
	REG_S	t0,  1 * SZREG(sp)
	REG_S	t1,  2 * SZREG(sp)
	REG_S	t2,  3 * SZREG(sp)
	REG_S	t3,  4 * SZREG(sp)
	REG_S	t4,  5 * SZREG(sp)
	REG_S	t5,  6 * SZREG(sp)
	REG_S	t6,  7 * SZREG(sp)
	REG_S	a0,  8 * SZREG(sp)
	REG_S	a1,  9 * SZREG(sp)
	REG_S	a2, 10 * SZREG(sp)
	REG_S	a3, 11 * SZREG(sp)
	REG_S	a4, 12 * SZREG(sp)
	REG_S	a5, 13 * SZREG(sp)
	REG_S	a6, 14 * SZREG(sp)
	REG_S	a7, 15 * SZREG(sp)

	mv	a0, t1
	call	\func

	REG_L	ra,  0 * SZREG(sp)
	REG_L	t0,  1 * SZREG(sp)
	REG_L	t1,  2 * SZREG(sp)
	REG_L	t2,  3 * SZREG(sp)
	REG_L	t3,  4 * SZREG(sp)
	REG_L	t4,  5 * SZREG(sp)
	REG_L	t5,  6 * SZREG(sp)
	REG_L	t6,  7 * SZREG(sp)
	REG_L	a0,  8 * SZREG(sp)
	REG_L	a1,  9 * SZREG(sp)
	REG_L	a2, 10 * SZREG(sp)
	REG_L	a3, 11 * SZREG(sp)
	REG_L	a4, 12 * SZREG(sp)
	REG_L	a5, 13 * SZREG(sp)
	REG_L	a6, 14 * SZREG(sp)
	REG_L	a7, 15 * SZREG(sp)
	addi	sp, sp, 16 * SZREG
	jr	t0
SYM_CODE_END(\name)
EXPORT_SYMBOL(\name)
.endm

	.section .noinstr.text, "ax"

lrsc_backoff_tramp lrsc_backoff_enter_tramp, lrsc_backoff_enter
lrsc_backoff_tramp lrsc_backoff_exit_tramp, lrsc_backoff_exit
