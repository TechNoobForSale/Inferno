/* SPDX-License-Identifier: GPL-2.0
 *
 * The crossbar (CCORE) at 668 MHz while the RAM is at its highest level. bake_crossbar.py links this into the unused padding
 * behind the GPU steps and points the second crossbar call of exynos7_devfreq_mif_set_freq() to it, the one that goes up.
 *
 * 668 MHz comes straight from BUS1_PLL. Linux switches that PLL off while nobody uses it, and Samsung's driver doesn't wait
 * until it is steady again. So: switch it on, wait, then move the crossbar. If it isn't steady after 0.5 ms, the crossbar
 * gets the clock of level 1, Samsung's 532 MHz.
 */
	.text
	.globl	new_ccore
new_ccore:				/* w0 = old level, w1 = new level */
	cbz	w1, 1f
	b	ccore_set_freq
1:	stp	x29, x30, [sp, #-48]!
	mov	x29, sp
	stp	x19, x20, [sp, #16]
	str	x21, [sp, #32]
	mov	w19, w0
	adrp	x20, bus1_clk
	ldr	x20, [x20, :lo12:bus1_clk]
	mov	x0, x20
	bl	clk_prepare
	mov	x0, x20
	bl	clk_enable
	mov	w21, #50
2:	ldr	x0, =BUS1_CON
	ldr	w0, [x0]
	mov	w1, #0
	tbnz	w0, #29, 3f		/* locked */
	mov	x0, #10
	bl	__udelay
	mov	w1, #1
	subs	w21, w21, #1
	b.ne	2b
3:	mov	w0, w19
	bl	ccore_set_freq
	mov	x0, x20			/* the crossbar holds it now */
	bl	clk_disable
	mov	x0, x20
	bl	clk_unprepare
	ldr	x21, [sp, #32]
	ldp	x19, x20, [sp, #16]
	ldp	x29, x30, [sp], #48
	ret
	.ltorg
