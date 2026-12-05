/* The rink's cells into the staging of amiga/host/disp_obj.c's rink_run, in 68020 code (the verify
 * program and the game; the host's build keeps the C of rink_run, which halcheck checks; this is
 * checked on the emulated A1200 by A-DISPLAY-PLANES, every pixel of every drawn pass). GNU as, 68020.
 *
 * void rink_stage68(uint8_t *pl, uint8_t *ph, const uint16_t *cells, int n, const void *tiles,
 *                   const uint8_t *rev, uint8_t *hiout, int hseen)
 *
 * n cells (entries in cells) into the staging's columns from pl on (the image: six plane rows a line,
 * TS bytes apart, eight lines RS apart) and, when hseen, the high-priority mask's from ph on (the
 * opaque pixels of a high-priority cell, six times, else 0). tiles: disp.tile (8 longs a tile: byte k
 * from the top is plane k, the left pixel bit 7); rev: each byte's bits reversed. hiout[i]: the
 * cell's high-priority pixels, nonzero when it has some. Each line: the four planes, then the palette
 * line's two (the opaque pixels where its bit is set, else 0). All of it in registers:
 *   d0 the entry, then a row   d1 the row's opaque pixels   d2 scratch   d3 the cell's opaque pixels
 *   d4 rows left   d5 the masks: bits 0-7 plane 4's, 8-15 plane 5's, 16-23 the high priority's
 *   d6 the step down the tile's rows (4, or -4 flipped)   d7 cells left
 *   a0 the image's staging   a1 the mask's   a2 the entries   a3 the tiles   a4 rev   a5 the row
 *   a6 hiout */

	.text
	.set	TS, 68				/* (bytes from one plane row of the staging to the next) */
	.set	RS, 6 * TS			/* (from one line to the next) */

/* a cell's entry decoded: the masks, the first row and the step */
.macro	CELLHEAD
	move.w	(%a2)+,%d0
	moveq	#0,%d5
	btst	#13,%d0
	beq.s	1f
	move.b	#0xFF,%d5
1:	btst	#14,%d0
	beq.s	2f
	or.w	#0xFF00,%d5
2:	btst	#15,%d0
	beq.s	3f
	or.l	#0xFF0000,%d5
3:	moveq	#0,%d2
	move.w	%d0,%d2
	and.w	#0x7FF,%d2
	lsl.l	#5,%d2
	lea	0(%a3,%d2.l),%a5
	moveq	#4,%d6
	btst	#12,%d0
	beq.s	4f
	lea	28(%a5),%a5
	moveq	#-4,%d6
4:	moveq	#0,%d3
	moveq	#7,%d4
.endm

/* the cell's eight lines; hf: flipped left to right; hs: the high-priority mask's staging too */
.macro	ROWS hf, hs
1:	move.l	(%a5),%d0
	add.l	%d6,%a5
	move.l	%d0,%d1
	swap	%d1
	or.w	%d0,%d1
	move.w	%d1,%d2
	lsr.w	#8,%d2
	or.b	%d2,%d1				/* (the opaque pixels: the four planes' bytes or-ed) */
.if \hf
	and.w	#0xFF,%d1
	move.b	0(%a4,%d1.w),%d1
	moveq	#0,%d2
	rol.l	#8,%d0
	move.b	%d0,%d2
	move.b	0(%a4,%d2.w),(%a0)
	rol.l	#8,%d0
	move.b	%d0,%d2
	move.b	0(%a4,%d2.w),TS(%a0)
	rol.l	#8,%d0
	move.b	%d0,%d2
	move.b	0(%a4,%d2.w),2*TS(%a0)
	rol.l	#8,%d0
	move.b	%d0,%d2
	move.b	0(%a4,%d2.w),3*TS(%a0)
.else
	rol.l	#8,%d0
	move.b	%d0,(%a0)
	rol.l	#8,%d0
	move.b	%d0,TS(%a0)
	rol.l	#8,%d0
	move.b	%d0,2*TS(%a0)
	rol.l	#8,%d0
	move.b	%d0,3*TS(%a0)
.endif
	or.b	%d1,%d3
	move.b	%d5,%d2
	and.b	%d1,%d2
	move.b	%d2,4*TS(%a0)
	move.w	%d5,%d2
	lsr.w	#8,%d2
	and.b	%d1,%d2
	move.b	%d2,5*TS(%a0)
.if \hs
	move.l	%d5,%d2
	swap	%d2
	and.b	%d1,%d2
	move.b	%d2,(%a1)
	move.b	%d2,TS(%a1)
	move.b	%d2,2*TS(%a1)
	move.b	%d2,3*TS(%a1)
	move.b	%d2,4*TS(%a1)
	move.b	%d2,5*TS(%a1)
	lea	RS(%a1),%a1
.endif
	lea	RS(%a0),%a0
	dbra	%d4,1b
.endm

/* the cell's high-priority pixels out, the staging on to the next column */
.macro	CELLTAIL hs
	move.l	%d5,%d2
	swap	%d2
	and.b	%d3,%d2
	move.b	%d2,(%a6)+
	lea	1-8*RS(%a0),%a0
.if \hs
	lea	1-8*RS(%a1),%a1
.endif
.endm

	.globl	rink_stage68
rink_stage68:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)		/* (44 bytes: the first argument at 48) */
	move.l	48(%sp),%a0
	move.l	52(%sp),%a1
	move.l	56(%sp),%a2
	move.l	60(%sp),%d7
	move.l	64(%sp),%a3
	move.l	68(%sp),%a4
	move.l	72(%sp),%a6
	subq.l	#1,%d7
	bmi	.Ldone
	tst.l	76(%sp)
	bne	.Lcell1

.Lcell0:					/* (no high-priority mask) */
	CELLHEAD
	btst	#11,%d0
	bne	.Lflip0
	ROWS	0, 0
	bra	.Ltail0
.Lflip0:
	ROWS	1, 0
.Ltail0:
	CELLTAIL 0
	dbra	%d7,.Lcell0
	bra	.Ldone

.Lcell1:					/* (with the high-priority mask) */
	CELLHEAD
	btst	#11,%d0
	bne	.Lflip1
	ROWS	0, 1
	bra	.Ltail1
.Lflip1:
	ROWS	1, 1
.Ltail1:
	CELLTAIL 1
	dbra	%d7,.Lcell1

.Ldone:
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.section .note.GNU-stack,"",@progbits
