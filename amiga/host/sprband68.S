/* Eight rows of a cached sprite image, in 68020 code: amiga/host/disp_obj.c's spr_band (the verify
 * program and the game; the host's build keeps the C of spr_band, which halcheck checks; this is
 * checked on the emulated A1200 by A-DISPLAY-PLANES, every pixel of every drawn pass). GNU as, 68020.
 *
 * void spr_band68(const uint32_t *const *tp, int sw, int r0, int step, int hf, uint32_t k4,
 *                 uint32_t k5, uint32_t *di, uint32_t *dm, const uint8_t *rev)
 *
 * tp[0..sw-1]: the band's tile in each column (8 longs: byte k from the top is plane k, the left pixel
 * bit 7), left to right as drawn. Row r8 (0-7) is each tile's long at byte r0 + r8 * step, its bytes'
 * bits reversed when hf. A row is nine longs of the image (di) and of the mask (dm): the six plane
 * rows of six bytes, the columns' bytes from the left then zeros; planes 4 and 5 are the opaque pixels
 * and k4 / k5; the mask is the opaque pixels in all six.
 *   d0-d3 planes 0-3   d4 a tile's row, then the opaque pixels   d5 scratch   d6 the row's byte
 *   d7 rows left   a0 di   a1 dm   a2 tp   a3 rev   a4 a tile   a5 tp's walk   a6 columns left */

	.text
	.set	SW, 52				/* (the arguments, from %sp after the 44 bytes saved) */
	.set	STEP, 60
	.set	HF, 64
	.set	K4, 68
	.set	K5, 72

	.globl	spr_band68
spr_band68:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	48(%sp),%a2
	move.l	56(%sp),%d6
	move.l	76(%sp),%a0
	move.l	80(%sp),%a1
	move.l	84(%sp),%a3
	moveq	#7,%d7

1:	moveq	#0,%d0
	moveq	#0,%d1
	moveq	#0,%d2
	moveq	#0,%d3
	move.l	%a2,%a5
	move.l	SW(%sp),%a6
2:	move.l	(%a5)+,%a4
	move.l	0(%a4,%d6.l),%d4
	tst.l	HF(%sp)
	beq.s	3f
	.rept	4				/* (flipped left to right: each byte's bits reversed) */
	moveq	#0,%d5
	move.b	%d4,%d5
	move.b	0(%a3,%d5.l),%d4
	ror.l	#8,%d4
	.endr
3:	lsl.l	#8,%d0				/* (the columns so far one byte left, this one's bytes in at the right) */
	lsl.l	#8,%d1
	lsl.l	#8,%d2
	lsl.l	#8,%d3
	move.b	%d4,%d3
	lsr.l	#8,%d4
	move.b	%d4,%d2
	lsr.l	#8,%d4
	move.b	%d4,%d1
	lsr.l	#8,%d4
	move.b	%d4,%d0
	subq.l	#1,%a6
	cmpa.w	#0,%a6
	bne.s	2b
	moveq	#4,%d4				/* (fewer than four columns: to the left) */
	sub.l	SW(%sp),%d4
	lsl.l	#3,%d4
	lsl.l	%d4,%d0
	lsl.l	%d4,%d1
	lsl.l	%d4,%d2
	lsl.l	%d4,%d3
	move.l	%d0,%d4				/* (the opaque pixels) */
	or.l	%d1,%d4
	or.l	%d2,%d4
	or.l	%d3,%d4

	move.l	%d0,(%a0)+			/* plane 0, then the spare word and plane 1 */
	move.l	%d1,%d5
	clr.w	%d5
	swap	%d5
	move.l	%d5,(%a0)+
	move.l	%d1,%d5
	swap	%d5
	clr.w	%d5
	move.l	%d5,(%a0)+
	move.l	%d2,(%a0)+			/* plane 2, the spare word and plane 3 */
	move.l	%d3,%d5
	clr.w	%d5
	swap	%d5
	move.l	%d5,(%a0)+
	move.l	%d3,%d5
	swap	%d5
	clr.w	%d5
	move.l	%d5,(%a0)+
	move.l	%d4,%d5				/* plane 4, the spare word and plane 5 */
	and.l	K4(%sp),%d5
	move.l	%d5,(%a0)+
	move.l	%d4,%d0
	and.l	K5(%sp),%d0
	move.l	%d0,%d5
	clr.w	%d5
	swap	%d5
	move.l	%d5,(%a0)+
	swap	%d0
	clr.w	%d0
	move.l	%d0,(%a0)+

	move.l	%d4,%d1				/* the mask, the same in all six plane rows */
	clr.w	%d1
	swap	%d1
	move.l	%d4,%d2
	swap	%d2
	clr.w	%d2
	.rept	3
	move.l	%d4,(%a1)+
	move.l	%d1,(%a1)+
	move.l	%d2,(%a1)+
	.endr

	add.l	STEP(%sp),%d6
	dbra	%d7,1b

	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.section .note.GNU-stack,"",%progbits
