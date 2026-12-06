/* The display backend's portable half: see disp_core.h. */
#include <string.h>
#include <stdlib.h>
#include "disp_core.h"
#include "cart.h"

struct disp disp;

/* two pixels (a byte as the game sends it: the left pixel in the high nibble) as their bits in the
 * four bitplanes, at the left of each plane's byte: byte k of the result is plane k */
static uint32_t c2p[256];
static void c2p_make(void)
{
    for (int b = 0; b < 256; b++) {
        uint32_t v = 0;
        for (int k = 0; k < 4; k++) {
            uint32_t bits = (uint32_t)(((b >> (4 + k)) & 1) << 7 | ((b >> k) & 1) << 6);
            v |= bits << (24 - 8 * k);
        }
        c2p[b] = v;
    }
}

/* where the tables are: from the layout registers (2, 3, 4: planes A, window, B; 5: sprites; 12:
 * the width; 13: horizontal scroll; 16: the planes' size) */
static void layout(void)
{
    static const int cells[4] = { 32, 64, 32, 128 };
    struct disp *d = &disp;
    int h40 = d->reg[12] & 0x81;
    d->width = h40 ? 320 : 256;
    d->plane_w = cells[d->reg[16] & 3];
    d->plane_h = cells[(d->reg[16] >> 4) & 3];
    if (d->plane_w * d->plane_h > DISP_PLANE_CELLS) d->plane_h = DISP_PLANE_CELLS / d->plane_w;
    d->win_w = h40 ? 64 : 32;
    d->base[0] = (uint32_t)(d->reg[2] & 0x38) << 10;
    d->base[1] = (uint32_t)(d->reg[4] & 7) << 13;
    d->base[2] = h40 ? (uint32_t)(d->reg[3] & 0x3C) << 10 : (uint32_t)(d->reg[3] & 0x3E) << 10;
    d->size[0] = d->size[1] = (uint32_t)(d->plane_w * d->plane_h * 2);
    d->size[2] = (uint32_t)(d->win_w * 32 * 2);
    d->hscroll = (uint32_t)(d->reg[13] & 0x3F) << 10;
    d->sprites = h40 ? (uint32_t)(d->reg[5] & 0x7E) << 9 : (uint32_t)(d->reg[5] & 0x7F) << 9;
    d->sprites_size = h40 ? 0x280 : 0x200;
    /* which 64-byte blocks of VRAM hold a table: a write anywhere else is only a tile's pixels */
    memset(d->special, 0, sizeof d->special);
    uint32_t at[5] = { d->base[0], d->base[1], d->base[2], d->sprites, d->hscroll }, n[5] = { d->size[0], d->size[1], d->size[2], d->sprites_size, 0x380 };
    static const uint8_t kind[5] = { 1, 1, 1, 2, 4 };
    for (int t = 0; t < 5; t++)
        for (uint32_t o = 0; o < n[t] + 63; o += 64) d->special[((at[t] + o) & 0xFFFF) >> 6] |= kind[t];
}

/* a cell map taken again from what was sent to its table's addresses, and the tiles' use counts */
static void recount(void)
{
    memset(disp.uses, 0, sizeof disp.uses);
    memset(disp.uses_b, 0, sizeof disp.uses_b);
    memset(disp.uses_a, 0, sizeof disp.uses_a);
    for (int k = 0; k < 3; k++)
        for (uint32_t i = 0; i < disp.size[k] / 2; i++) {
            disp.uses[disp.cell[k][i] & 0x7FF]++;
            if (k == 1) disp.uses_b[disp.cell[k][i] & 0x7FF]++; else disp.uses_a[disp.cell[k][i] & 0x7FF]++;
        }
}
static void reseed(int k)
{
    for (uint32_t i = 0; i < disp.size[k] / 2; i++) disp.cell[k][i] = disp_word((uint16_t)(disp.base[k] + 2 * i));
}

/* VRAM's bytes as written, beside the planar tile cache: a DMA block into tiles only skips the run that
 * is the same as before at once (the game sends the players' frames every pass, about half of them
 * unchanged). Written where the tile cache changes (put, tile_word, cell_word), so it is VRAM */
static uint8_t vraw[0x10000];
/* each VRAM tile's source: the cartridge offset + 1 of the tile a tile-aligned upload from the cartridge
 * put there, 0 once anything else writes to it (the sprites drawn from the cartridge are checked against it) */
static uint32_t vsrc[0x10000 / 32];
uint32_t disp_tile_src(unsigned t) { disp_sat_sync(); return vsrc[t & 0x7FF]; }

/* tiles whose planar rows are behind VRAM (vraw): the sprite table's area, which the game sends every
 * pass and nothing reads as tiles (I-9). A stale tile is made again from vraw before anything reads or
 * changes it: a write to it, a VRAM read, a cell that names it (uses), a sprite whose tiles take it in */
static uint8_t tstale[DISP_TILES / 8];
int disp_any_stale;
unsigned disp_stale_lo = DISP_TILES, disp_stale_hi;       /* the stale tiles lie in [lo, hi] (a sprite's tiles outside it: nothing to do) */
static void refresh_tile(unsigned t)
{
    disp_sat_sync();                                      /* (the table as sent, behind vraw: put in first) */
    const uint8_t *p = &vraw[t << 5];
    uint32_t *row = disp.tile[t];
    int changed = 0;
    for (int r = 0; r < 8; r++, p += 4) {
        uint32_t v = (c2p[p[0]] | c2p[p[1]] >> 2) | ((c2p[p[2]] | c2p[p[3]] >> 2) >> 4);
        if (row[r] != v) { row[r] = v; changed = 1; }
    }
    if (changed) { disp.tile_dirty[t >> 3] |= (uint8_t)(1 << (t & 7)); disp.tile_dirty_b[t >> 3] |= (uint8_t)(1 << (t & 7)); disp.any_tile_dirty_b = 1; disp.tile_dirty_s[t >> 3] |= (uint8_t)(1 << (t & 7)); disp.any_tile_dirty_s = 1; disp.any_tile_dirty = 1; }
    tstale[t >> 3] &= (uint8_t)~(1 << (t & 7));
}
static inline void unstale(unsigned t) { if (disp_any_stale && (tstale[t >> 3] >> (t & 7) & 1)) refresh_tile(t); }
void disp_unstale_range_slow(unsigned t0, unsigned n)     /* (a sprite's tiles: t0 on, n of them, round 2048) */
{
    for (unsigned i = 0; i < n; i++) unstale((t0 + i) & (DISP_TILES - 1));
}
void disp_unstale_used(void)                              /* the stale tiles a cell names */
{
    if (!disp_any_stale) return;
    int left = 0;
    for (unsigned t = disp_stale_lo; t <= disp_stale_hi && t < DISP_TILES; t++)
        if (tstale[t >> 3] >> (t & 7) & 1) { if (disp.uses[t]) refresh_tile(t); else left = 1; }
    disp_any_stale = left;
    if (!left) { disp_stale_lo = DISP_TILES; disp_stale_hi = 0; }
}

void disp_reset(void)
{
    memset(&disp, 0, sizeof disp);
    memset(vraw, 0, sizeof vraw);
    memset(vsrc, 0, sizeof vsrc);
    memset(tstale, 0, sizeof tstale);
    disp_any_stale = 0;
    disp_stale_lo = DISP_TILES; disp_stale_hi = 0;
    disp_sat_pending = 0;
    if (!c2p[255]) c2p_make();
    layout();
    recount();
}

void disp_reg(int r, uint8_t v)
{
    if (r < 0 || r >= 24 || disp.reg[r] == v) { if (r >= 0 && r < 24) disp.reg[r] = v; return; }
    if ((1u << r) & 0x7303Cu) disp_sat_sync();            /* (the tables move: the table as sent put in where it was sent) */
    uint32_t base[3] = { disp.base[0], disp.base[1], disp.base[2] }, size[3] = { disp.size[0], disp.size[1], disp.size[2] };
    uint32_t hs = disp.hscroll, sp = disp.sprites, spn = disp.sprites_size;
    disp.reg[r] = v;
    if ((1u << r) & 0x7303Cu) {                           /* (only 2-5, 12, 13, 16-18 place the tables or size the picture) */
    layout();
    int moved = 0;
    for (int k = 0; k < 3; k++) if (base[k] != disp.base[k] || size[k] != disp.size[k]) { reseed(k); moved = 1; }
    if (moved) recount();
    if (hs != disp.hscroll) { for (int i = 0; i < 0x380; i++) disp.hsc[i] = disp_byte((uint16_t)(disp.hscroll + (uint32_t)i)); disp.scroll_dirty = 1; }
    if (sp != disp.sprites || spn != disp.sprites_size) {
        for (uint32_t i = 0; i < 0x280; i++) disp.spr[i] = disp_byte((uint16_t)(disp.sprites + i));   /* (the latched bytes stay: the VDP's do)*/
        disp.sprites_dirty = 1;
    }
    }
    if (r == 11) disp.scroll_dirty = 1;
    /* a register that places, sizes or scrolls the picture means the bitmap is drawn again. Not
     * these: 1 (display on and off is the copper's business, the bitmap stays up to date behind it;
     * its other bits are interrupts and DMA), 7 (the backdrop is colour 0), 10 (the line interrupt),
     * 11 (the scroll modes: drawn as a scroll change), 15 and 19 on (the requests' own registers) */
    if (r != 1 && r != 7 && r != 10 && r != 11 && r != 15 && r < 19) { disp.layout_dirty = 1; disp.layout_regs |= 1u << r; disp.why[r]++; }
}

void disp_cram(int i, uint16_t c) { disp.pal[i & 63] = c; }
void disp_vsram(int i, uint16_t v)
{
    if (i < 0 || i >= 40 || disp.vs[i] == v) return;
    disp.vs[i] = v;
    disp.scroll_dirty = 1;
    disp.why[24]++;
}

uint8_t disp_byte(uint16_t a)
{
    unstale(a >> 5);
    uint32_t row = disp.tile[a >> 5][(a >> 2) & 7];
    int x = (a & 3) * 2, b = 0;
    for (int k = 0; k < 4; k++) {
        int p = (int)(row >> (24 - 8 * k)) & 0xFF;
        b |= ((p >> (7 - x)) & 1) << (4 + k) | ((p >> (6 - x)) & 1) << k;
    }
    return (uint8_t)b;
}
uint16_t disp_word(uint16_t a) { return (uint16_t)(disp_byte(a) << 8 | disp_byte((uint16_t)(a + 1))); }

/* a byte arrives: into its tile, into the sprite list when it is one of an entry's first four, and
 * into each cell map whose table holds its address (the other byte of the cell from the tile cache) */
static void put(uint16_t a, uint8_t b)
{
    struct disp *d = &disp;
    unstale(a >> 5);
    uint32_t *row = &d->tile[a >> 5][(a >> 2) & 7];
    int x = (a & 3) * 2;
    uint32_t now = (*row & ~(0xC0C0C0C0u >> x)) | (c2p[b] >> x);
    uint32_t off = (uint16_t)(a - d->sprites);            /* the sprite table: each entry's first four bytes are latched */
    if (off < d->sprites_size && (off & 7) < 4 && d->sat[off] != b) { d->sat[off] = b; d->sprites_dirty = 1; }   /* (even when VRAM already holds the byte) */
    if (now == *row) return;                              /* the same byte again changes nothing else */
    *row = now;
    vraw[a] = b;
    vsrc[a >> 5] = 0;
    d->tile_dirty[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->tile_dirty_b[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->any_tile_dirty_b = 1; d->tile_dirty_s[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->any_tile_dirty_s = 1;
    d->any_tile_dirty = 1;
    if (off < d->sprites_size) { d->spr[off] = b; d->sprites_dirty = 1; }
    uint32_t hoff = (uint16_t)(a - d->hscroll);           /* the horizontal scroll table */
    if (hoff < 0x380) {
        d->hsc[hoff] = b;
        d->scroll_dirty = 1;
        d->why[25]++;
    }
    int table = 0;
    for (int k = 0; k < 3; k++) {
        uint32_t o = (uint16_t)(a - d->base[k]);          /* (a table past the top of VRAM goes on from address 0) */
        if (o >= d->size[k]) continue;
        uint16_t *c = &d->cell[k][o >> 1];
        d->uses[*c & 0x7FF]--;
        if (k == 1) d->uses_b[*c & 0x7FF]--; else d->uses_a[*c & 0x7FF]--;
        *c = (a & 1) ? (uint16_t)((*c & 0xFF00) | b) : (uint16_t)((*c & 0x00FF) | b << 8);
        d->uses[*c & 0x7FF]++;
        if (k == 1) d->uses_b[*c & 0x7FF]++; else d->uses_a[*c & 0x7FF]++;
        d->cell_dirty[k][o >> 4] |= (uint8_t)(1 << ((o >> 1) & 7));
        d->any_cell_dirty = 1;
        d->plane_dirty[k] = 1;
        table = 1;
    }
    if (table) d->cells_written++; else d->tile_bytes_written++;
}

/* a word of a tile's pixels outside every table (most writes: tile loads, the VRAM clear): four
 * pixels into the planar row, and the tile marked when they changed */
static inline void tile_word(uint16_t a, uint16_t w)
{
    unstale(a >> 5);
    uint32_t *row = &disp.tile[a >> 5][(a >> 2) & 7];
    int x = (a & 2) * 2;
    uint32_t now = (*row & ~(0xF0F0F0F0u >> x)) | ((c2p[w >> 8] | c2p[w & 0xFF] >> 2) >> x);
    if (now == *row) return;
    *row = now;
    vraw[a] = (uint8_t)(w >> 8);
    vraw[(uint16_t)(a + 1)] = (uint8_t)w;
    vsrc[a >> 5] = 0;
    disp.tile_dirty[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.tile_dirty_b[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.any_tile_dirty_b = 1; disp.tile_dirty_s[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.any_tile_dirty_s = 1;
    disp.any_tile_dirty = 1;
    disp.tile_bytes_written += 2;
}

void disp_vram_byte(uint16_t a, uint8_t b) { put(a, b); }
/* a word in the sprite table only: the tile cache, the table's bytes and the latched entries */
static void sprite_word(uint16_t a, uint16_t w)
{
    struct disp *d = &disp;
    disp_sat_sync();
    uint32_t off = (uint16_t)(a - d->sprites);
    if (off < d->sprites_size) {
        uint8_t hi = (uint8_t)(w >> 8), lo = (uint8_t)w;
        if ((off & 7) < 4 && (d->sat[off] != hi || d->sat[off + 1] != lo)) { d->sat[off] = hi; d->sat[off + 1] = lo; d->sprites_dirty = 1; }
        if (d->spr[off] == hi && d->spr[off + 1] == lo) return;   /* (the table mirrors VRAM: the tile cache holds these bytes already) */
        d->spr[off] = hi; d->spr[off + 1] = lo; d->sprites_dirty = 1;
        vraw[a] = hi; vraw[(uint16_t)(a + 1)] = lo;       /* (its tile made again only if something reads it as one) */
        vsrc[a >> 5] = 0;
        unsigned t = (unsigned)(a >> 5);
        tstale[t >> 3] |= (uint8_t)(1 << (t & 7));
        disp_any_stale = 1;
        if (t < disp_stale_lo) disp_stale_lo = t;
        if (t > disp_stale_hi) disp_stale_hi = t;
        return;
    }
    tile_word(a, w);
}

/* a word in a block with cell tables only (no sprite or scroll table): the tile cache, and the cell
 * of each table that holds it */
static void cell_word(uint16_t a, uint16_t w)
{
    struct disp *d = &disp;
    unstale(a >> 5);
    uint32_t *row = &d->tile[a >> 5][(a >> 2) & 7];
    int x = (a & 2) * 2;
    uint32_t now = (*row & ~(0xF0F0F0F0u >> x)) | ((c2p[w >> 8] | c2p[w & 0xFF] >> 2) >> x);
    if (now == *row) return;
    *row = now;
    vraw[a] = (uint8_t)(w >> 8);
    vraw[(uint16_t)(a + 1)] = (uint8_t)w;
    vsrc[a >> 5] = 0;
    d->tile_dirty[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->tile_dirty_b[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->any_tile_dirty_b = 1; d->tile_dirty_s[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); d->any_tile_dirty_s = 1;
    d->any_tile_dirty = 1;
    int table = 0;
    for (int k = 0; k < 3; k++) {
        uint32_t o = (uint16_t)(a - d->base[k]);
        if (o >= d->size[k]) continue;
        uint16_t *c = &d->cell[k][o >> 1];
        d->uses[*c & 0x7FF]--;
        if (k == 1) d->uses_b[*c & 0x7FF]--; else d->uses_a[*c & 0x7FF]--;
        *c = w;
        d->uses[w & 0x7FF]++;
        if (k == 1) d->uses_b[w & 0x7FF]++; else d->uses_a[w & 0x7FF]++;
        d->cell_dirty[k][o >> 4] |= (uint8_t)(1 << ((o >> 1) & 7));
        d->any_cell_dirty = 1;
        d->plane_dirty[k] = 1;
        table = 1;
    }
    if (table) d->cells_written += 2; else d->tile_bytes_written += 2;
}

/* a word in a block with the horizontal scroll table only: nothing when it is the same as before (the
 * title sends its whole table every pass, most of it unchanged); else the tile cache and the table */
static void scroll_word(uint16_t a, uint16_t w)
{
    struct disp *d = &disp;
    uint32_t off = (uint16_t)(a - d->hscroll);
    uint8_t hi = (uint8_t)(w >> 8), lo = (uint8_t)w;
    if (off + 1 < 0x380) {
        if (d->hsc[off] == hi && d->hsc[off + 1] == lo) return;   /* (the table mirrors VRAM: the same bytes change nothing) */
        d->hsc[off] = hi;
        d->hsc[off + 1] = lo;
        d->scroll_dirty = 1;
        d->why[25]++;
    }
    tile_word(a, w);
}

void disp_vram_word(uint16_t a, uint16_t w)
{
    if (!(a & 1)) {
        uint8_t k = disp.special[a >> 6];
        if (!k) { tile_word(a, w); return; }
        if (k == 2) { sprite_word(a, w); return; }
        if (k == 1) { cell_word(a, w); return; }
        if (k == 4) { scroll_word(a, w); return; }
    }
    put(a, (uint8_t)(w >> 8));
    put((uint16_t)(a + 1), (uint8_t)w);
}
void disp_vram_long(uint16_t a, uint32_t v) { disp_vram_word(a, (uint16_t)(v >> 16)); disp_vram_word((uint16_t)(a + 2), (uint16_t)v); }
/* ---- the cartridge's tiles, converted once (I-9 step 1) -----------------------------------------
 * The game uploads the players' frames from the cartridge every pass; converting them a word at a
 * time was most of the display backend's share of a match's logic. A tile-aligned upload from the
 * cartridge to tile-aligned VRAM takes each tile's planar rows from this cache instead, made the
 * first time the tile is used (the same bits tile_word would make, so the result is the same) */
static uint32_t cart_size;                               /* (0: no cartridge given; read by address, amiga/host/cart.h) */
static uint32_t *tc_block[0x100000 / 32 / 256 + 1];        /* 256 tiles (8 KB) a block, made when first needed */
static uint8_t tc_phase[0x100000 / 32 / 256 + 1];          /* a block's tiles start at this offset in 32 (the sprite tiles are at $5DE84) */
static uint8_t tc_made[0x100000 / 32 / 8 + 32];
int disp_tile_cache_max = 0x7FFF;                        /* (blocks of 8 KB the cache may make: fewer on a machine without Fast RAM) */
static int tc_count;
void disp_cartridge(const uint8_t *rom, uint32_t size) { (void)rom; cart_size = size > 0x100000 ? 0x100000 : size; }
/* a tile's 32 bytes at cartridge offset off: where they lie in one buffer, else copied into tmp */
static const uint8_t *cart_bytes(uint32_t off, uint8_t tmp[32])
{
    const uint8_t *p = rom_ptr(off);
    if (rom_contig(off) >= 32) return p;
    for (uint32_t i = 0; i < 32; i++) tmp[i] = rom_ptr((off + i) & 0xFFFFF)[0];
    return tmp;
}
/* a block of the tile cache made ahead (the asset pack's TILE chunk: rows as big-endian planar longs):
 * every tile of it made. Kept by the caller for as long as the cache is used */
void disp_sprite_art(const uint32_t *tiles, const uint16_t *tile_word)
{
    memcpy(disp.art_tiles, tiles, sizeof disp.art_tiles);
    memcpy(disp.art_tw, tile_word, sizeof disp.art_tw);
}
void disp_tile_block(unsigned b, unsigned ph, const uint8_t *rows)
{
    if (b >= sizeof tc_phase || ph > 31) return;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    tc_block[b] = (uint32_t *)(uintptr_t)rows;            /* (the pack's own longs: never written, every tile made) */
#else
    if (!tc_block[b] && !(tc_block[b] = malloc(256 * 32))) return;
    for (int i = 0; i < 256 * 8; i++) tc_block[b][i] = (uint32_t)rows[4 * i] << 24 | (uint32_t)rows[4 * i + 1] << 16 | (uint32_t)rows[4 * i + 2] << 8 | rows[4 * i + 3];
#endif
    tc_phase[b] = (uint8_t)ph;
    memset(&tc_made[b * 256 / 8], 0xFF, 256 / 8);
}
int disp_tile_phase(unsigned b) { return b < sizeof tc_phase && tc_block[b] ? tc_phase[b] : -1; }   /* (a block's phase, -1 if none made: amiga/tools/mkpages.py's tile map) */

static const uint32_t *tile_planar(uint32_t off, const uint8_t *src)   /* off: inside the cartridge, even (src: its bytes, or NULL); 0: not cached (no memory, or a block of another phase) */
{
    uint32_t ph = off & 31, key = off - ph, t = key >> 5, b = t >> 8;
    if (!tc_block[b]) {
        if (tc_count >= disp_tile_cache_max || !(tc_block[b] = malloc(256 * 32))) return 0;
        tc_count++;
        tc_phase[b] = (uint8_t)ph;
    } else if (tc_phase[b] != ph) return 0;
    uint32_t *rows = tc_block[b] + (t & 255) * 8;
    if (!(tc_made[t >> 3] >> (t & 7) & 1)) {
        uint8_t tmp[32];
        const uint8_t *p = src ? src : cart_bytes(off, tmp);
        for (int r = 0; r < 8; r++, p += 4)
            rows[r] = (c2p[p[0]] | c2p[p[1]] >> 2) | ((c2p[p[2]] | c2p[p[3]] >> 2) >> 4);
        tc_made[t >> 3] |= (uint8_t)(1 << (t & 7));
    }
    return rows;
}

/* a tile of the cartridge at off (32 bytes, even) as the display's planar rows: from the tile cache when
 * it has the tile's block in its phase, else made into tmp */
const uint32_t *disp_cart_tile(uint32_t off, uint32_t tmp[8])
{
    const uint32_t *rows = off + 32 <= cart_size ? tile_planar(off, 0) : 0;
    if (rows) return rows;
    uint8_t b[32];
    const uint8_t *q = off + 32 <= 0x100000 ? cart_bytes(off, b) : 0;
    if (!q) for (uint32_t i = 0; i < 32; i++) b[i] = rom_ptr((off + i) & 0xFFFFF)[0];
    for (int r = 0; r < 8; r++) {
        const uint8_t *p = (q ? q : b) + 4 * r;
        tmp[r] = (c2p[p[0]] | c2p[p[1]] >> 2) | ((c2p[p[2]] | c2p[p[3]] >> 2) >> 4);
    }
    return tmp;
}

/* the whole sprite table in one block (the game sends it every pass): an entry at a time, those the same
 * as before (and as latched) skipped; the others into the mirrors and VRAM's raw copy, their tiles stale
 * (sprite_word's work for each word, eight bytes at a time) */
static void sat_apply(uint32_t off, const uint8_t *src, uint32_t n)
{
    struct disp *d = &disp;
    for (uint32_t o = off; o < off + n; o += 8, src += 8) {
        uint8_t *sp = &d->spr[o], *st = &d->sat[o];
        if (!memcmp(sp, src, 8) && !memcmp(st, src, 4)) continue;
        if (memcmp(st, src, 4)) { memcpy(st, src, 4); d->sprites_dirty = 1; }
        if (memcmp(sp, src, 8)) {
            memcpy(sp, src, 8);
            d->sprites_dirty = 1;
            uint16_t va = (uint16_t)(d->sprites + o);
            memcpy(&vraw[va], src, 8);                    /* (a tile is 32 bytes: an entry is in one) */
            vsrc[va >> 5] = 0;
            unsigned t = va >> 5;
            tstale[t >> 3] |= (uint8_t)(1 << (t & 7));
            disp_any_stale = 1;
            if (t < disp_stale_lo) disp_stale_lo = t;
            if (t > disp_stale_hi) disp_stale_hi = t;
        }
    }
}
/* I-9: that block kept as it came (one copy) and put in (sat_apply) only when something reads the table or
 * VRAM there, or writes there: the drawing of a pass (disp_sat_sync), a VRAM read or a write to its tiles
 * (marked stale here, so they come through refresh_tile), a table moved, another write to the table. A pass
 * not drawn does none of the entries' work; what is put in is the last table sent, as it would be */
static uint8_t sat_snap[0x280];
static uint32_t snap_off, snap_n;
int disp_sat_pending;
void disp_sat_flush(void)
{
    if (!disp_sat_pending) return;
    disp_sat_pending = 0;
    sat_apply(snap_off, sat_snap, snap_n);
}
static int sat_block(uint16_t a, const uint8_t *src, uint32_t words)  /* -> 0: not such a block */
{
    struct disp *d = &disp;
    uint32_t off = (uint16_t)(a - d->sprites), n = 2 * words;
    if ((off & 7) || (n & 7) || off + n > d->sprites_size || n > sizeof sat_snap) return 0;
    for (uint32_t b = (uint32_t)a >> 6; b <= ((uint32_t)a + n - 1) >> 6; b++) if (d->special[b & 0x3FF] != 2) return 0;
    if (disp_sat_pending && (off != snap_off || n != snap_n)) disp_sat_flush();
    memcpy(sat_snap, src, n);
    snap_off = off; snap_n = n;
    disp_sat_pending = 1;
    unsigned t0 = (uint16_t)(d->sprites + off) >> 5, t1 = (uint16_t)(d->sprites + off + n - 1) >> 5;
    for (unsigned t = t0; t <= t1; t++) tstale[t >> 3] |= (uint8_t)(1 << (t & 7));   /* (its tiles: read or written, the table put in first) */
    disp_any_stale = 1;
    if (t0 < disp_stale_lo) disp_stale_lo = t0;
    if (t1 > disp_stale_hi) disp_stale_hi = t1;
    return 1;
}

void disp_vram_block(uint16_t a, const uint8_t *src, uint32_t words, uint32_t from)
{
    if (a & 1) { for (uint32_t k = 0; k < 2 * words; k++) put((uint16_t)(a + k), src[k]); return; }
    if (disp.special[a >> 6] == 2 && sat_block(a, src, words)) return;
    if (cart_size && from < cart_size && !(from & 1) && !(a & 31)) {   /* (from: the cartridge address src holds, amiga/host/hal_core.c) */
        while (words >= 16 && !disp.special[a >> 6] && from + 32 <= cart_size) {   /* (whole tiles, in tiles-only VRAM) */
            const uint32_t *pl = tile_planar(from, src);
            if (!pl) break;
            tstale[a >> 8] &= (uint8_t)~(1 << ((a >> 5) & 7));   /* (the whole tile written: not stale) */
            uint32_t *row = disp.tile[a >> 5];
            if (memcmp(row, pl, 32)) {
                memcpy(row, pl, 32);
                disp.tile_dirty[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.tile_dirty_b[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.any_tile_dirty_b = 1; disp.tile_dirty_s[a >> 8] |= (uint8_t)(1 << ((a >> 5) & 7)); disp.any_tile_dirty_s = 1;
                disp.any_tile_dirty = 1;
                disp.tile_bytes_written += 32;
            }
            memcpy(&vraw[a], src, 32);
            vsrc[a >> 5] = from + 1;
            disp.tiles_cached++;
            src += 32;
            from += 32;
            a = (uint16_t)(a + 32);
            words -= 16;
        }
        if (!words) return;
    }
    for (; words; words--, src += 2, a = (uint16_t)(a + 2)) {
        uint8_t k = disp.special[a >> 6];
        if (!k) {                                         /* tiles only: the run that is the same as VRAM holds skipped at once */
            uint32_t m = 0;
            while (m < words && !disp.special[(uint16_t)(a + 2 * m) >> 6] && vraw[(uint16_t)(a + 2 * m)] == src[2 * m] && vraw[(uint16_t)(a + 2 * m + 1)] == src[2 * m + 1]) m++;
            if (m) { words -= m - 1; src += 2 * (m - 1); a = (uint16_t)(a + 2 * (m - 1)); continue; }
        }
        if (k == 2) disp_sat_sync();
        if (k == 2) {                                     /* the sprite table: the run of it that is the same as before (and as latched) skipped at once */
            uint32_t off = (uint16_t)(a - disp.sprites), m = 0;
            while (m < words && off + 2 * m + 1 < disp.sprites_size && disp.special[(uint16_t)(a + 2 * m) >> 6] == 2) {
                uint32_t o = off + 2 * m;
                if (disp.spr[o] != src[2 * m] || disp.spr[o + 1] != src[2 * m + 1]) break;
                if ((o & 7) < 4 && (disp.sat[o] != src[2 * m] || disp.sat[o + 1] != src[2 * m + 1])) break;
                m++;
            }
            if (m) { words -= m - 1; src += 2 * (m - 1); a = (uint16_t)(a + 2 * (m - 1)); continue; }
        }
        if (k == 4) {                                     /* the scroll table: the run of it that is the same as before skipped at once */
            uint32_t off = (uint16_t)(a - disp.hscroll), m = 0;
            while (m < words && off + 2 * m + 1 < 0x380 && disp.special[(uint16_t)(a + 2 * m) >> 6] == 4
                   && disp.hsc[off + 2 * m] == src[2 * m] && disp.hsc[off + 2 * m + 1] == src[2 * m + 1]) m++;
            if (m) { words -= m - 1; src += 2 * (m - 1); a = (uint16_t)(a + 2 * (m - 1)); continue; }
        }
        if (!k) tile_word(a, (uint16_t)(src[0] << 8 | src[1]));
        else if (k == 2) sprite_word(a, (uint16_t)(src[0] << 8 | src[1]));
        else if (k == 1) cell_word(a, (uint16_t)(src[0] << 8 | src[1]));
        else if (k == 4) scroll_word(a, (uint16_t)(src[0] << 8 | src[1]));
        else { put(a, src[0]); put((uint16_t)(a + 1), src[1]); }
    }
}
void disp_vram_fill(uint16_t a, uint8_t b, uint32_t n, uint8_t step)
{
    while (n--) { put(a ^ 1, b); a = (uint16_t)(a + step); }
}
void disp_vram_copy(uint16_t a, uint16_t src, uint32_t n, uint8_t step)
{
    while (n--) { put(a ^ 1, disp_byte(src ^ 1)); src++; a = (uint16_t)(a + step); }
}
