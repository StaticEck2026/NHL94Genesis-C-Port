/* The scrolled scene: see disp_obj.h and amiga/notes/p7_design.md. The picture is made with the
 * blitter's two operations (amiga/host/blit.h): copies (restoring a buffer from the rink bitmap) and
 * cookie-cuts through a mask (the rink's high-priority pixels again, plane A, the sprites). The CPU
 * draws into the rink bitmap, the plane A images and the sprite images only when what they show
 * changed, and composes the lines where the VDP's sprite limits apply. On the host the blits run in
 * blit.c's C model, so amiga/tools/halcheck.c's frame-by-frame check covers how they are set up. */
#include <string.h>
#include <stdint.h>
#include "disp_core.h"
#include "disp_obj.h"
#include "disp_draw.h"
#include "blit.h"

struct obj obj;
uint32_t (*obj_clock)(void);
/* the last pass's blits are waited for only before the CPU first writes what they read (the rink, the
 * plane A images, a sprite image they draw): until then the CPU's work goes on beside them */
static int waited;
static uint32_t done_before;                              /* (every blit of the passes before this one is done) */
static uint32_t pass_no;
static void chip_wait(void)
{
    if (waited) return;
    uint32_t t0 = obj_clock ? obj_clock() : 0;
    blit_wait();
    if (obj_clock) obj.wait_start += obj_clock() - t0;
    waited = 1;
    done_before = pass_no;
}

#define SWMAX 40                                          /* screen bytes a line at most (320 pixels) */
static int SW = 32, WPX = 256;                            /* this picture's: bytes a line and pixels (256 or 320) */
#define SH 224
#define AW 42                                             /* bytes a plane row of the plane A images: up to 320 pixels and a spare word */
#define SPW 6                                             /* bytes a plane row of a sprite image: up to 32 pixels and a spare word */
#define SPR_BYTES (SPW * 32 * 6)
#define NSPR OBJ_SPR_SLOTS                                /* (the most: nspr of them used, a power of two) */
static int nspr = OBJ_SPR_SLOTS;
#define MAXR 512
struct rect { int16_t x, y, w, h; };                     /* pixels, in the buffers' coordinates (y wraps at 256) */
static struct rect done[2][MAXR], chg[2][MAXR], adone[2][MAXR];
static int ndone[2], nchg[2], nadone[2], full[2], active;
static int a_ver, b_px0[2] = { -1, -1 }, b_py0[2], b_aver[2];   /* plane A's version, and what each buffer was drawn with */
static uint8_t *a_img, *a_lo_m, *a_hi_m;                 /* plane A and the window on screen: six interleaved planes, and the masks by priority (repeated a plane row) */
static uint8_t a_lo[SH][SWMAX], a_hi[SH][SWMAX];               /* the masks again, a byte a cell row, for the CPU */
static int16_t a_row_lo[SH], a_row_hi[SH];               /* bytes of each line with something in the mask */
static int a_y0[2] = { SH, SH }, a_y1[2] = { 0, 0 };      /* the lines that ever had some of plane A low (0) or high (1) since the last rebuild: [y0, y1) */
static uint16_t a_ent[SH / 8][SWMAX];                     /* the entry each screen cell of A was drawn from */
static uint32_t a_tile_rows[DISP_TILES];                  /* the cell rows of A drawn with each tile, a bit a row (bits left set when a tile goes: a row looked at for nothing) */
static struct rect apend[2][MAXR];                        /* plane A's cells changed since each buffer was drawn (screen rectangles) */
static int napend[2];
static uint8_t *spr_img, *spr_mask;                       /* the sprite images, NSPR slots of them */
/* a slot's image: what it shows (the entry's tile, palette and flips, and the size: the priority bit
 * is not part of the picture), and the pass that last used it. Players of a team showing the same
 * frame share one image, and frames that come round again are found (they were cached by link number) */
static struct { uint32_t key, used; uint8_t valid; } spr_key[NSPR];
static uint32_t spr_drawn[NSPR];               /* (and the pass each slot was last blitted in)*/
/* which cached images take in each tile (a bit a slot), so that a changed tile drops just the images
 * that show it, without every slot's tiles looked up each pass (the players' frames change tiles
 * every pass). A bit may outlive its image (no harm: an image built again); it never misses one */
static uint32_t tslot[DISP_TILES][NSPR / 32];
static uint16_t slot_t0[NSPR], slot_n[NSPR];
static uint8_t rev[256];
static uint8_t rink_hi_cell[64 * 32];                     /* a rink cell has high-priority pixels */
static uint64_t rink_hi_row[32];                          /* the same, a bit a column, a cell row each */
static inline uint64_t col_mask(int c0, int c1)           /* the bits of columns c0 to c1, round 64 */
{
    int n = c1 - c0 + 1, s = c0 & 63;
    if (n >= 64) return ~0ull;
    uint64_t m = (1ull << n) - 1;
    return (m << s) | (s ? m >> (64 - s) : 0);
}

void obj_reset(uint8_t *chip) { obj_reset_parts(chip, chip + OBJ_BUF_BYTES, chip + OBJ_BUF_BYTES + OBJ_A_BYTES, OBJ_SPR_SLOTS); }
void obj_reset_parts(uint8_t *bufs, uint8_t *aimg, uint8_t *spr, int slots)
{
    memset(&obj, 0, sizeof obj);
    nspr = slots >= 32 && slots <= NSPR && !(slots & (slots - 1)) ? slots : NSPR;
    obj.rink = bufs;
    obj.rink_hi = bufs + OBJ_BYTES;
    obj.buf[0] = bufs + 2 * OBJ_BYTES;
    obj.buf[1] = bufs + 3 * OBJ_BYTES;
    a_img = aimg;
    a_lo_m = a_img + AW * 6 * SH;
    a_hi_m = a_lo_m + AW * 6 * SH;
    spr_img = spr;
    spr_mask = spr_img + nspr * SPR_BYTES;
    memset(a_img, 0, (size_t)(3 * AW * 6 * SH));
    memset(spr_key, 0, sizeof spr_key);
    active = 0;
    b_px0[0] = b_px0[1] = -1;
    for (int b = 0; b < 256; b++) {
        int r = 0;
        for (int i = 0; i < 8; i++) r |= ((b >> i) & 1) << (7 - i);
        rev[b] = (uint8_t)r;
    }
}

int obj_scene(void)
{
    const struct disp *d = &disp;
    if ((d->width != 256 && d->width != 320) || (d->reg[11] & 7) || d->plane_w != 64 || d->plane_h != 32 || d->vs[0]) return 0;
    if (disp_hscroll(0, 0)) return 0;
    if (d->reg[0] & 0x20) return 0;                       /* (the left column blanked: not in a match) */
    if (((512 - disp_hscroll(0, 1)) & 511) + d->width > OBJ_COLS * 8) return 0;   /* (scrolled past the window the bitmaps hold: the composed picture) */
    /* (a 320-pixel picture without sprites stays here: sent to the composed picture, a step of the menus'
     * moving background cost 99 ms a pass there on the emulated A1200, against about 6 ms here: the
     * composer's bookkeeping a line and its bytes are dearer than the blitter's redraw of plane A) */
    return 1;
}

/* ---- pixels of tiles ------------------------------------------------------------------------- */

static inline uint32_t tile_row(unsigned e, int r)       /* four plane bytes (byte k plane k, from the top), flips applied */
{
    uint32_t v = disp.tile[e & 0x7FF][(e & 0x1000) ? 7 - r : r];
    if (e & 0x0800) v = (uint32_t)rev[v >> 24] << 24 | (uint32_t)rev[(v >> 16) & 0xFF] << 16 | (uint32_t)rev[(v >> 8) & 0xFF] << 8 | rev[v & 0xFF];
    return v;
}
static inline uint8_t opaque(uint32_t v) { v |= v >> 16; v |= v >> 8; return (uint8_t)v; }

/* a cell entry's row r as the six plane bytes of a colour number (palette line in planes 4 and 5) */
static inline void cell_row(unsigned e, int r, uint8_t *p6, uint8_t *mask)
{
    uint32_t v = tile_row(e, r);
    uint8_t o = opaque(v);
    p6[0] = (uint8_t)(v >> 24); p6[1] = (uint8_t)(v >> 16); p6[2] = (uint8_t)(v >> 8); p6[3] = (uint8_t)v;
    p6[4] = (e & 0x2000) ? o : 0;
    p6[5] = (e & 0x4000) ? o : 0;
    *mask = o;
}

/* ---- the rink bitmap: plane B's cells, and its high-priority pixels as a mask (a plane row each) - */

typedef uint32_t __attribute__((may_alias, aligned(2))) u32w;   /* (a long at an even address: the 68020 moves it whole) */
typedef uint16_t __attribute__((may_alias)) u16w;

/* n bytes from src to d, src at d's byte parity: a byte to an even address, then longs, a word and a
 * byte (Chip RAM: the fewest bus writes; memcpy moved runs under 16 bytes a byte at a time) */
static inline void copy_run(uint8_t *d, const uint8_t *src, int n)
{
    if (n <= 0) return;
    if ((uintptr_t)d & 1) { *d++ = *src++; n--; }
    for (; n >= 4; n -= 4, d += 4, src += 4) *(u32w *)d = *(const u32w *)src;
    if (n & 2) { *(u16w *)d = *(const u16w *)src; d += 2; src += 2; }
    if (n & 1) *d = *src;
}

static inline uint32_t rev4(uint32_t v)                  /* each byte's bits reversed (a horizontal flip) */
{
    return (uint32_t)rev[v >> 24] << 24 | (uint32_t)rev[(v >> 16) & 0xFF] << 16 | (uint32_t)rev[(v >> 8) & 0xFF] << 8 | rev[v & 0xFF];
}

/* the cells cx0 to cx1 of cell row cy, made in Fast RAM a plane row at a time and copied into the
 * rink bitmap and its mask in longs (Chip RAM byte writes are slow); the first 40 columns again at 64 */
#if defined(__mc68020__)
void rink_stage68(uint8_t *pl, uint8_t *ph, const uint16_t *cells, int n, const void *tiles, const uint8_t *rev_, uint8_t *hiout, int hseen);
#endif

/* a cell's eight rows into the staging (plane rows TS bytes apart): the four planes, the palette's two
 * (k4, k5: 0 or 0xFF), each row's opaque pixels in o8. hf: the rows' bits reversed (a horizontal flip) */
static inline uint32_t rink_cell_rows(uint8_t *pl, const uint32_t *tr, int step, uint32_t k4, uint32_t k5, uint8_t *o8, int hf, int TS)
{
    uint32_t any = 0;
    for (int r = 0; r < 8; r++, tr += step, pl += 6 * TS) {
        uint32_t v = *tr;
        if (hf) v = rev4(v);
        uint32_t o = v | v >> 16;
        o = (o | o >> 8) & 0xFF;
        pl[0] = (uint8_t)(v >> 24); pl[TS] = (uint8_t)(v >> 16); pl[2 * TS] = (uint8_t)(v >> 8); pl[3 * TS] = (uint8_t)v;
        pl[4 * TS] = (uint8_t)(o & k4); pl[5 * TS] = (uint8_t)(o & k5);
        o8[r] = (uint8_t)o;
        any |= o;
    }
    return any;
}

/* the cells cx0 to cx1 of cell row cy, made in Fast RAM a plane row at a time and copied into the
 * rink bitmap and its mask in longs (Chip RAM byte writes are slow); the first 40 columns again at 64 */
static void rink_run(int cy, int cx0, int cx1, int dup)
{
    chip_wait();
    static uint32_t tl[2][8 * 6][(64 + 4) / 4];
    enum { TS = sizeof tl[0][0] };                        /* (bytes from one plane row of the staging to the next) */
    if (cx1 > OBJ_COLS - 1) cx1 = OBJ_COLS - 1;           /* (the columns the bitmaps hold: the others never on the screen) */
    if (cx1 < cx0) return;
    (void)dup;
    int n = cx1 - cx0 + 1, par = cx0 & 1;
    obj.rink_cells += (uint32_t)n;
    const uint16_t *cells = &disp.cell[1][cy * 64];
    uint8_t *hic = &rink_hi_cell[cy * 64];
    int hseen = 0;                                        /* (high pixels before or possible now: the mask's bytes made and written) */
    for (int cx = cx0; cx <= cx1; cx++) hseen |= hic[cx] | (cells[cx] & 0x8000);
    uint32_t hbits[2] = { 0, 0 };
#if defined(__mc68020__)
    uint8_t hio[64];                                      /* (the 68020's own code, rink68.S: the loop below's work) */
    rink_stage68((uint8_t *)tl[0] + par, (uint8_t *)tl[1] + par, cells + cx0, n, disp.tile, rev, hio, hseen);
    for (int j = 0; j < n; j++) {
        hic[cx0 + j] = hio[j] != 0;
        if (hio[j]) hbits[(cx0 + j) >> 5] |= 1u << ((cx0 + j) & 31);
    }
#else
    for (int cx = cx0; cx <= cx1; cx++) {
        unsigned e = cells[cx];
        const uint32_t *tr = disp.tile[e & 0x7FF];
        int step = 1;
        if (e & 0x1000) { tr += 7; step = -1; }
        const uint32_t k4 = (e & 0x2000) ? 0xFF : 0, k5 = (e & 0x4000) ? 0xFF : 0;
        uint8_t *pl = (uint8_t *)tl[0] + par + (cx - cx0);
        uint8_t o8[8];
        uint32_t any = (e & 0x0800) ? rink_cell_rows(pl, tr, step, k4, k5, o8, 1, TS) : rink_cell_rows(pl, tr, step, k4, k5, o8, 0, TS);
        if (!(e & 0x8000)) any = 0;
        if (hseen) {
            uint8_t *ph = (uint8_t *)tl[1] + par + (cx - cx0);
            for (int r = 0; r < 8; r++, ph += 6 * TS) {
                uint8_t h = any ? o8[r] : 0;
                ph[0] = h; ph[TS] = h; ph[2 * TS] = h; ph[3 * TS] = h; ph[4 * TS] = h; ph[5 * TS] = h;
            }
        }
        hic[cx] = any != 0;
        if (any) hbits[cx >> 5] |= 1u << (cx & 31);
    }
#endif
    uint64_t run = col_mask(cx0, cx1);
    rink_hi_row[cy] = (rink_hi_row[cy] & ~run) | ((uint64_t)hbits[1] << 32 | hbits[0]);
    for (int r = 0; r < 8; r++)
        for (int k = 0; k < 6; k++) {
            uint32_t o = (uint32_t)(cy * 8 + r) * OBJ_LS + (uint32_t)k * OBJ_RW + (uint32_t)(cx0 + OBJ_LM / 8);
            const uint8_t *sl = (const uint8_t *)tl[0][r * 6 + k] + par, *sh = (const uint8_t *)tl[1][r * 6 + k] + par;
            copy_run(obj.rink + o, sl, n);
            if (hseen) copy_run(obj.rink_hi + o, sh, n);   /* (clear before and after: as it is) */
        }
}

static void add(struct rect *list, int *n, int *overflow, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (*n >= MAXR) { *overflow = 1; return; }
    list[*n].x = (int16_t)x; list[*n].y = (int16_t)y; list[*n].w = (int16_t)w; list[*n].h = (int16_t)h;
    (*n)++;
}

/* a sprite's restore for later, merged with the one before it (most often another piece of the same
 * player) when their box is little more than the two: a blit fewer (each costs the CPU the queue, an
 * interrupt and the blitter's registers). In whole words, the blits' extent; not across the 256 lines' wrap */
static void add_done(int b, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (ndone[b] > 0 && y + h <= 256) {
        struct rect *l = &done[b][ndone[b] - 1];
        if (l->y + l->h <= 256) {
            int a0 = l->x >> 4, a1 = (l->x + l->w + 15) >> 4, c0 = x >> 4, c1 = (x + w + 15) >> 4;
            int u0 = a0 < c0 ? a0 : c0, u1 = a1 > c1 ? a1 : c1;
            int v0 = l->y < y ? l->y : y, v1 = l->y + l->h > y + h ? l->y + l->h : y + h;
            long both = (long)(a1 - a0) * l->h + (long)(c1 - c0) * h, box = (long)(u1 - u0) * (v1 - v0);
            if (box * 4 <= both * 5) {
                l->x = (int16_t)(u0 * 16); l->w = (int16_t)((u1 - u0) * 16);
                l->y = (int16_t)v0; l->h = (int16_t)(v1 - v0);
                return;
            }
        }
    }
    add(done[b], &ndone[b], &full[b], x, y, w, h);
}

/* ---- the blits ---------------------------------------------------------------------------------- */

/* the words of a rectangle of a buffer, rows by six planes, split where the 256 lines wrap */
static void blit_rect(uint8_t *dst, const uint8_t *src_a, const uint8_t *src_b, int x, int y, int w, int h, uint16_t con0)
{
    if (x < 0) { w += x; x = 0; }
    if (x + w > OBJ_RW * 8) w = OBJ_RW * 8 - x;
    if (w <= 0 || h <= 0) return;
    int w0 = x >> 4, w1 = (x + w - 1) >> 4, words = w1 - w0 + 1;
    y &= 255;
    while (h > 0) {
        int rows = h < 256 - y ? h : 256 - y;
        uint32_t off = (uint32_t)y * OBJ_LS + 2u * (uint32_t)w0;
        struct blit bl = { 0 };
        bl.a = src_a + off;
        bl.b = src_b ? src_b + off : 0;
        bl.c = src_b ? dst + off : 0;
        bl.d = dst + off;
        bl.amod = bl.bmod = bl.cmod = bl.dmod = (int16_t)(OBJ_RW - 2 * words);
        bl.con0 = con0;
        bl.fwm = bl.lwm = 0xFFFF;
        bl.w = (uint16_t)words;
        bl.h = (uint16_t)(rows * 6);
        blit_run(&bl);
        h -= rows;
        y = 0;
    }
    obj.restored++;
}
/* a copy of `rows` rows of `words` words, `mod` bytes skipped after each on both sides */
static void blit_area(uint8_t *dst, const uint8_t *src, int words, int rows, int mod)
{
    struct blit bl = { 0 };
    bl.a = src;
    bl.d = dst;
    bl.amod = bl.dmod = (int16_t)mod;
    bl.con0 = BC0_USEA | BC0_USED | MINTERM_COPY_A;
    bl.fwm = bl.lwm = 0xFFFF;
    bl.w = (uint16_t)words;
    bl.h = (uint16_t)rows;
    blit_run(&bl);
}
static void op_copy(uint8_t *buf, const struct rect *r)  /* the rink bitmap into a buffer */
{
    uint32_t w0 = blit_words;
    blit_rect(buf, obj.rink, 0, r->x, r->y, r->w, r->h, BC0_USEA | BC0_USED | MINTERM_COPY_A);
    obj.w_restore += blit_words - w0;
}
static void op_recut(uint8_t *buf, int x, int y, int w, int h)   /* the rink's high-priority pixels again over a rectangle */
{
    uint32_t w0 = blit_words;
    blit_rect(buf, obj.rink_hi, obj.rink, x, y, w, h, BC0_USEA | BC0_USEB | BC0_USEC | BC0_USED | MINTERM_COOKIE);
    obj.w_recut += blit_words - w0;
}

/* an image (six interleaved planes and its mask, `bpr` bytes a plane row) cut into a buffer with its
 * left edge at pixel x of buffer line y, `words` words of each row (the last one taken only for the
 * shift: its own pixels masked off when it is one more than the image needs), rows lines of it */
static void op_cookie_w(uint8_t *buf, const uint8_t *img, const uint8_t *mask, int bpr, int words, int x, int y, int rows)
{
    int s = x & 15;
    y &= 255;
    while (rows > 0) {
        int n = rows < 256 - y ? rows : 256 - y;
        uint8_t *d = buf + (uint32_t)y * OBJ_LS + 2u * (uint32_t)(x >> 4);
        struct blit bl = { 0 };
        bl.a = mask; bl.b = img; bl.c = d; bl.d = d;
        bl.amod = bl.bmod = (int16_t)(bpr - 2 * words);
        bl.cmod = bl.dmod = (int16_t)(OBJ_RW - 2 * words);
        bl.con0 = (uint16_t)(s << 12 | BC0_USEA | BC0_USEB | BC0_USEC | BC0_USED | MINTERM_COOKIE);
        bl.con1 = (uint16_t)(s << 12);
        bl.fwm = 0xFFFF;
        bl.lwm = s ? 0 : 0xFFFF;                          /* (the extra word: only what shifts in from the one before) */
        bl.w = (uint16_t)words;
        bl.h = (uint16_t)(n * 6);
        blit_run(&bl);
        img += n * 6 * bpr;
        mask += n * 6 * bpr;
        rows -= n;
        y = 0;
    }
}

static inline int tile_dirty_used(unsigned t) { t &= 0x7FF; return disp.tile_dirty[t >> 3] >> (t & 7) & 1; }

/* a tile whose pixels changed and that some cell names */
static int a_tiles_changed(void)                          /* a changed tile that plane A or the window uses */
{
    for (int i = 0; i < DISP_TILES / 8; i++) {
        unsigned m = disp.tile_dirty[i];
        for (int j = 0; m; j++, m >>= 1) if ((m & 1) && disp.uses_a[i * 8 + j]) return 1;
    }
    return 0;
}
static int used_tiles_changed(void)
{
    for (int i = 0; i < DISP_TILES / 8; i++) {
        unsigned m = disp.tile_dirty[i];
        for (int j = 0; m; j++, m >>= 1) if ((m & 1) && disp.uses[i * 8 + j]) return 1;
    }
    return 0;
}

/* ---- plane A and the window, in screen coordinates -------------------------------------------- */

static void window_span(int line, int *x0, int *x1)
{
    int width = disp.width, wy = (disp.reg[18] & 0x1F) * 8;
    *x0 = *x1 = 0;
    if ((disp.reg[18] & 0x80) ? line >= wy : line < wy) { *x1 = width; return; }
    int wx = (disp.reg[17] & 0x1F) * 16;
    if (wx > width) wx = width;
    if (disp.reg[17] & 0x80) { *x0 = wx; *x1 = width; } else *x1 = wx;
}

/* screen cells cx0 to cx1 of cell row cy (plane A or the window, by the row's span w0 to w1) into the A
 * images, and the rows' counts: a line at a time made in Fast RAM, then into Chip RAM in longs, only
 * what can show (no image where the masks are clear: the cut takes the buffer there; no mask that is
 * and was clear) */
static void a_run_(int cy, int cx0, int cx1, int w0, int w1);
static void a_run(int cy, int cx0, int cx1, int w0, int w1)   /* (timed: obj.t_arun, raster lines) */
{
    chip_wait();
    uint32_t t0 = obj_clock ? obj_clock() : 0;
    a_run_(cy, cx0, cx1, w0, w1);
    if (obj_clock) obj.t_arun += obj_clock() - t0;
}
/* a line of a run of plane A's cells: row r (r4 = r * 4) of the n entries into the staging (stg: the
 * six planes, then the high mask, then the low, ATS bytes apart), the line's masks a byte a cell (ahi,
 * alo: the old ones read, the new written) and what the line needs (acc) */
#define ATS (SWMAX + 4)
struct aacc { uint8_t or_hi, or_lo, or_ohi, or_olo; int16_t dhi, dlo; };
#if defined(__mc68020__)
void arow68(uint8_t *stg, const uint16_t *ent, int n, int r4, const void *tiles, const uint8_t *rev_, uint8_t *ahi, uint8_t *alo, struct aacc *acc);
#define arow arow68
#else
static void arow(uint8_t *stg, const uint16_t *ent, int n, int r4, const void *tiles, const uint8_t *rev_, uint8_t *ahi, uint8_t *alo, struct aacc *acc)
{
    (void)tiles; (void)rev_;
    const int r = r4 >> 2;
    for (int j = 0; j < n; j++) {
        unsigned e = ent[j];
        uint32_t v = tile_row(e, r);
        uint8_t o = opaque(v);
        stg[j] = (uint8_t)(v >> 24); stg[ATS + j] = (uint8_t)(v >> 16); stg[2 * ATS + j] = (uint8_t)(v >> 8); stg[3 * ATS + j] = (uint8_t)v;
        stg[4 * ATS + j] = (e & 0x2000) ? o : 0;
        stg[5 * ATS + j] = (e & 0x4000) ? o : 0;
        uint8_t hi = (e & 0x8000) ? o : 0, lo = (uint8_t)(o ^ hi);
        uint8_t ohi = ahi[j], olo = alo[j];
        stg[6 * ATS + j] = hi; stg[7 * ATS + j] = lo;
        acc->or_hi |= hi; acc->or_lo |= lo; acc->or_ohi |= ohi; acc->or_olo |= olo;
        acc->dhi = (int16_t)(acc->dhi + (hi != 0) - (ohi != 0));
        acc->dlo = (int16_t)(acc->dlo + (lo != 0) - (olo != 0));
        ahi[j] = hi;
        alo[j] = lo;
    }
}
#endif

static void a_run_(int cy, int cx0, int cx1, int w0, int w1)
{
    static uint8_t stg[8 * ATS];                          /* (the image's six planes, the high mask, the low: at the images' byte parity) */
    const int n = cx1 - cx0 + 1, par = cx0 & 1;
    uint16_t ent[SWMAX];
    obj.a_cells += (uint32_t)n;
    for (int cx = cx0; cx <= cx1; cx++) {
        int win = cx * 8 >= w0 && cx * 8 < w1;
        uint16_t e = win ? disp.cell[2][cy * disp.win_w + cx] : disp.cell[0][cy * 64 + cx];
        ent[cx - cx0] = e;
        a_ent[cy][cx] = e;
        a_tile_rows[e & 0x7FF] |= 1u << cy;
    }
    for (int r = 0; r < 8; r++) {
        int y = cy * 8 + r;
        struct aacc acc = { 0 };
        arow(stg + par, ent, n, r * 4, disp.tile, rev, &a_hi[y][cx0], &a_lo[y][cx0], &acc);
        uint8_t hi_any = acc.or_hi | acc.or_ohi, lo_any = acc.or_lo | acc.or_olo, m_any = acc.or_hi | acc.or_lo;
        a_row_hi[y] = (int16_t)(a_row_hi[y] + acc.dhi);
        a_row_lo[y] = (int16_t)(a_row_lo[y] + acc.dlo);
        if (acc.or_hi) { if (y < a_y0[1]) a_y0[1] = y; if (y >= a_y1[1]) a_y1[1] = y + 1; }
        if (acc.or_lo) { if (y < a_y0[0]) a_y0[0] = y; if (y >= a_y1[0]) a_y1[0] = y + 1; }
        for (int k = 0; k < 6; k++) {
            uint32_t o = (uint32_t)(y * 6 + k) * AW + (uint32_t)cx0;
            if (m_any) copy_run(a_img + o, stg + k * ATS + par, n);
            if (hi_any) copy_run(a_hi_m + o, stg + 6 * ATS + par, n);
            if (lo_any) copy_run(a_lo_m + o, stg + 7 * ATS + par, n);
        }
    }
}

static void a_begin(void)                                 /* (plane A's images and masks emptied: the rows made after, by a_row) */
{
    memset(a_row_lo, 0, sizeof a_row_lo);
    memset(a_row_hi, 0, sizeof a_row_hi);
    memset(a_lo, 0, sizeof a_lo);
    memset(a_hi, 0, sizeof a_hi);
    a_y0[0] = a_y0[1] = SH;
    a_y1[0] = a_y1[1] = 0;
    {                                                     /* (the three images cleared by the blitter: the CPU writes only the lines with something) */
        struct blit bl = { 0 };
        bl.d = a_img;
        bl.con0 = BC0_USED;                               /* (no source, minterm 0: zeros) */
        bl.fwm = bl.lwm = 0xFFFF;
        bl.w = AW / 2;
        bl.h = (uint16_t)(3 * 6 * SH);
        blit_run(&bl);
        blit_wait();
    }
    memset(a_tile_rows, 0, sizeof a_tile_rows);
}
static void a_row(int cy)                                 /* (a cell row of plane A and the window, after a_begin) */
{
    static uint8_t st[3][6][SWMAX];                       /* (a line's plane rows: the image, the high mask, the low mask) */
    int w0, w1;
    window_span(cy * 8, &w0, &w1);
    uint16_t ent[SWMAX];
    for (int cx = 0; cx < SW; cx++) {
        int win = cx * 8 >= w0 && cx * 8 < w1;
        ent[cx] = win ? disp.cell[2][cy * disp.win_w + cx] : disp.cell[0][cy * 64 + cx];
        a_ent[cy][cx] = ent[cx];
        a_tile_rows[ent[cx] & 0x7FF] |= 1u << cy;
        obj.a_cells++;
    }
    for (int r = 0; r < 8; r++) {
        int y = cy * 8 + r, any = 0;
        memset(st, 0, sizeof st);
        for (int cx = 0; cx < SW; cx++) {
            unsigned e = ent[cx];
            if (!disp.tile[e & 0x7FF][(e & 0x1000) ? 7 - r : r]) continue;   /* (a blank row: nothing; the counts and masks were cleared) */
            any = 1;
            uint8_t p6[6], m;
            cell_row(e, r, p6, &m);
            uint8_t hi = (e & 0x8000) ? m : 0, lo = (e & 0x8000) ? 0 : m;
            for (int k = 0; k < 6; k++) { st[0][k][cx] = p6[k]; st[1][k][cx] = hi; st[2][k][cx] = lo; }
            a_row_hi[y] = (int16_t)(a_row_hi[y] + (hi != 0) - (a_hi[y][cx] != 0));
            a_row_lo[y] = (int16_t)(a_row_lo[y] + (lo != 0) - (a_lo[y][cx] != 0));
            a_hi[y][cx] = hi;
            a_lo[y][cx] = lo;
            if (hi) { if (y < a_y0[1]) a_y0[1] = y; if (y >= a_y1[1]) a_y1[1] = y + 1; }
            if (lo) { if (y < a_y0[0]) a_y0[0] = y; if (y >= a_y1[0]) a_y1[0] = y + 1; }
        }
        if (!any) continue;                               /* (a blank line: the images were cleared by the blitter) */
        for (int k = 0; k < 6; k++) {
            uint32_t o = (uint32_t)(y * 6 + k) * AW;
            memcpy(a_img + o, st[0][k], (size_t)SW);
            memcpy(a_hi_m + o, st[1][k], (size_t)SW);
            memcpy(a_lo_m + o, st[2][k], (size_t)SW);
        }
    }
}
/* all of it: a cell row at a time made in Fast RAM and copied into the images in longs */
static void a_layer(void)
{
    chip_wait();
    a_begin();
    for (int cy = 0; cy < SH / 8; cy++) a_row(cy);
}

/* the cells of plane A and the window that were written or show a changed tile (the screen's part:
 * A does not scroll in a scrolled scene) */
/* the lines that have plane A low and high now, exactly (after its cells changed: a_cell only widens
 * the ranges, and an in-match menu over the whole screen would leave them wide for the match) */
static void a_ranges(void)
{
    for (int k = 0; k < 2; k++) {
        const int16_t *c = k ? a_row_hi : a_row_lo;
        int y0 = 0, y1 = SH;
        while (y0 < SH && !c[y0]) y0++;
        while (y1 > y0 && !c[y1 - 1]) y1--;
        a_y0[k] = y0 < y1 ? y0 : SH;
        a_y1[k] = y0 < y1 ? y1 : 0;
    }
}

/* plane A's cells changed since each buffer was drawn, as screen rectangles (merged along a row, in
 * apend): restored and cut again there, the rest of plane A staying in the buffer */

/* all: every cell looked at, its entry against the one it was drawn from (the window moved: a cell of
 * plane A is the window's now, or the other way round) */
static void a_changes(int tiles, int all, int (*more)(void))
{
    int over = 0;
    uint32_t trows = 0;                                   /* (a changed tile: only the rows drawn with one looked at for it) */
    if (tiles && !all) {
        for (int j = 0; j < DISP_TILES / 8; j++) {
            uint8_t b = disp.tile_dirty[j];
            if (!b) continue;
            for (int k = 0; k < 8; k++) if (b >> k & 1) trows |= a_tile_rows[j * 8 + k];
        }
    }
    for (int cy = 0; cy < SH / 8; cy++) {
        int trow = tiles && (all || (trows >> cy & 1));
        if (!trow && !all) {                                     /* (a row with nothing written in either plane: nothing to do) */
            int any = 0;
            const uint8_t *da = &disp.cell_dirty[0][(cy * 64) >> 3], *dw = &disp.cell_dirty[2][(cy * disp.win_w) >> 3];
            for (int j = 0; j <= SW / 8 && !any; j++) any = da[j] | dw[j];
            if (!any) continue;
        }
        int w0, w1;
        window_span(cy * 8, &w0, &w1);                    /* (the window's columns are whole cells: once a row) */
        int run0 = -1, did = 0;
        for (int cx = 0; cx <= SW; cx++) {
            int ch = 0;
            if (cx < SW) {
                int win = cx * 8 >= w0 && cx * 8 < w1, i = win ? cy * disp.win_w + cx : cy * 64 + cx, k = win ? 2 : 0;
                unsigned e = disp.cell[k][i];
                if ((all || (disp.cell_dirty[k][i >> 3] >> (i & 7) & 1)) && e != a_ent[cy][cx]) ch = 1;
                if (trow && tile_dirty_used(e)) ch = 1;
            }
            if (ch && run0 < 0) run0 = cx;
            if (!ch && run0 >= 0) {
                a_run(cy, run0, cx - 1, w0, w1);
                for (int b = 0; b < 2; b++) add(apend[b], &napend[b], &over, run0 * 8, cy * 8, (cx - run0) * 8, 8);
                run0 = -1;
                did = 1;
            }
        }
        if (did && more && !more()) break;               /* (the pass's time is up: the rest at the next look; done cells compare equal. A row with nothing to do is not counted: the rows below it must be reached) */
    }
    if (over) a_ver++;                                    /* (too many: plane A drawn again in full) */
    a_ranges();
}

/* what changed under plane A this pass: the screen lines (rows) and on each the pixels from row_x0 to
 * row_x1 (screen coordinates); plane A is cut again only there */
static int16_t row_x0[SH], row_x1[SH];
static void mark_lines(uint8_t *rows, int y0, int y1, int x0, int x1)   /* screen lines y0 to y1 - 1, pixels x0 to x1 - 1 */
{
    if (x0 < 0) x0 = 0;
    if (x1 > WPX) x1 = WPX;
    /* (only the lines that have plane A read the marks: op_a and the recut over A low) */
    int ya = a_y0[0] < a_y0[1] ? a_y0[0] : a_y0[1], yb = a_y1[0] > a_y1[1] ? a_y1[0] : a_y1[1];
    if (y0 < ya) y0 = ya;
    if (y1 > yb) y1 = yb;
    if (x1 <= x0) return;
    for (int y = y0; y < y1; y++) {
        if (!rows[y]) { rows[y] = 1; row_x0[y] = (int16_t)x0; row_x1[y] = (int16_t)x1; continue; }
        if (x0 < row_x0[y]) row_x0[y] = (int16_t)x0;
        if (x1 > row_x1[y]) row_x1[y] = (int16_t)x1;
    }
}

/* the cuts of plane A since the buffer was last drawn whole, for their restore when it is drawn whole
 * again: kept one by one up to ABOX_AT, then as one box (in lines from the buffer's top line as it was
 * drawn: they wrap at 256); a box restores a little more, a long list cost a blit and an interrupt each
 * (hundreds after a while with the rink still, all restored at its next scroll step) */
#define ABOX_AT 16
static struct { int x0, y0, x1, y1, on; } abox[2];
static void abox_take(int b, int x, int y, int w, int h)
{
    int sy = (y - obj.py0) & 255;
    if (!abox[b].on) { abox[b].x0 = x; abox[b].y0 = sy; abox[b].x1 = x + w; abox[b].y1 = sy + h; abox[b].on = 1; return; }
    if (x < abox[b].x0) abox[b].x0 = x;
    if (sy < abox[b].y0) abox[b].y0 = sy;
    if (x + w > abox[b].x1) abox[b].x1 = x + w;
    if (sy + h > abox[b].y1) abox[b].y1 = sy + h;
}
static void add_a(int b, int x, int y, int w, int h)      /* (a cut of plane A, for its restore later; the same one twice is kept once) */
{
    for (int i = 0; i < nadone[b]; i++)
        if (adone[b][i].x == x && adone[b][i].y == y && adone[b][i].w == w && adone[b][i].h == h) return;
    if (abox[b].on || nadone[b] >= ABOX_AT) {
        for (int i = 0; i < nadone[b]; i++) abox_take(b, adone[b][i].x, adone[b][i].y, adone[b][i].w, adone[b][i].h);
        nadone[b] = 0;
        abox_take(b, x, y, w, h);
        return;
    }
    add(adone[b], &nadone[b], &full[b], x, y, w, h);
}

/* plane A of one priority over the screen lines marked in `rows` that have some of it, in bands of
 * lines, and in each band only the runs of words that have some of it within what changed */
static void op_a(uint8_t *buf, int b, const uint8_t *mask, const uint8_t (*fast)[SWMAX], const int16_t *count, const uint8_t *rows, int ya, int yb)
{
    for (int y = ya; y < yb; y++) {
        if (!rows[y] || !count[y]) continue;
        int y1 = y, s0 = WPX, s1 = 0;
        while (y1 < yb && rows[y1] && count[y1]) {
            if (row_x0[y1] < s0) s0 = row_x0[y1];
            if (row_x1[y1] > s1) s1 = row_x1[y1];
            y1++;
        }
        int w0 = s0 >> 4, w1 = (s1 - 1) >> 4;
        uint8_t any[SWMAX / 2];                           /* (the Fast RAM copy of the mask, a word a column: Chip RAM reads are slow) */
        memset(any, 0, sizeof any);
        for (int l = y; l < y1; l++) {
            const uint8_t *f = fast[l];
            for (int w = w0; w <= w1; w++) any[w] |= f[2 * w] | f[2 * w + 1];
        }
        for (int w = w0; w <= w1; w++) {
            if (!any[w]) continue;
            int r0 = w;
            while (w + 1 <= w1 && any[w + 1]) w++;
            int x = obj.px0 + r0 * 16, words = w - r0 + 1 + ((x & 15) ? 1 : 0);
            uint32_t bw = blit_words;
            op_cookie_w(buf, a_img + (uint32_t)y * 6 * AW + 2u * (uint32_t)r0, mask + (uint32_t)y * 6 * AW + 2u * (uint32_t)r0, AW, words, x, obj.py0 + y, y1 - y);
            obj.w_a += blit_words - bw;
            add_a(b, x & ~15, (obj.py0 + y) & 255, words * 16, y1 - y);
        }
        y = y1;
    }
}

/* ---- the sprites ------------------------------------------------------------------------------ */

struct spr { int x, y, w, h, pri, link; unsigned e; uint32_t art; };   /* (art: the cartridge address of its tiles, the game's note; 0: from VRAM) */
static struct spr sp[80];
static int nsp;
static uint8_t cpu_line[SH];

/* the sprites in link order, and the lines the VDP's limits change (those are composed by the CPU) */
static void sprite_list(void)
{
    int h40 = WPX == 320, total = h40 ? 80 : 64, per_line = h40 ? 20 : 16, link = 0, seen = 0;
    /* the sprites and dots on each line, as differences (a sprite adds at its first line and takes away
     * after its last), summed once over the lines: the counts only grow, so a line over the VDP's
     * limits at the end was over them when its last sprite came */
    static int16_t dcount[SH + 1], ddots[SH + 1];
    static int16_t ly0[80], ly1[80], lmask[80];
    int nl = 0, lmin = SH, lmax = 0;
    memset(dcount, 0, sizeof dcount);
    memset(ddots, 0, sizeof ddots);
    nsp = 0;
    while (seen++ < total) {
        const uint8_t *c = disp.sat + link * 8, *q = disp.spr + link * 8;
        int y = ((c[0] << 8 | c[1]) & 0x3FF) - 128, sh = (c[2] & 3) + 1, sw = ((c[2] >> 2) & 3) + 1, next = c[3] & 0x7F;
        unsigned e = (unsigned)(q[4] << 8 | q[5]);
        int rawx = (q[6] << 8 | q[7]) & 0x1FF, x = rawx - 128;
        uint32_t art = disp.art_tiles[link];
        if (art && disp.art_tw[link] != (uint16_t)e) art = 0; /* (the entry is not the one noted) */
        for (int i = 0; art && i < sw * sh; i++)          /* (and VRAM holds those tiles: uploaded there from the cartridge, nothing written over them since) */
            if (disp_tile_src((e + (unsigned)i) & 0x7FF) != art + 32u * (uint32_t)i + 1) art = 0;
        if (!art) disp_unstale_range(e & 0x7FF, (unsigned)(sw * sh));   /* (its tiles made from VRAM if they are behind it; drawn from the cartridge, not needed) */
        int l0 = y < 0 ? 0 : y, l1 = y + sh * 8 < SH ? y + sh * 8 : SH;
        if (l0 < l1) {
            dcount[l0]++; dcount[l1]--;
            ddots[l0] = (int16_t)(ddots[l0] + sw * 8); ddots[l1] = (int16_t)(ddots[l1] - sw * 8);
            ly0[nl] = (int16_t)l0; ly1[nl] = (int16_t)l1; lmask[nl] = (int16_t)(rawx == 0); nl++;
            if (l0 < lmin) lmin = l0;
            if (l1 > lmax) lmax = l1;
        }
        if (y < SH && y + sh * 8 > 0 && x < WPX && x + sw * 8 > 0) {
            sp[nsp].x = x; sp[nsp].y = y; sp[nsp].w = sw * 8; sp[nsp].h = sh * 8;
            sp[nsp].pri = (e >> 15) & 1; sp[nsp].e = e; sp[nsp].link = link; sp[nsp].art = art;
            nsp++;
        }
        if (!next || next >= total) break;
        link = next;
    }
    for (int l = lmin, cnt = 0, dt = 0; l < lmax; l++) {   /* (the lines with sprites only: the sums are 0 before them) */
        cnt += dcount[l]; dt += ddots[l];
        if (cnt > per_line || dt > WPX) cpu_line[l] = 1;
    }
    for (int i = 0; i < nl; i++) {                        /* (a sprite at X 0 masks the ones after it: a line where an earlier one is) */
        if (!lmask[i]) continue;
        for (int j = 0; j < i; j++) {
            int a0 = ly0[i] > ly0[j] ? ly0[i] : ly0[j], a1 = ly1[i] < ly1[j] ? ly1[i] : ly1[j];
            for (int l = a0; l < a1; l++) cpu_line[l] = 1;
        }
    }
    /* a high-priority sprite under an earlier low-priority one: the VDP takes the earlier one's pixel
     * and its priority; drawing by priority would not, so those lines go to the CPU too */
    for (int i = 0; i < nsp; i++) {
        if (!sp[i].pri) continue;
        for (int j = 0; j < i; j++) {
            if (sp[j].pri) continue;
            if (sp[j].x < sp[i].x + sp[i].w && sp[i].x < sp[j].x + sp[j].w && sp[j].y < sp[i].y + sp[i].h && sp[i].y < sp[j].y + sp[j].h) {
                int y0 = sp[i].y > sp[j].y ? sp[i].y : sp[j].y, y1 = (sp[i].y + sp[i].h < sp[j].y + sp[j].h) ? sp[i].y + sp[i].h : sp[j].y + sp[j].h;
                for (int l = y0 < 0 ? 0 : y0; l < y1 && l < SH; l++) cpu_line[l] = 1;
            }
        }
    }
}

/* a sprite's image and mask in its slot: its tiles (down the columns first), flips and palette line;
 * each of its rows written whole (the bytes right of the sprite and the spare word zero), the rows
 * below it not touched (no blit reads them) */
static inline uint32_t spr_keyof(const struct spr *s)
{
    if (s->art)                                           /* (from the cartridge: its tile there, the size, the flips and palette line) */
        return 0x80000000u | ((s->art >> 5) & 0x7FFF) | (uint32_t)((s->w / 8) << 4 | s->h / 8) << 15 | ((s->e >> 11) & 0xFu) << 23;
    return (s->e & 0x7FFFu) | (uint32_t)((s->w / 8) << 4 | s->h / 8) << 16;
}

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BE(v) (v)
#else
#define BE(v) __builtin_bswap32(v)                        /* (the host: its memory read as the Amiga's, big-endian) */
#endif
/* eight rows of a sprite's image and mask (a band: each of its sw columns' tile, tp[]): row r8 is the
 * tiles' row at byte r0 + r8 * step (vf: from the bottom), each row's bits reversed when hf. A row is
 * nine longs of each: the six plane rows of six bytes (the four columns' bytes, then the spare word),
 * the planes made in registers and written straight to Chip RAM in longs */
#if defined(__mc68020__)
void spr_band68(const uint32_t *const *tp, int sw, int r0, int step, int hf, uint32_t k4, uint32_t k5, uint32_t *di, uint32_t *dm, const uint8_t *rev_);
#define spr_band spr_band68
#else
static void spr_band(const uint32_t *const *tp, int sw, int r0, int step, int hf, uint32_t k4, uint32_t k5, uint32_t *di, uint32_t *dm, const uint8_t *rev_)
{
    for (int r8 = 0, ro = r0; r8 < 8; r8++, ro += step, di += 9, dm += 9) {
        uint32_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
        for (int tx = 0; tx < sw; tx++) {
            int sft = 24 - 8 * tx;
            uint32_t v = tp[tx][ro >> 2];
            if (hf) v = (uint32_t)rev_[v >> 24] << 24 | (uint32_t)rev_[(v >> 16) & 0xFF] << 16 | (uint32_t)rev_[(v >> 8) & 0xFF] << 8 | rev_[v & 0xFF];
            p0 |= (v >> 24) << sft;
            p1 |= ((v >> 16) & 0xFF) << sft;
            p2 |= ((v >> 8) & 0xFF) << sft;
            p3 |= (v & 0xFF) << sft;
        }
        uint32_t m = p0 | p1 | p2 | p3, p4 = m & k4, p5 = m & k5;
        di[0] = BE(p0); di[1] = BE(p1 >> 16); di[2] = BE(p1 << 16); di[3] = BE(p2); di[4] = BE(p3 >> 16); di[5] = BE(p3 << 16);
        di[6] = BE(p4); di[7] = BE(p5 >> 16); di[8] = BE(p5 << 16);
        uint32_t m0 = BE(m), m1 = BE(m >> 16), m2 = BE(m << 16);
        dm[0] = m0; dm[1] = m1; dm[2] = m2; dm[3] = m0; dm[4] = m1; dm[5] = m2; dm[6] = m0; dm[7] = m1; dm[8] = m2;
    }
}
#endif

static void spr_build(const struct spr *s, int slot)
{
    if (spr_key[slot].used >= done_before && spr_key[slot].used < pass_no) chip_wait();   /* (drawn by a pass whose blits may be waiting still) */
    for (unsigned i = 0; i < slot_n[slot]; i++) tslot[(slot_t0[slot] + i) & (DISP_TILES - 1)][slot >> 5] &= ~(1u << (slot & 31));
    slot_t0[slot] = (uint16_t)(s->e & 0x7FF);
    slot_n[slot] = s->art ? 0 : (uint16_t)((s->w / 8) * (s->h / 8));   /* (from the cartridge: no VRAM tile can change it) */
    for (unsigned i = 0; i < slot_n[slot]; i++) tslot[(slot_t0[slot] + i) & (DISP_TILES - 1)][slot >> 5] |= 1u << (slot & 31);
    obj.sprite_builds++;
    /* a row is nine longs of each: the six plane rows of six bytes (the four tile columns' bytes, then
     * the spare word), the planes made in registers and written straight to Chip RAM in longs */
    const unsigned e = s->e, t0 = e & 0x7FF;
    const int sw = s->w / 8, sh = s->h / 8, hf = (e & 0x0800) != 0, vf = (e & 0x1000) != 0;
    const uint32_t k4 = (e & 0x2000) ? ~0u : 0, k5 = (e & 0x4000) ? ~0u : 0;
    uint32_t *di = (uint32_t *)(void *)(spr_img + slot * SPR_BYTES), *dm = (uint32_t *)(void *)(spr_mask + slot * SPR_BYTES);
    for (int tyb = 0; tyb < sh; tyb++) {                  /* (a band of eight rows: each column's tile looked up once) */
        const int trow = vf ? sh - 1 - tyb : tyb;
        const uint32_t *tp[4];
        uint32_t tmp[4][8];
        for (int tx = 0; tx < sw; tx++) {
            int col = hf ? sw - 1 - tx : tx;
            tp[tx] = s->art ? disp_cart_tile(s->art + 32u * (uint32_t)(col * sh + trow), tmp[tx]) : disp.tile[(t0 + (unsigned)(col * sh + trow)) & 0x7FF];
        }
        spr_band(tp, sw, vf ? 28 : 0, vf ? -4 : 4, hf, k4, k5, di, dm, rev);
        di += 8 * 9; dm += 8 * 9;
    }
    spr_key[slot].key = spr_keyof(s);
    spr_key[slot].used = pass_no;
    spr_key[slot].valid = 1;
}

/* a sprite's cached image: its slot, or -1 and in *victim the slot to build it in, from eight places
 * after its key's hash: the free one or the one used longest ago, not one a sprite takes this pass
 * (-1: all eight are). The slot this sprite's link had last is looked at first (most sprites show what
 * they showed the pass before) */
static int16_t link_slot[80];
static int spr_find(uint32_t key, int link, int *victim)
{
    int ls = link_slot[link];
    if (spr_key[ls].valid && spr_key[ls].key == key) return ls;
    int h = (int)((key * 2654435761u) >> 25) & (nspr - 1), v = -1;
    for (int p = 0; p < 8; p++) {
        int i = (h + p) & (nspr - 1);
        if (spr_key[i].valid && spr_key[i].key == key) { link_slot[link] = (int16_t)i; return i; }
        if (spr_key[i].valid && spr_key[i].used == pass_no) continue;
        if (v < 0 || (spr_key[v].valid && (!spr_key[i].valid || spr_key[i].used < spr_key[v].used))) v = i;
    }
    *victim = v;
    return -1;
}

/* the cached sprite images that show a tile changed since they last looked (tile_dirty_s, the images'
 * own marks), drawn this pass or not */
static void spr_invalidate(void)
{
    struct disp *d = &disp;
    if (!d->any_tile_dirty_s) return;
    for (int i = 0; i < DISP_TILES / 8; i++) {
        unsigned m = d->tile_dirty_s[i];
        while (m) {
            int t = i * 8 + __builtin_ctz(m);
            m &= m - 1;
            for (int w = 0; w < nspr / 32; w++) {
                uint32_t bits = tslot[t][w];
                while (bits) { int sl = w * 32 + __builtin_ctz(bits); bits &= bits - 1; spr_key[sl].valid = 0; }
            }
        }
    }
    memset(d->tile_dirty_s, 0, sizeof d->tile_dirty_s);
    d->any_tile_dirty_s = 0;
}

/* the images this pass needs and has not, built while the blitter is idle (before the restores are
 * queued: Chip RAM written then is not waiting behind the blitter) */
static void spr_prebuild(int (*more)(void))
{
    for (int i = 0; i < nsp; i++) {
        if (more && !more()) return;
        uint32_t key = spr_keyof(&sp[i]);
        int victim, slot = spr_find(key, sp[i].link, &victim);
        if (slot >= 0) { spr_key[slot].used = pass_no; continue; }
        if (victim < 0) continue;                         /* (op_sprite's business) */
        spr_build(&sp[i], victim);
        link_slot[sp[i].link] = (int16_t)victim;
    }
}

/* eight pixels (six plane bytes and a mask, the left pixel in bit 7) into the buffer at pixel x of line y */
static inline void put8(uint8_t *buf, int x, int y, const uint8_t *p6, uint8_t m)
{
    if (!m) return;
    int s = x & 7, b = x >> 3;
    uint8_t *l = buf + (y & 255) * OBJ_LS;
    uint8_t m0 = (uint8_t)(m >> s), m1 = s ? (uint8_t)(m << (8 - s)) : 0;
    for (int k = 0; k < 6; k++) {
        uint8_t v0 = (uint8_t)(p6[k] >> s);
        if (m0 && b >= 0) l[k * OBJ_RW + b] = (uint8_t)((l[k * OBJ_RW + b] & ~m0) | (v0 & m0));
        if (m1 && b + 1 < OBJ_RW) {
            uint8_t v1 = (uint8_t)(p6[k] << (8 - s));
            l[k * OBJ_RW + b + 1] = (uint8_t)((l[k * OBJ_RW + b + 1] & ~m1) | (v1 & m1));
        }
    }
}

/* one sprite, cookie-cut, from its tiles (they go down the columns first) */
static void op_sprite_cpu(uint8_t *buf, int b, const struct spr *s)
{
    if (s->art) disp_unstale_range(s->e & 0x7FF, (unsigned)((s->w / 8) * (s->h / 8)));   /* (drawn from VRAM here: its tiles made if they are behind it) */
    int sw = s->w / 8, sh = s->h / 8;
    add(done[b], &ndone[b], &full[b], obj.px0 + s->x, (obj.py0 + s->y) & 255, s->w + 8, s->h);
    for (int ty = 0; ty < s->h; ty++) {
        int y = s->y + ty;
        if (y < 0 || y >= SH) continue;
        int row = (s->e & 0x1000) ? s->h - 1 - ty : ty;
        for (int tx = 0; tx < sw; tx++) {
            int col = (s->e & 0x0800) ? sw - 1 - tx : tx;
            unsigned t = ((s->e & 0x7FF) + (unsigned)(col * sh + (row >> 3))) & 0x7FF;
            unsigned e = t | (s->e & 0x6000) | (s->e & 0x0800);   /* (the tile, its palette line and horizontal flip; the row is chosen here) */
            uint8_t p6[6], m;
            cell_row(e, row & 7, p6, &m);
            int x = s->x + tx * 8;
            if (x <= -8 || x >= WPX) continue;
            if (x < 0) { m = (uint8_t)(m & (0xFF >> -x)); }
            if (x + 8 > WPX) m = (uint8_t)(m & (0xFF << (x + 8 - WPX)));
            put8(buf, obj.px0 + x, obj.py0 + y, p6, m);
        }
    }
}

/* one sprite, cookie-cut into the buffer; the lines off the screen are left out */
static void op_sprite(uint8_t *buf, int b, const struct spr *s, int tiles)
{
    /* its slot (built already by spr_prebuild, mostly), else one built now: see spr_find */
    uint32_t key = spr_keyof(s);
    int victim, slot = spr_find(key, s->link, &victim);
    if (slot >= 0) spr_key[slot].used = pass_no;
    else {
        if (victim < 0) {                                 /* (every place taken this pass: one already drawn, after its blits) */
            int h = (int)((key * 2654435761u) >> 25) & (nspr - 1);
            for (int p = 0; p < 8 && victim < 0; p++) if (spr_drawn[(h + p) & (nspr - 1)] == pass_no) victim = (h + p) & (nspr - 1);
            blit_wait();
            if (victim < 0) { op_sprite_cpu(buf, b, s); return; }   /* (none: drawn by the CPU, not cached) */
        }
        slot = victim;
        spr_build(s, slot);
        link_slot[s->link] = (int16_t)slot;
    }
    spr_drawn[slot] = pass_no;
    int y0 = s->y < 0 ? 0 : s->y, y1 = s->y + s->h > SH ? SH : s->y + s->h;
    if (y1 <= y0) return;
    int x = obj.px0 + s->x;
    if (x < 0 || (x >> 4) + SPW / 2 > OBJ_RW / 2) {        /* (past the buffer's edge: the CPU, clipped to the screen) */
        blit_wait();
        op_sprite_cpu(buf, b, s);
        return;
    }
    const uint8_t *img = spr_img + slot * SPR_BYTES + (uint32_t)(y0 - s->y) * 6 * SPW;
    const uint8_t *mask = spr_mask + slot * SPR_BYTES + (uint32_t)(y0 - s->y) * 6 * SPW;
    int words = (s->w + 15) / 16 + ((x & 15) ? 1 : 0);   /* (the sprite's words, and one for the shift) */
    uint32_t bw = blit_words;
    op_cookie_w(buf, img, mask, SPW, words, x, obj.py0 + y0, y1 - y0);
    obj.w_sprite += blit_words - bw;
    add_done(b, x & ~15, (obj.py0 + y0) & 255, words * 16, y1 - y0);
}

/* ---- the CPU's lines: composed eight pixels at a time, shifted into the buffer -------------------- */

static void cpu_compose(uint8_t *buf, int b, int y)
{
    static uint8_t lp[6][40];
    uint8_t *const out[6] = { lp[0], lp[1], lp[2], lp[3], lp[4], lp[5] };
    disp_planar_line(y, out);
    int by = (obj.py0 + y) & 255, s0 = obj.px0 & 7, b0 = obj.px0 >> 3;
    uint8_t *l = buf + by * OBJ_LS;
    static uint32_t tl[(SWMAX + 4) / 4];                 /* (the line's plane row made in Fast RAM, at the buffer's byte parity, then copied in longs) */
    for (int k = 0; k < 6; k++) {
        uint8_t *d = l + k * OBJ_RW + b0, *t = (uint8_t *)tl + ((uintptr_t)d & 1);
        int n = SW;
        if (!s0) memcpy(t, lp[k], SW);
        else {
            uint8_t keep = (uint8_t)(0xFF << (8 - s0));
            t[0] = (uint8_t)((d[0] & keep) | (lp[k][0] >> s0));
            for (int i = 1; i < SW; i++) t[i] = (uint8_t)(lp[k][i - 1] << (8 - s0) | lp[k][i] >> s0);
            t[SW] = (uint8_t)((d[SW] & (0xFF >> s0)) | (uint8_t)(lp[k][SW - 1] << (8 - s0)));
            n = SW + 1;
        }
        if ((uintptr_t)d & 1) { *d++ = *t++; n--; }
        memcpy(d, t, (size_t)n);
    }
    add(done[b], &ndone[b], &full[b], obj.px0, by, WPX + 8, 1);
    obj.cpu_lines++;
}

/* ---- the update -------------------------------------------------------------------------------- */

static void mark_rect(uint8_t *rows, const struct rect *r)   /* the screen pixels a buffer rectangle covers */
{
    int x0 = (r->x & ~15) - obj.px0, x1 = ((r->x + r->w + 15) & ~15) - obj.px0;   /* (whole words of the buffer: the blits' extent) */
    int y = (r->y - obj.py0) & 255, end = y + r->h;       /* (the buffer's lines wrap at 256: at most two runs) */
    mark_lines(rows, y, end < 256 ? end : 256, x0, x1);
    if (end > 256) mark_lines(rows, 0, end - 256, x0, x1);
}

/* the buffers' pixel at the screen's left edge: the rink's x there plus the left margin (OBJ_LM, where
 * the sprites partly left of the screen are blitted, not drawn by the CPU) */
static int scene_px0(void)
{
    return ((512 - disp_hscroll(0, 1)) & 511) + OBJ_LM;
}

/* the rink's cells changed and not yet made (a bit each): a cell is made when it comes onto the
 * screen, with a margin for the blits' whole words and the sprites at the edges. Most of a match's
 * changes are off it: the plane's 512 pixels against the screen's 256, the rows the game writes ahead
 * of the scroll, the crowd's frames */
static uint64_t rk_stale[32];                             /* (a cell row each, a bit a column) */
static inline int tile_b_dirty(unsigned e) { e &= 0x7FF; return disp.tile_dirty_b[e >> 3] >> (e & 7) & 1; }

/* the game's changes to the rink since it last looked (its cells written; the tiles it shows changed)
 * into rk_stale; the display's marks for them cleared (the rink's own: plane B's cells, tile_dirty_b) */
static void rink_take(void)
{
    struct disp *d = &disp;
    if (d->any_tile_dirty_b) {
        int used = 0;
        for (int i = 0; i < DISP_TILES / 8 && !used; i++)
            for (unsigned m = d->tile_dirty_b[i], j = 0; m; j++, m >>= 1)
                if ((m & 1) && d->uses_b[i * 8 + j]) { used = 1; break; }
        if (used)                                         /* (a tile the rink shows changed: every cell looked at) */
            for (int i = 0; i < 64 * 32; i++) if (tile_b_dirty(d->cell[1][i])) rk_stale[i >> 6] |= 1ull << (i & 63);
        memset(d->tile_dirty_b, 0, sizeof d->tile_dirty_b);
        d->any_tile_dirty_b = 0;
    }
    if (d->plane_dirty[1]) {
        for (int cy = 0; cy < 32; cy++) {
            const uint8_t *cd = &d->cell_dirty[1][cy * 8];
            uint32_t lo = (uint32_t)cd[0] | (uint32_t)cd[1] << 8 | (uint32_t)cd[2] << 16 | (uint32_t)cd[3] << 24;
            uint32_t hi = (uint32_t)cd[4] | (uint32_t)cd[5] << 8 | (uint32_t)cd[6] << 16 | (uint32_t)cd[7] << 24;
            if (lo | hi) rk_stale[cy] |= (uint64_t)hi << 32 | lo;
        }
        memset(d->cell_dirty[1], 0, sizeof d->cell_dirty[1]);
        d->plane_dirty[1] = 0;
    }
}

static uint64_t rink_vis(int px0)                         /* the plane's columns on the screen, with the margin */
{
    uint64_t vis;
    int c0 = (px0 - 24) >> 3, c1 = (px0 + WPX + 24) >> 3;
    if (c0 < 0) c0 = 0;
    c0 -= OBJ_LM / 8; c1 -= OBJ_LM / 8;                   /* (the rink's columns) */
    if (c0 < 0) c0 = 0;
    if (c1 > OBJ_COLS - 1) c1 = OBJ_COLS - 1;
    vis = c1 >= c0 ? col_mask(c0, c1) : 0;
    return vis;
}

/* the waiting cells on the screen made, in runs; more (if given): asked after each run whether to go on */
static void rink_visible(int px0, int py0, int (*more)(void))
{
    uint64_t vis = rink_vis(px0);
    for (int j = 0, r0 = (py0 >> 3) - 1; j < SH / 8 + 3; j++) {
        int cy = (r0 + j) & 31;
        uint64_t m = rk_stale[cy] & vis;
        uint32_t lo = (uint32_t)m, hi = (uint32_t)(m >> 32);
        for (int cx = 0; cx < 64;) {                      /* (the runs of set bits) */
            uint32_t w = cx < 32 ? lo >> cx : hi >> (cx - 32);
            if (!w) { cx = cx < 32 ? 32 : 64; continue; }
            cx += __builtin_ctz(w);
            int e = cx;
            while (e < 64 && (e < 32 ? lo >> e & 1 : hi >> (e - 32) & 1)) e++;
            int y = cy * 8, x0 = cx * 8 + OBJ_LM, x1 = e * 8 + OBJ_LM;
            rink_run(cy, cx, e - 1, 1);
            rk_stale[cy] &= ~col_mask(cx, e - 1);
            for (int b = 0; b < 2; b++)                   /* (the run's restore) */
                add(chg[b], &nchg[b], &full[b], x0, y, x1 - x0, 8);
            cx = e;
            if (more && !more()) return;
        }
    }
}

/* passes not drawn (verify.c, SKIP): the rink's cells waiting on the screen, counted, and made ahead of
 * the next picture while the pass has time. A pass whose picture would wait on many of them is not
 * drawn: they are made over the passes that follow, the last picture staying up (as a pass not drawn
 * for time does, D-18), and every picture drawn is whole */
/* a rebuild made ahead (verify.c, SKIP): the rink and plane A made over passes not drawn while the
 * last picture stays up (neither is on the screen: the buffers are), obj_update then making only what
 * changed since and copying the rink into the buffers. A register that places them changing on the
 * way starts it again */
static const uint8_t pre_reg_list[] = { 2, 3, 4, 5, 11, 12, 13, 16, 17, 18 };
static struct { int on, ready, rink_redo, stage, cy, width; uint8_t regs[sizeof pre_reg_list]; } pre;
static int pre_same(void)
{
    if (pre.width != disp.width) return 0;
    for (unsigned i = 0; i < sizeof pre_reg_list; i++) if (pre.regs[i] != disp.reg[pre_reg_list[i]]) return 0;
    return 1;
}
static int pre_work(int (*more)(void))                    /* (1: made, the rebuild waits only on obj_update) */
{
    if (pre.on && !pre_same()) pre.on = pre.ready = 0;
    if (!pre.on) {
        pre.on = 1;
        pre.ready = 0;
        pre.width = disp.width;
        for (unsigned i = 0; i < sizeof pre_reg_list; i++) pre.regs[i] = disp.reg[pre_reg_list[i]];
        pre.rink_redo = !active || (disp.layout_regs & ((1u << 4) | (1u << 16)));
        pre.stage = 0;
        pre.cy = 0;
        chip_wait();                                      /* (the last picture's blits read the rink and plane A) */
        if (pre.rink_redo) {
            memset(rk_stale, 0, sizeof rk_stale);
            memset(disp.tile_dirty_b, 0, sizeof disp.tile_dirty_b);
            disp.any_tile_dirty_b = 0;
        }
    }
    WPX = disp.width;
    SW = WPX / 8;
    if (pre.stage == 0) {                                 /* the rink */
        if (pre.rink_redo) {
            while (pre.cy < 32) { rink_run(pre.cy++, 0, 63, 0); if (!more()) return 0; }
        } else {
            rink_take();
            rink_visible(scene_px0(), disp.vs[1] & 255, more);
            if (!more()) return 0;
        }
        pre.stage = 1;
        pre.cy = 0;
    }
    if (pre.stage == 1) { a_begin(); pre.stage = 2; if (!more()) return 0; }
    if (pre.stage == 2) {                                 /* plane A and the window, a cell row at a time */
        while (pre.cy < SH / 8) { a_row(pre.cy++); if (pre.cy < SH / 8 && !more()) return 0; }
        pre.stage = 3;
        pre.ready = 1;
    }
    return pre.ready;
}
int obj_rebuild_waits(void) { return !active || (disp.layout_dirty && (disp.layout_regs & ~((1u << 17) | (1u << 18)))); }

static int rink_layout_waits(void)
{
    const uint32_t win_regs = (1u << 17) | (1u << 18);
    return !active || (disp.layout_dirty && (disp.layout_regs & ~win_regs));
}
static inline int pop32(uint32_t v)                       /* bits set, by nibble pairs */
{
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    v = (v + (v >> 4)) & 0x0F0F0F0Fu;
    return (int)((v + (v >> 8) + (v >> 16) + (v >> 24)) & 0x3F);
}
int obj_pending(void)
{
    if (rink_layout_waits() && !(pre.ready && pre_same())) return 0x7FFF;   /* (a rebuild comes: made ahead over passes not drawn, the last picture staying up; once made, what changed since is counted as for any pass) */
    WPX = disp.width;
    SW = WPX / 8;
    rink_take();
    uint64_t vis = rink_vis(scene_px0());
    int n = 0;
    for (int j = 0, r0 = ((disp.vs[1] & 255) >> 3) - 1; j < SH / 8 + 3; j++) {
        uint64_t m = rk_stale[(r0 + j) & 31] & vis;
        if (m) n += pop32((uint32_t)m) + pop32((uint32_t)(m >> 32));   /* (the 68020 has no bit count: libgcc's loop was 2% of the menus) */
    }
    obj.pend_rink = (uint32_t)n;
    /* and plane A's cells whose entry is not the one drawn (written by the game, or the window moved) */
    if (disp.plane_dirty[0] || disp.plane_dirty[2] || disp.layout_dirty) {
        int all = disp.layout_dirty;
        for (int cy = 0; cy < SH / 8; cy++) {
            if (!all) {                                   /* (a row with nothing written in either plane: nothing to count) */
                int any = 0;
                const uint8_t *da = &disp.cell_dirty[0][(cy * 64) >> 3], *dw = &disp.cell_dirty[2][(cy * disp.win_w) >> 3];
                for (int j = 0; j <= SW / 8 && !any; j++) any = da[j] | dw[j];
                if (!any) continue;
            }
            int w0, w1;
            window_span(cy * 8, &w0, &w1);
            for (int cx = 0; cx < SW; cx++) {
                int win = cx * 8 >= w0 && cx * 8 < w1, i = win ? cy * disp.win_w + cx : cy * 64 + cx, k = win ? 2 : 0;
                if ((all || (disp.cell_dirty[k][i >> 3] >> (i & 7) & 1)) && disp.cell[k][i] != a_ent[cy][cx]) n++;
            }
        }
    }
    return n;
}
void obj_background(int (*more)(void))
{
    if (rink_layout_waits() && (!pre_work(more) || !more())) return;   /* (a rebuild comes: made ahead first, then what changed since as for any pass) */
    WPX = disp.width;
    SW = WPX / 8;
    waited = 0;
    rink_take();
    rink_visible(scene_px0(), disp.vs[1] & 255, more);
    /* then plane A's changed cells (the game's writes, the window's move), while there is time: a cell
     * drawn here compares equal at the next look, so what is left is all that is done again */
    if (more() && (disp.plane_dirty[0] || disp.plane_dirty[2] || disp.layout_dirty)) a_changes(0, disp.layout_dirty, more);
    /* then the sprite images the sprite table shows now and the cache has not (most will still show) */
    if (more()) {
        memset(cpu_line, 0, sizeof cpu_line);
        sprite_list();
        spr_invalidate();
        spr_prebuild(more);
    }
}

static uint32_t ph_last;
#define PHASE(k) do { if (obj_clock) { uint32_t now_ = obj_clock(); obj.ph[k] += now_ - ph_last; ph_last = now_; } } while (0)
void obj_update(void)
{
    if (obj_clock) ph_last = obj_clock();
    struct disp *d = &disp;
    obj.updates++;
    pass_no++;
    SW = d->width / 8;
    WPX = d->width;
    disp_unstale_used();                                  /* (the sprite table's tiles, behind VRAM: made again if a cell names one) */
    waited = 0;
    /* the window's place (registers 17 and 18: an in-match message bar coming and going, most of a
     * match's layout changes) changes only plane A and the window: that is drawn again in full, the
     * rink and the buffers stay */
    const uint32_t win_regs = (1u << 17) | (1u << 18);
    int rebuild = !active || (d->layout_dirty && (d->layout_regs & ~win_regs));
    int a_redo = !rebuild && d->layout_dirty;
    int tiles = !rebuild && d->any_tile_dirty && used_tiles_changed();
    if (rebuild) {
        chip_wait();                                      /* (the last pass's blits read the rink) */
        uint32_t r0 = obj_clock ? obj_clock() : 0;
        /* the rink made again only when its plane moved or changed size (registers 4 and 16), or on the way
         * in from the composed picture; another layout change (the width, the scroll table's or the
         * window's place) leaves it as it is, its waiting cells made */
        int rink_redo = !active || (d->layout_regs & ((1u << 4) | (1u << 16)));
        uint32_t r1;
        if (pre.ready && pre_same()) {                    /* (made ahead over passes not drawn: only what changed since) */
            rink_take();
            rink_visible(scene_px0(), d->vs[1] & 255, 0);
            r1 = obj_clock ? obj_clock() : 0;
            a_changes(d->any_tile_dirty && used_tiles_changed() && a_tiles_changed(), 0, 0);
            obj.pre_used++;
        } else {
            if (rink_redo) {
                for (int cy = 0; cy < 32; cy++) rink_run(cy, 0, 63, 0);
                memset(rk_stale, 0, sizeof rk_stale);
                memset(d->tile_dirty_b, 0, sizeof d->tile_dirty_b);
                d->any_tile_dirty_b = 0;
            } else {
                rink_take();
                rink_visible(scene_px0(), d->vs[1] & 255, 0);
            }
            r1 = obj_clock ? obj_clock() : 0;
            a_layer();
        }
        pre.on = pre.ready = 0;
        a_ver++;
        napend[0] = napend[1] = 0;
        memset(spr_key, 0, sizeof spr_key);
        memset(d->tile_dirty_s, 0, sizeof d->tile_dirty_s);
        d->any_tile_dirty_s = 0;
        uint32_t r2 = obj_clock ? obj_clock() : 0;
        uint32_t r3 = obj_clock ? obj_clock() : 0;
        /* the blitter copies the rink into both buffers (Chip RAM the CPU writes at about 2 MB/s with the
         * screen up) */

        blit_area(obj.buf[0], obj.rink, OBJ_RW / 2, OBJ_RH * 6, 0);
        blit_area(obj.buf[1], obj.rink, OBJ_RW / 2, OBJ_RH * 6, 0);
        if (obj_clock) { uint32_t r4 = obj_clock(); obj.rb[0] += r0 - ph_last; obj.rb[1] += r1 - r0; obj.rb[2] += r2 - r1; obj.rb[3] += r3 - r2; obj.rb[4] += r4 - r3; }
        ndone[0] = ndone[1] = nchg[0] = nchg[1] = nadone[0] = nadone[1] = full[0] = full[1] = 0;
        abox[0].on = abox[1].on = 0;
        active = 1;
        obj.rebuilds++;
        if (obj_clock) obj.ph_rebuild += obj_clock() - ph_last;
    } else {
        uint32_t t1 = obj_clock ? obj_clock() : 0;
        /* the rink's cells that changed: marked, and made when they are on the screen (below) */
        rink_take();
        rink_visible(scene_px0(), d->vs[1] & 255, 0);
        uint32_t t2 = obj_clock ? obj_clock() : 0;
        int tiles_a = tiles && a_tiles_changed();         /* (a tile plane A or the window uses changed: every cell of A looked at) */
        if (a_redo) { a_changes(tiles_a, 1, 0); obj.a_redos++; }   /* (the cells whose entry is another now: as any change of plane A) */
        else if (d->plane_dirty[0] || d->plane_dirty[2] || tiles_a) a_changes(tiles_a, 0, 0);
        if (obj_clock) { uint32_t t3 = obj_clock(); obj.ph_rink += t2 - t1; obj.ph_a += t3 - t2; }
    }
    PHASE(0);
    memset(cpu_line, 0, sizeof cpu_line);
    {
        uint32_t s0 = obj_clock ? obj_clock() : 0;
        sprite_list();
        uint32_t s1 = obj_clock ? obj_clock() : 0;
        spr_invalidate();
        uint32_t s2 = obj_clock ? obj_clock() : 0;
        spr_prebuild(0);                                   /* (the blitter is idle still: nothing of this pass queued) */
        if (obj_clock) { uint32_t s3 = obj_clock(); obj.t_slist += s1 - s0; obj.t_sinval += s2 - s1; obj.t_sbuild += s3 - s2; }
    }
    PHASE(2);
    int b = obj.shown ^ 1;
    uint8_t *buf = obj.buf[b];
    obj.px0 = scene_px0();
    obj.py0 = d->vs[1] & 255;
    /* plane A stays in this buffer when the scroll and plane A are what they were when it was drawn:
     * then it is drawn again only on the lines where something is restored or drawn */
    int stay = !full[b] && b_px0[b] == obj.px0 && b_py0[b] == obj.py0 && b_aver[b] == a_ver;
    static uint8_t rows[SH];
    memset(rows, !stay, sizeof rows);
    if (!stay) for (int y = 0; y < SH; y++) { row_x0[y] = 0; row_x1[y] = (int16_t)WPX; }
    if (full[b]) blit_area(buf, obj.rink, OBJ_RW / 2, OBJ_RH * 6, 0);
    else {
        for (int i = 0; i < ndone[b]; i++) { op_copy(buf, &done[b][i]); if (stay) mark_rect(rows, &done[b][i]); }
        for (int i = 0; i < nchg[b]; i++) { op_copy(buf, &chg[b][i]); if (stay) mark_rect(rows, &chg[b][i]); }
        if (!stay) {
            for (int i = 0; i < nadone[b]; i++) op_copy(buf, &adone[b][i]);
            if (abox[b].on) {                             /* (the box, at the top line this buffer was drawn with) */
                struct rect r = { (int16_t)abox[b].x0, (int16_t)((abox[b].y0 + b_py0[b]) & 255), (int16_t)(abox[b].x1 - abox[b].x0), (int16_t)(abox[b].y1 - abox[b].y0) };
                op_copy(buf, &r);
            }
        }
        else
            for (int i = 0; i < napend[b]; i++) {         /* (plane A's changed cells: the rink there again, then A cut there) */
                struct rect r = { (int16_t)(obj.px0 + apend[b][i].x), (int16_t)((obj.py0 + apend[b][i].y) & 255), apend[b][i].w, apend[b][i].h };
                op_copy(buf, &r);
                mark_rect(rows, &r);
            }
    }
    napend[b] = 0;
    if (!stay) { nadone[b] = 0; abox[b].on = 0; }
    ndone[b] = nchg[b] = full[b] = 0;
    PHASE(1);
    if (stay) {
        uint32_t m0 = obj_clock ? obj_clock() : 0;
        for (int i = 0; i < nsp; i++)
            mark_lines(rows, sp[i].y, sp[i].y + sp[i].h, sp[i].x, sp[i].x + sp[i].w);
        if (obj_clock) obj.t_smarks += obj_clock() - m0;
    }
    /* the painter's order: A low, sprites low, the rink's high pixels again, A high, sprites high */
    PHASE(2);
    op_a(buf, b, a_lo_m, a_lo, a_row_lo, rows, a_y0[0], a_y1[0]);
    for (int i = nsp - 1; i >= 0; i--) if (!sp[i].pri) op_sprite(buf, b, &sp[i], tiles);
    for (int i = 0; i < nsp; i++)
        if (!sp[i].pri) {
            int y0 = sp[i].y < 0 ? 0 : sp[i].y, y1 = sp[i].y + sp[i].h > SH ? SH : sp[i].y + sp[i].h;
            if (y1 <= y0) continue;
            int x0 = obj.px0 + (sp[i].x < 0 ? 0 : sp[i].x), any = 0;
            int rc0 = (x0 >> 3) - OBJ_LM / 8, rc1 = ((x0 + sp[i].w + 15) >> 3) - OBJ_LM / 8;   /* (its cell columns of the rink) */
            if (rc0 < 0) rc0 = 0;
            if (rc1 > OBJ_COLS - 1) rc1 = OBJ_COLS - 1;
            uint64_t cols = rc1 >= rc0 ? col_mask(rc0, rc1) : 0;
            for (int cy = (obj.py0 + y0) >> 3; cy <= (obj.py0 + y1 - 1) >> 3 && !any; cy++)   /* (only where the rink has high pixels) */
                any = (rink_hi_row[cy & 31] & cols) != 0;
            if (!any) continue;
            op_recut(buf, x0, obj.py0 + y0, sp[i].w + 16, y1 - y0);
            mark_lines(rows, y0, y1, (x0 & ~15) - obj.px0, ((x0 + sp[i].w + 31) & ~15) - obj.px0);   /* (plane A high again where the recut went: its whole words) */
        }
    for (int y = a_y0[0]; y < a_y1[0]; y++) {             /* (and over plane A low on the lines it was drawn) */
        if (!rows[y] || !a_row_lo[y]) continue;
        int y1 = y;
        while (y1 < a_y1[0] && rows[y1] && a_row_lo[y1]) { row_x0[y1] = 0; row_x1[y1] = (int16_t)WPX; y1++; }
        op_recut(buf, obj.px0, obj.py0 + y, WPX + 16, y1 - y);
        y = y1;
    }
    PHASE(3);
    op_a(buf, b, a_hi_m, a_hi, a_row_hi, rows, a_y0[1], a_y1[1]);
    for (int i = nsp - 1; i >= 0; i--) if (sp[i].pri) op_sprite(buf, b, &sp[i], tiles);
    PHASE(4);
    int any_cpu = 0;
    for (int y = 0; y < SH; y++) any_cpu |= cpu_line[y];
    if (any_cpu) {
        for (int i = 0; i < nsp; i++)                     /* (the lines composed from VRAM: the tiles of the sprites drawn from the cartridge made if behind) */
            if (sp[i].art) disp_unstale_range(sp[i].e & 0x7FF, (unsigned)((sp[i].w / 8) * (sp[i].h / 8)));
        blit_wait();
        for (int y = 0; y < SH; y++) if (cpu_line[y]) cpu_compose(buf, b, y);
    }
    PHASE(5);
    b_px0[b] = obj.px0;
    b_py0[b] = obj.py0;
    b_aver[b] = a_ver;
    obj.shown = b;
    if (d->any_tile_dirty) memset(d->tile_dirty, 0, sizeof d->tile_dirty);
    for (int k = 0; k < 3; k++) if (d->plane_dirty[k]) memset(d->cell_dirty[k], 0, sizeof d->cell_dirty[k]);
    d->any_tile_dirty = d->any_cell_dirty = d->layout_dirty = d->sprites_dirty = d->scroll_dirty = 0;
    d->layout_regs = 0;
    d->plane_dirty[0] = d->plane_dirty[1] = d->plane_dirty[2] = 0;
}

void obj_leave(void) { pre.on = pre.ready = 0; active = 0; b_px0[0] = b_px0[1] = -1; }

/* the shown window as six planes of 40 bytes a line (a 256-pixel picture at the left), for the
 * planes' hash both sides compute */
void obj_window(uint8_t *const planes[6])
{
    blit_wait();
    int s = obj.px0 & 7;
    for (int y = 0; y < SH; y++) {
        const uint8_t *l = obj.buf[obj.shown] + ((obj.py0 + y) & 255) * OBJ_LS + (obj.px0 >> 3);
        for (int k = 0; k < 6; k++) {
            uint8_t *o = planes[k] + y * 40;
            for (int bx = 0; bx < SW; bx++) o[bx] = (uint8_t)(s ? (l[k * OBJ_RW + bx] << s | l[k * OBJ_RW + bx + 1] >> (8 - s)) : l[k * OBJ_RW + bx]);
            for (int bx = SW; bx < 40; bx++) o[bx] = 0;
        }
    }
}

int obj_pixel(int x, int y)
{
    int px = obj.px0 + x, by = (obj.py0 + y) & 255, c = 0;
    for (int k = 0; k < 6; k++) c |= ((obj.buf[obj.shown][by * OBJ_LS + k * OBJ_RW + (px >> 3)] >> (7 - (px & 7))) & 1) << k;
    return c;
}
