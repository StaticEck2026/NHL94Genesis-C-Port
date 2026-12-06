/* amiga/host/prof.c's interrupt handler (the verify program only). GNU as, 68020. */

	.text
/* the sampling profiler's level 3 interrupt (amiga/host/prof.c): on a copper interrupt, the
 * interrupted PC's 16-byte block in the program's code is counted (68020: scaled index) */
	.globl	prof_handler
prof_handler:
	movem.l	%d0-%d1/%a0,-(%sp)		/* 12 bytes: the frame's PC is at 14(sp) */
	lea	0xdff000,%a0
	move.w	0x1e(%a0),%d0
	btst	#4,%d0				/* COPER */
	beq.s	.Lpclr
	move.l	14(%sp),%d0
	sub.l	prof_base,%d0
	cmp.l	prof_size,%d0
	bcc.s	.Lpout
	lsr.l	#4,%d0
	move.l	prof_hist,%a0
	addq.l	#1,(%a0,%d0.l*4)
	bra.s	.Lpdone
.Lpout:
	addq.l	#1,prof_other
.Lpdone:
	lea	0xdff000,%a0
.Lpclr:
	move.w	#0x0030,0x9c(%a0)		/* COPER and VERTB, twice */
	move.w	#0x0030,0x9c(%a0)
	movem.l	(%sp)+,%d0-%d1/%a0
	rte

/* the level 3 interrupt while the picture is shown and profiled (amiga/host/screen.c): a copper
 * interrupt counts the interrupted PC's block when prof_on is set; a vertical blank counts vb_count */
	.globl	show_handler
show_handler:
	movem.l	%d0-%d1/%a0,-(%sp)
	lea	0xdff000,%a0
	move.w	0x1e(%a0),%d0
	and.w	0x1c(%a0),%d0
	btst	#4,%d0				/* COPER */
	beq.s	.Lsnocop
	tst.l	prof_on
	beq.s	.Lsclr
	move.l	14(%sp),%d1
	sub.l	prof_base,%d1
	cmp.l	prof_size,%d1
	bcc.s	.Lsout
	lsr.l	#4,%d1
	move.l	prof_hist,%a0
	addq.l	#1,(%a0,%d1.l*4)
	lea	0xdff000,%a0
	bra.s	.Lsclr
.Lsout:
	addq.l	#1,prof_other
.Lsclr:
	move.w	#0x0010,0x9c(%a0)
	move.w	#0x0010,0x9c(%a0)
.Lsnocop:
	btst	#6,%d0				/* BLIT: the next queued blit (blit.c) */
	beq.s	.Lsnoblit
	move.w	#0x0040,0x9c(%a0)
	move.w	#0x0040,0x9c(%a0)
	movem.l	%d0/%a0-%a1,-(%sp)
	jsr	blit_irq
	movem.l	(%sp)+,%d0/%a0-%a1
	lea	0xdff000,%a0
.Lsnoblit:
	btst	#5,%d0				/* VERTB */
	beq.s	.Lsdone
	addq.l	#1,vb_count
	move.l	show_dbg,%d1			/* the debug block in Chip RAM (screen.c): the PC at each vblank (only then: the */
	beq.s	.Lnodbg				/* blitter's interrupts, a hundred a pass, write no Chip RAM here) */
	move.l	%a0,-(%sp)			/* (a0 kept: only d0, d1 and a0 are saved at the entry) */
	move.l	%d1,%a0
	move.l	18(%sp),12(%a0)			/* (the PC: 4 more on the stack) */
	addq.l	#1,16(%a0)
	move.w	0xdff01e,28(%a0)		/* INTREQR, INTENAR (the debug block's words 14, 15) */
	move.w	0xdff01c,30(%a0)
	move.l	(%sp)+,%a0
.Lnodbg:
	move.w	0x4(%a0),%d1			/* the beam's line now (VPOSR's V8-V10, VHPOSR's V0-V7): where this vblank began */
	and.w	#7,%d1
	lsl.w	#8,%d1
	move.b	0x6(%a0),%d1
	move.w	%d1,vb_vpos
	move.w	#0x0020,0x9c(%a0)
	move.w	#0x0020,0x9c(%a0)
.Lsdone:
	movem.l	(%sp)+,%d0-%d1/%a0
	rte

/* the level 2 interrupt while the machine is taken (amiga/host/input.c): the keyboard */
	.globl	l2_handler
l2_handler:
	movem.l	%d0-%d1/%a0-%a1,-(%sp)
	move.w	0xdff01e,%d0
	btst	#3,%d0				/* PORTS */
	beq.s	.Ll2done
	jsr	input_l2
.Ll2done:
	movem.l	(%sp)+,%d0-%d1/%a0-%a1
	rte

/* D-2's pacing (amiga/host/pace.c): CIA-B timer A's level 6 interrupt counts a Genesis vblank and sets
 * the next period's latch, the base or one more by the fraction's carry, so that the mean is exact */
	.globl	pace_handler
pace_handler:
	movem.l	%d0-%d1,-(%sp)
	move.b	0xbfdd00,%d0			/* CIA-B ICR: reading it clears it */
	btst	#0,%d0
	beq.s	.Lpcnone
	addq.l	#1,pace_count
	movem.l	%a0-%a1,-(%sp)			/* the sound of the frame due (sndq.c: C, d0-d1/a0-a1 its scratch) */
	jsr	sndq_tick
	movem.l	(%sp)+,%a0-%a1
	move.w	pace_acc,%d0
	add.w	pace_frac,%d0
	scs	%d1
	move.w	%d0,pace_acc
	move.w	pace_base,%d0
	tst.b	%d1
	beq.s	.Lpcbase
	addq.w	#1,%d0
.Lpcbase:
	move.b	%d0,0xbfd400			/* TALO, then TAHI: the latch for the period after this one */
	lsr.w	#8,%d0
	move.b	%d0,0xbfd500
.Lpcnone:
	move.w	#0x2000,0xdff09c		/* EXTER, twice */
	move.w	#0x2000,0xdff09c
	movem.l	(%sp)+,%d0-%d1
	rte

/* N4c's mix (amiga/host/mix.c): channel 2's audio interrupt (level 4). Its request cleared, the level
 * goes back to the interrupted program's (the display's level 3 is not held off behind the block's
 * sum), then mix_irq gives Paula the next block and fills it */
	.globl	mix_l4
mix_l4:
	movem.l	%d0-%d1/%a0-%a1,-(%sp)
	move.w	0xdff01e,%d0			/* INTREQR */
	btst	#9,%d0				/* AUD2 */
	beq.s	.Lmxother
	move.w	#0x0200,0xdff09c		/* twice: the 68040/060's write can come late */
	move.w	#0x0200,0xdff09c
	tst.b	mix_busy			/* (not tas: its locked cycle is not for the Amiga's buses) */
	bne.s	.Lmxdone
	st	mix_busy
	move.w	16(%sp),%d0			/* the interrupted program's level, supervisor, the interrupt stack */
	and.w	#0x0700,%d0
	or.w	#0x2000,%d0
	move.w	%d0,%sr
	jsr	mix_irq
	clr.b	mix_busy
	bra.s	.Lmxdone
.Lmxother:
	move.w	#0x0580,0xdff09c		/* AUD0, AUD1, AUD3: not ours */
	move.w	#0x0580,0xdff09c
.Lmxdone:
	movem.l	(%sp)+,%d0-%d1/%a0-%a1
	rte

/* void mix_add(int16_t *acc, const int8_t *wave, const int16_t *vol, uint32_t *pos, uint32_t step,
 *              uint32_t len, int first, int n): n samples of a looped wave (len a power of two, 4096 at
 * most) from *pos (16.16) by step, each through vol[the sample's byte], into acc (first: stored, else
 * added); *pos left where the next block starts. The position as two words, the fraction's carry into
 * the whole part by addx: six instructions a sample */
	.globl	mix_add
mix_add:
	movem.l	%d2-%d7/%a2-%a3,-(%sp)
	move.l	36(%sp),%a0
	move.l	40(%sp),%a1
	move.l	44(%sp),%a2
	move.l	48(%sp),%a3
	move.l	(%a3),%d2			/* d2.w the fraction, d1.w the whole part */
	move.l	%d2,%d1
	swap	%d1
	move.l	52(%sp),%d3
	move.w	%d3,%d4				/* d4.w the step's fraction, d3.w its whole part */
	swap	%d3
	move.l	56(%sp),%d6
	subq.w	#1,%d6				/* the wrap's mask */
	and.w	%d6,%d1
	moveq	#0,%d0				/* (its high byte stays 0: a byte index) */
	move.l	64(%sp),%d7
	subq.w	#1,%d7
	tst.l	60(%sp)
	beq.s	.Lmaadd
.Lmaset:
	move.b	(%a1,%d1.w),%d0
	move.w	(%a2,%d0.w*2),(%a0)+
	add.w	%d4,%d2
	addx.w	%d3,%d1
	and.w	%d6,%d1
	dbra	%d7,.Lmaset
	bra.s	.Lmaend
.Lmaadd:
	move.b	(%a1,%d1.w),%d0
	move.w	(%a2,%d0.w*2),%d5
	add.w	%d5,(%a0)+
	add.w	%d4,%d2
	addx.w	%d3,%d1
	and.w	%d6,%d1
	dbra	%d7,.Lmaadd
.Lmaend:
	swap	%d1
	move.w	%d2,%d1
	move.l	%d1,(%a3)
	movem.l	(%sp)+,%d2-%d7/%a2-%a3
	rts

/* void mix_out(int8_t *out, const int16_t *acc, const int8_t *clip, int n): each sum through clip
 * (centred: a sum of four voices, -512 to 511) to a byte */
	.globl	mix_out
mix_out:
	move.l	%d2,-(%sp)
	move.l	8(%sp),%a0
	move.l	12(%sp),%a1
	move.l	16(%sp),%d1
	move.l	20(%sp),%d2
	subq.w	#1,%d2
	move.l	%a2,-(%sp)
	move.l	%d1,%a2
.Lmoloop:
	move.w	(%a1)+,%d0
	move.b	(%a2,%d0.w),(%a0)+
	dbra	%d2,.Lmoloop
	move.l	(%sp)+,%a2
	move.l	(%sp)+,%d2
	rts

	.bss
	.globl	mix_busy
mix_busy:
	.skip	2
	.text

	.globl	pace_nop
pace_nop:
	rts

	.section .note.GNU-stack,"",%progbits
