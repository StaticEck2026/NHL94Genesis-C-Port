/* amiga/host/disp_draw.c: the drawing side of the display backend. It keeps one picture of six
 * bitplanes (bit k of a pixel's colour number in plane k; number 0 is the backdrop) up to date with
 * amiga/host/disp_core.c's lists, redrawing only the 8x8 screen cells something changed under. The
 * planes are the platform's (Chip RAM on the Amiga), DRAW_STRIDE bytes a line, DRAW_LINES lines. */
#pragma once
#include <stdint.h>

#define DRAW_STRIDE 40                                    /* bytes a line in each bitplane (320 pixels) */
#define DRAW_LINES 224
#define DRAW_PLANE_BYTES (DRAW_STRIDE * DRAW_LINES)
struct draw {
    uint8_t *plane[6];
    uint32_t cells_drawn, updates, full_updates, ahead;   /* screen cells redrawn, calls, calls that redrew everything, whole pictures drawn ahead into the second set of planes */
    uint32_t bytes_fast, bytes_slow, bytes_wide;          /* line bytes composed a plane byte at a time / a pixel at a time / of those, by the wide path */
};
extern struct draw draw;

void draw_reset(uint8_t *const planes[6]);                /* the six planes, cleared */
void draw_update(void);                                   /* at the game's wait: bring the picture up to date */
void draw_invalidate(void);
void draw_set_back(uint8_t *const planes[6]);             /* a second set of planes (or none): whole pictures drawn ahead into it */
int draw_pending(void);                                   /* the lines a picture drawn ahead still waits on (SKIP: a pass with many is not drawn) */
void draw_background(int (*more)(void));                  /* a pass not drawn: a whole picture to come drawn ahead while more() says there is time */                               /* the planes were not kept up to date: draw them all next time */
int disp_compose_line(int line, uint8_t *out);
void disp_layers_line(int line, uint8_t *pa, uint8_t *pb);   /* (tools) */            /* a line's colour numbers a pixel at a time, by the VDP's rules */
void disp_planar_line(int y, uint8_t *const out[6]);      /* a whole line in six planes, eight pixels at a time, by the VDP's rules */
