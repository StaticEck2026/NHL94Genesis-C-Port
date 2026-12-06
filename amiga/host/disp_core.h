/* amiga/host/disp_core.c: the display backend's portable half. It takes the display requests
 * hal_core.c hands the platform (hal_core.h's plat_ calls, the stream gate A-DISPLAY-INTENT hashes)
 * and keeps them in the forms the Amiga side draws from:
 *
 *   the tile cache   every 8x8 tile in planar form (four bitplanes a row), converted as its bytes
 *                    arrive; it is also the only record of what was sent to an address, so a
 *                    request that names earlier bytes (a VRAM copy) is answered from it
 *   the cell maps    planes A and B and the window: which tile, palette line, flips and priority
 *                    each cell holds, written through as the bytes arrive and taken again from the
 *                    tile cache when a layout register moves a table
 *   the sprite list  the first four bytes of each entry as the VDP latches them (position down the
 *                    screen, size, link), kept by the table's place when they were written
 *   palette, scroll  the 64 colours, the vertical scroll entries, the layout registers
 *
 * Nothing here draws. amiga/tools/halcheck.c (host) turns these lists into a picture and compares
 * it with the reference for every frame of every golden run; the Amiga's drawing code works from
 * the same lists and marks (dirty cells and tiles). */
#pragma once
#include <stdint.h>

#define DISP_TILES 2048
#define DISP_PLANE_CELLS 4096                             /* a plane is 32x32 to 128x32 or 32x128 cells: at most 4096 */

struct disp {
    uint8_t reg[24];
    uint16_t pal[64], vs[40];
    uint32_t tile[DISP_TILES][8];                         /* a tile's rows: byte k (from the top) is bitplane k, the left pixel its bit 7 */
    uint16_t cell[3][DISP_PLANE_CELLS];                   /* planes A and B and the window, row by row, in the table's own width */
    uint8_t sat[0x280];                                   /* each sprite entry's bytes 0 to 3, as latched */
    uint8_t spr[0x280];                                   /* the sprite table's bytes as last written (its tile and X words) */
    uint8_t hsc[0x380];                                   /* the horizontal scroll table's bytes */
    uint16_t uses[DISP_TILES];                            /* how many cells of A, B and the window name each tile */
    uint16_t uses_b[DISP_TILES];                          /* of them, plane B's (the rink: its scan for changed tiles) */
    uint16_t uses_a[DISP_TILES];                          /* of them, plane A's and the window's (the scrolled scene's plane A scan) */
    /* the layout, from the registers */
    int width, plane_w, plane_h, win_w;                   /* 256 or 320 pixels; cells */
    uint32_t base[3], size[3];                            /* the tables of A, B and the window: VRAM address and bytes */
    uint32_t hscroll, sprites, sprites_size;
    /* marks for the drawing side (disp_draw.c clears them when it has drawn) */
    uint8_t special[1024];                                /* each 64-byte block of VRAM: the tables in it (1 cells, 2 sprites, 4 scroll) */
    uint8_t tile_dirty[DISP_TILES / 8];                   /* a tile's pixels changed */
    uint8_t tile_dirty_b[DISP_TILES / 8];                 /* the same, cleared only by the scrolled scene's rink when it has taken them (disp_obj.c) */
    uint8_t any_tile_dirty_b;
    uint8_t tile_dirty_s[DISP_TILES / 8];                 /* and again, cleared only by the scrolled scene's sprite images when they have taken them */
    uint8_t any_tile_dirty_s;
    uint32_t art_tiles[80];                               /* each sprite-table entry's art (the cartridge address of its tiles, 0: none) ... */
    uint16_t art_tw[80];                                  /* ... and the tile word it was noted with (the entry's own must be the same) */
    uint8_t cell_dirty[3][DISP_PLANE_CELLS / 8];          /* a cell of A, B or the window was written */
    uint8_t any_tile_dirty, any_cell_dirty, layout_dirty; /* layout_dirty: a register that places or sizes the picture */
    uint32_t layout_regs;                                 /* which registers set layout_dirty (a bit each, cleared with it) */
    uint8_t plane_dirty[3];                               /* a cell of A, B or the window was written */
    uint8_t scroll_dirty;                                 /* a scroll entry in use was written */
    uint8_t sprites_dirty;                                /* a byte of the sprite table was written */
    uint32_t cells_written, tile_bytes_written;
    uint32_t tiles_cached;                                /* tiles uploaded from the cartridge through the converted cache */
    uint32_t why[26];                                     /* what set layout_dirty, counted: a register (0 to 23), a scroll entry (24), the horizontal scroll table (25) */
};
extern struct disp disp;

void disp_reset(void);
void disp_reg(int r, uint8_t v);
void disp_cram(int i, uint16_t c);
void disp_vsram(int i, uint16_t v);
void disp_vram_byte(uint16_t a, uint8_t b);
void disp_vram_word(uint16_t a, uint16_t w);
void disp_vram_long(uint16_t a, uint32_t v);
void disp_vram_block(uint16_t a, const uint8_t *src, uint32_t words, uint32_t from);   /* (from: src's cartridge address, ~0u if not the cartridge's) */
uint32_t disp_tile_src(unsigned t);                       /* a VRAM tile's source: the cartridge offset + 1 of the tile uploaded there, 0 if written otherwise since */
const uint32_t *disp_cart_tile(uint32_t off, uint32_t tmp[8]);   /* a cartridge tile's planar rows (the tile cache's, or made into tmp) */
void disp_sprite_art(const uint32_t *tiles, const uint16_t *tile_word);   /* the sprite table's entries' art as the game noted it (hal_core.c), kept in disp.art_* */
void disp_tile_block(unsigned b, unsigned ph, const uint8_t *rows);   /* a tile cache block made ahead (the asset pack's TILE) */
int disp_tile_phase(unsigned b);                          /* the cartridge tile cache's block b: its phase (0-31), -1 if not made */
void disp_cartridge(const uint8_t *rom, uint32_t size);
extern int disp_tile_cache_max;                           /* the tile cache's 8 KB blocks at most (a platform's memory) */
extern int disp_any_stale;                /* some tiles of the sprite table's area are behind VRAM (made again when read: below) */
extern unsigned disp_stale_lo, disp_stale_hi;
void disp_unstale_range_slow(unsigned t0, unsigned n);
static inline void disp_unstale_range(unsigned t0, unsigned n)   /* before a sprite's tiles are read (two comparisons when they are not near the stale ones) */
{
    if (disp_any_stale && t0 <= disp_stale_hi && t0 + n > disp_stale_lo) disp_unstale_range_slow(t0, n);
    else if (disp_any_stale && t0 + n > DISP_TILES) disp_unstale_range_slow(t0, n);   /* (round 2048) */
}
extern int disp_sat_pending;              /* the sprite table as last sent is not yet in sat / spr / VRAM's copy */
void disp_sat_flush(void);
static inline void disp_sat_sync(void) { if (disp_sat_pending) disp_sat_flush(); }   /* before sat / spr are read */
void disp_unstale_used(void);                       /* before the cells' tiles are read (an update's start) */   /* the cartridge image: tile uploads from it use its tiles converted once */
void disp_vram_fill(uint16_t a, uint8_t b, uint32_t n, uint8_t step);
void disp_vram_copy(uint16_t a, uint16_t src, uint32_t n, uint8_t step);
static inline uint16_t disp_hscroll(int line, int k)     /* the horizontal scroll of plane k (0 A, 1 B) on a line, by the scroll mode */
{
    int hl = (disp.reg[11] & 3) == 2 ? (line & ~7) : (disp.reg[11] & 3) == 3 ? line : 0;
    const uint8_t *p = disp.hsc + (hl << 2) + 2 * k;
    return (uint16_t)((p[0] << 8 | p[1]) & 0x3FF);
}
/* what was sent to an address, from the tile cache */
uint8_t disp_byte(uint16_t a);
uint16_t disp_word(uint16_t a);
