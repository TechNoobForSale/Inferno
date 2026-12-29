/* SPDX-License-Identifier: GPL-2.0
 *
 * The crossbar (CCORE) at 600 MHz while the RAM is at its highest level. bake_crossbar.py links this into unused padding.
 *
 * No clock source of the Exynos 7420 gives 600 MHz, so BUS1_PLL is slowed down from 668, but only while nobody else uses it.
 * Linux doesn't know about it: in its books the crossbar stays at Samsung's 532 MHz from CCI_PLL, and BUS1_PLL is off. So
 * CCI_PLL is always there to go back to, and the first other user of BUS1_PLL has to switch it on through
 * samsung_composite_pll_enable(). There the crossbar goes back to 532 MHz and the PLL to 668 before anybody else sees it.
 *
 * clk_enable_lock() protects all of it. BUS1_PLL runs at 600 MHz (M = FAST_M) only while the crossbar has it.
 */
#define CON		0x120		/* BUS1_PLL, in CMU_TOPC */
#define SEL		0x208		/* bits 0-3: source of the crossbar, 1 = BUS1_PLL, 2 = CCI_PLL */
#define CLK_HW		0x10		/* struct clk */
#define CLK_COUNT	0x50
#define SLOW_M		167		/* 24 MHz * 167 / 6 = 668 MHz */
#define LOCKED		29

	.macro	bus1_clk reg
	adrp	\reg, bus1_ptr
	ldr	\reg, [\reg, :lo12:bus1_ptr]
	.endm

	.section .text.first, "ax"
/* Both crossbar calls of exynos7_devfreq_mif_set_freq(). w0 = old level, w1 = new level */
	.globl	new_ccore
new_ccore:
	stp	x29, x30, [sp, #-32]!
	mov	x29, sp
	stp	x19, x20, [sp, #16]
	mov	w19, w0
	mov	w20, w1
	cbnz	w0, 1f
	bl	clk_enable_lock			/* the first step away from the highest level */
	str	x0, [sp, #-16]!
	bl	give_back
	ldr	x0, [sp], #16
	bl	clk_enable_unlock
1:	mov	w0, w19
	mov	w1, w20
	bl	ccore_set_freq
	cbnz	w20, 2f
	bl	take				/* the last step to the highest level */
2:	ldp	x19, x20, [sp, #16]
	ldp	x29, x30, [sp], #32
	ret

/* exynos7_devfreq_mif_target(), "is it the same speed as before?": x23 = before, x0 = now, w22 = level */
	.globl	same_level
same_level:
	cmp	x23, x0
	b.eq	1f
	b	target_go
1:	cbnz	w22, 2f
	bl	take				/* somebody else had the PLL, perhaps it is free again */
2:	b	target_out

	.text
/* First instruction of samsung_composite_pll_enable(). x0 = struct clk_hw. The caller has clk_enable_lock() */
	.globl	new_pll_enable
new_pll_enable:
	bus1_clk x16
	cbz	x16, pll_enable			/* the RAM driver has not started yet */
	ldr	x16, [x16, #CLK_HW]
	cmp	x0, x16
	b.ne	pll_enable
	stp	x29, x30, [sp, #-32]!
	mov	x29, sp
	str	x0, [sp, #16]
	bl	give_back
	ldr	x0, [sp, #16]
	ldp	x29, x30, [sp], #32
pll_enable:
	ldr	w3, [x0, #0x74]			/* the instruction that was there */
	b	samsung_composite_pll_enable + 4

/* The crossbar back to 532 MHz, BUS1_PLL off and back to 668. Nothing to do if it isn't at 600. With clk_enable_lock() */
give_back:
	ldr	x9, =TOPC
	ldr	w10, [x9, #CON]
	ubfx	w10, w10, #16, #10
	cmp	w10, #FAST_M
	b.eq	1f
	ret
1:	stp	x29, x30, [sp, #-16]!
	mov	x29, sp
	mov	w0, #2
	bl	select
	mov	w1, #SLOW_M
	bl	retune
	ldp	x29, x30, [sp], #16
	ret

/* BUS1_PLL off, and another multiplier (w1). With clk_enable_lock(), nobody may use the PLL */
retune:
	stp	x29, x30, [sp, #-32]!
	mov	x29, sp
	str	w1, [sp, #16]
	bus1_clk x0
	ldr	x0, [x0, #CLK_HW]
	bl	samsung_composite_pll_disable
	mov	x0, #2
	bl	__udelay
	ldr	x9, =TOPC
	ldr	w10, [x9, #CON]
	ldr	w1, [sp, #16]
	bfi	w10, w1, #16, #10
	str	w10, [x9, #CON]
	dsb	sy
	ldp	x29, x30, [sp], #32
	ret

/* The switch of the crossbar to source w0. Samsung's driver has other switches in the same register, so with its lock */
select:
	stp	x29, x30, [sp, #-32]!
	mov	x29, sp
	str	w0, [sp, #16]
	ldr	x0, =MUX_LOCK
	bl	_raw_spin_lock_irqsave
	mov	x1, x0
	ldr	x9, =TOPC
	ldr	w10, [x9, #SEL]
	ldr	w0, [sp, #16]
	bfi	w10, w0, #0, #4
	str	w10, [x9, #SEL]
	dsb	sy
	ldr	x0, =MUX_LOCK
	bl	_raw_spin_unlock_irqrestore
	mov	x0, #2				/* both clocks run, the switch needs a few cycles of each */
	bl	__udelay
	ldp	x29, x30, [sp], #32
	ret

/* 600 MHz, if nobody uses BUS1_PLL. The RAM is at its highest level, and its driver's lock is held */
take:
	stp	x29, x30, [sp, #-48]!
	mov	x29, sp
	stp	x19, x20, [sp, #16]
	str	x21, [sp, #32]
	ldr	x19, =TOPC
	bus1_clk x20
	bl	clk_enable_lock
	mov	x21, x0
	ldr	w0, [x20, #CLK_COUNT]
	cbnz	w0, 9f
	ldr	w0, [x19, #SEL]
	and	w0, w0, #15
	cmp	w0, #2				/* also not equal if it has 600 already */
	b.ne	9f
	mov	w1, #FAST_M
	bl	retune
	ldr	x0, [x20, #CLK_HW]
	bl	pll_enable
	mov	x0, x21
	bl	clk_enable_unlock

	mov	w21, #50			/* wait for the lock, at most 0.5 ms */
1:	mov	x0, #10
	bl	__udelay
	ldr	w0, [x19, #CON]
	tbnz	w0, #LOCKED, 2f
	subs	w21, w21, #1
	b.ne	1b

2:	bl	clk_enable_lock
	mov	x21, x0
	ldr	w0, [x19, #CON]			/* somebody may have taken the PLL in the meantime */
	ubfx	w1, w0, #16, #10
	cmp	w1, #FAST_M
	b.ne	9f
	tbz	w0, #LOCKED, 3f
	mov	w0, #1
	bl	select
	b	9f
3:	bl	give_back
9:	mov	x0, x21
	bl	clk_enable_unlock
	ldr	x21, [sp, #32]
	ldp	x19, x20, [sp, #16]
	ldp	x29, x30, [sp], #48
	ret
	.ltorg
