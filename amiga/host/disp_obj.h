/* amiga/host/disp_obj.c: the scrolled scene (amiga/notes/p7_design.md). When the picture is 256 or 320 wide,
 * plane B scrolls as one piece and plane A does not scroll (the match), plane B is drawn once into
 * its own planar bitmap (the rink bitmap: the plane's 512 pixels and its first 256 again, 256 lines,
 * six planes interleaved a line) and the picture is two display buffers made from it, shown in turn
 * with the hardware's scroll, with plane A, the window and the sprites drawn into them each pass as
 * objects in the VDP's priority order. Lines where the VDP's sprite limits cut in are composed by the
 * CPU. Other pictures stay with disp_draw.c. */
#pragma once
#include <stdint.h>

/* the rink bitmaps hold the window of the rink a match's scroll uses: rink x -32 to 416 (the golden runs'
 * horizontal scroll stays in 0-124 of the plane's 512; a scroll past it is drawn by the composed picture),
 * 448 pixels: buffer x = rink x + OBJ_LM, the margin for the sprites partly left of the screen. 56-byte
 * plane rows, 336-byte lines: 8-byte aligned for FMODE 3 (amiga/notes/chip_budget.md, Bitplanes) */
#define OBJ_RW 56                                         /* bytes a plane line of the rink bitmaps */
#define OBJ_LM 32                                         /* pixels left of the rink's x 0 */
#define OBJ_COLS 52                                       /* the rink's cell columns held: 0 to 51 */
#define OBJ_RH 256
#define OBJ_LS (OBJ_RW * 6)                               /* bytes a line: six planes interleaved */
#define OBJ_BYTES (OBJ_LS * OBJ_RH)
#define OBJ_SPR_SLOTS 128                                 /* sprite images cached by what they show */
#define OBJ_BUF_BYTES (4 * OBJ_BYTES)                     /* the rink, its high-priority copy, the two buffers shown in turn */
#define OBJ_A_BYTES (3 * 42 * 6 * 224)                    /* plane A's images and its two masks */
#define OBJ_SPR_BYTES(n) (2 * (n) * 6 * 32 * 6)           /* n sprite image slots and their masks */
#define OBJ_CHIP_BYTES (OBJ_BUF_BYTES + OBJ_A_BYTES + OBJ_SPR_BYTES(OBJ_SPR_SLOTS))   /* everything the blitter reads or writes */
struct obj {
    uint8_t *rink, *rink_hi, *buf[2];                     /* in the platform's block (Chip RAM on the Amiga); rink_hi: the mask, repeated a plane row */
    int shown;                                            /* the buffer to show after obj_update */
    int px0, py0;                                         /* where the screen's top left pixel lies in it */
    uint32_t updates, restored, drawn, cpu_lines, rebuilds, a_redos;   /* (a_redos: plane A drawn again whole for the window's move) */
    uint32_t rink_cells, sprite_builds, sprites_drawn, a_cells, t_arun, t_slist, t_sinval, t_sbuild, t_smarks;   /* counts, for the cost */
    uint32_t w_restore, w_recut, w_a, w_sprite;           /* words blitted, by kind */
    uint32_t wait_start;
    uint32_t ph[6];
    uint32_t rb[5];                                       /* the rebuilds by part: the stale tiles before, the rink, plane A, the wait, the buffers copied */
    uint32_t pre_used, pend_rink;                         /* (rebuilds made ahead over passes not drawn; obj_pending's last count of the rink's cells) */
    uint32_t ph_rebuild, ph_rink, ph_a;                   /* inside phase 0: the rebuilds' time, the rink's changed cells, plane A's changes */                                       /* time by phase (obj_clock's units): the rink's and A's changes, the restores, the sprite list, A low + sprites low + recut, A high + sprites high, the CPU's lines and the end */                                  /* time waited for the last pass's blits at the start of an update (obj_clock's units) */
};
extern struct obj obj;
extern uint32_t (*obj_clock)(void);                       /* the platform's clock, for wait_start (none: not measured) */

void obj_reset(uint8_t *chip);
void obj_reset_parts(uint8_t *bufs, uint8_t *aimg, uint8_t *spr, int slots);   /* the same in three blocks (OBJ_BUF_BYTES, OBJ_A_BYTES, OBJ_SPR_BYTES(slots)), slots a power of two up to OBJ_SPR_SLOTS */                            /* chip: OBJ_CHIP_BYTES, the platform's (Chip RAM on the Amiga) */
int obj_scene(void);                                      /* the picture now is one this path draws */
void obj_update(void);                                    /* at the game's wait, when obj_scene(): the next buffer */
int obj_pixel(int x, int y);                              /* the shown buffer's colour number at screen pixel x, y */
void obj_window(uint8_t *const planes[6]);                /* the shown window as six 40-byte-a-line planes (the planes' hash) */
void obj_leave(void);                                     /* the picture went back to disp_draw.c: rebuild on the way in */
int obj_pending(void);                                    /* the rink's cells waiting on the screen (SKIP: a pass with many is not drawn) */
void obj_background(int (*more)(void));
int obj_rebuild_waits(void);                              /* a rebuild comes (obj_background makes it ahead) */                   /* ... and they are made while more() says the pass has time */
