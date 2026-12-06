/* A line of a run of plane A's cells, in 68020 code: amiga/host/disp_obj.c's arow (the verify program
 * and the game; the host's build keeps the C of arow, which halcheck checks; this is checked on the
 * emulated A1200 by A-DISPLAY-PLANES, every pixel of every drawn pass). GNU as, 68020.
 *
 * void arow68(uint8_t *stg, const uint16_t *ent, int n, int r4, const void *tiles, const uint8_t *rev,
 *             uint8_t *ahi, uint8_t *alo, struct aacc *acc)
 *
 * Row r (r4 = r * 4) of n cell entries into the staging stg (eight rows ATS bytes apart: the four
 * planes, the palette line's two (the opaque pixels where its bit is set, else 0), the high-priority
 * mask (the opaque pixels of a high-priority cell, else 0) and the low (the rest of the opaque
 * pixels)). ahi/alo: the masks the cells were drawn with, a byte a cell: read, then the new written.
 * acc (zeroed by the caller): bytes 0-3 the new high and low masks or-ed, the old high and low or-ed;
 * words 4 and 6 the change in the count of cells with a high / low mask.
 *   d0 the entry   d1 the opaque pixels, then the low mask   d2 the row, then scratch   d3 r * 4
 *   d4 (7 - r) * 4 (a cell flipped top to bottom)   d5 the high mask   d6 scratch   d7 cells left
 *   a0 the staging   a1 ahi   a2 the entries   a3 the tiles   a4 rev   a5 alo   a6 acc */

	.text
	.set	ATS, 44				/* (SWMAX + 4: bytes from one staging row to the next) */

	.globl	arow68
arow68:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)		/* (44 bytes: the first argument at 48) */
	move.l	48(%sp),%a0
	move.l	52(%sp),%a2
	move.l	56(%sp),%d7
	move.l	60(%sp),%d3
	move.l	64(%sp),%a3
	move.l	68(%sp),%a4
	move.l	72(%sp),%a1
	move.l	76(%sp),%a5
	move.l	80(%sp),%a6
	moveq	#28,%d4
	sub.l	%d3,%d4
	tst.l	%d7
	ble	9f

1:	move.w	(%a2)+,%d0
	moveq	#0,%d1
	move.w	%d0,%d1
	and.w	#0x7FF,%d1
	lsl.l	#5,%d1				/* (the tile: 32 bytes) */
	btst	#12,%d0
	bne.s	2f
	add.l	%d3,%d1
	bra.s	3f
2:	add.l	%d4,%d1				/* (flipped top to bottom: row 7 - r) */
3:	move.l	0(%a3,%d1.l),%d2
	btst	#11,%d0
	beq.s	4f
	.rept	4				/* (flipped left to right: each byte's bits reversed) */
	moveq	#0,%d1
	move.b	%d2,%d1
	move.b	0(%a4,%d1.l),%d2
	ror.l	#8,%d2
	.endr
4:	move.l	%d2,%d1				/* (the opaque pixels: the four planes' bytes or-ed) */
	swap	%d1
	or.w	%d2,%d1
	move.w	%d1,%d6
	lsr.w	#8,%d6
	or.b	%d6,%d1
	rol.l	#8,%d2
	move.b	%d2,(%a0)
	rol.l	#8,%d2
	move.b	%d2,ATS(%a0)
	rol.l	#8,%d2
	move.b	%d2,2*ATS(%a0)
	rol.l	#8,%d2
	move.b	%d2,3*ATS(%a0)
	btst	#13,%d0
	sne	%d2
	and.b	%d1,%d2
	move.b	%d2,4*ATS(%a0)
	btst	#14,%d0
	sne	%d2
	and.b	%d1,%d2
	move.b	%d2,5*ATS(%a0)
	tst.w	%d0
	smi	%d5
	and.b	%d1,%d5				/* (the high mask) */
	eor.b	%d5,%d1				/* (the low: the rest) */
	move.b	%d5,6*ATS(%a0)
	move.b	%d1,7*ATS(%a0)
	addq.l	#1,%a0
	or.b	%d5,(%a6)
	or.b	%d1,1(%a6)
	move.b	(%a1),%d2			/* (the old high mask) */
	or.b	%d2,2(%a6)
	tst.b	%d2
	sne	%d2
	ext.w	%d2
	tst.b	%d5
	sne	%d6
	ext.w	%d6
	sub.w	%d6,%d2				/* (cells with a high mask: + the new, - the old) */
	add.w	%d2,4(%a6)
	move.b	%d5,(%a1)+
	move.b	(%a5),%d2			/* (the old low mask) */
	or.b	%d2,3(%a6)
	tst.b	%d2
	sne	%d2
	ext.w	%d2
	tst.b	%d1
	sne	%d6
	ext.w	%d6
	sub.w	%d6,%d2
	add.w	%d2,6(%a6)
	move.b	%d1,(%a5)+
	subq.l	#1,%d7
	bne	1b

9:	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.section .note.GNU-stack,"",%progbits
