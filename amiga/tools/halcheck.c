/* halcheck: amiga/host/hal_core.c (the Amiga port's answers to the game's hardware requests),
 * built for the host with the same src/ the Amiga runs, played over a script and checked frame by
 * frame against the reference host build's golden run (out/golden/NAME.golden, make golden). Each
 * golden line holds the FNV-1a 64 hashes of work RAM (as the 68000 has it) and of the VDP's state
 * (registers, VRAM, CRAM, VSRAM) at the game's wait. This tool keeps a VRAM copy only to hash it:
 * the Amiga program keeps none (PROMPT.md section 4).
 *
 * Usage: halcheck ROM GOLDEN FRAMES [SCRIPT]  -> exit 0 when every frame's RAM and VDP hashes match.
 * -o FILE writes the per-frame RAM hashes the Amiga's verify build checks (amiga/host/hash.h,
 * 4 bytes a frame, big-endian). */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include "pack.h"
static const uint8_t *pack_tile_chunk;
static uint32_t pack_tile_len;
#include <string.h>
#include "game.h"
#include "mem.h"
#include "rom.h"
#include "rules.h"
#include "rosters.h"
#include "hal_core.h"
#include "hash.h"
#include "intent.h"
#include "sndcmd.h"
#include "disp_core.h"
#include "disp_draw.h"
#include "disp_obj.h"
#include "blit.h"
#include "mdrt/vdp.h"                                     /* the host build's renderer: the picture reference only */
#ifdef ROM_SEGMENTED
#include <sys/mman.h>
#include <unistd.h>
#include "romseg_gen.h"
/* HALCHECK_SEGS (amiga/tools/halcheck.sh with the segmented rom.h, amiga/tools/mem_be.py --rom-only):
 * each segment of the cartridge in a mapping of its own with no access on either side, its bytes against
 * the far side (right, the default) or the near side (left): a pointer the game walks out of its segment
 * stops the run (SIGSEGV) where amiga/tools/mksegs.py's cut is wrong */
const uint8_t *rom_blk[ROM_SIZE >> 8];
uint8_t rom_blk_run[ROM_SIZE >> 8];
/* HALCHECK_SEGS_DROP=1: at each frame's end every segment made unreadable and its blocks not kept, as the
 * Amiga's segments are when they may be let go; a block read through rom_ptr makes its segment readable
 * again. A pointer the game keeps across a frame and reads through without rom_ptr stops the run there */
static struct seg { uint8_t *at; uint32_t a, b; size_t room; } seg[ROM_SEGS];
static uint8_t blk_seg[ROM_SIZE >> 8];
static int nseg, seg_drop;
static void seg_map(int i)
{
    struct seg *q = &seg[i];
    mprotect((void *)((uintptr_t)q->at & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1)), q->room, PROT_READ);
    for (uint32_t k = q->a; k < q->b; k += 256) {
        if (blk_seg[k >> 8] != i) continue;
        rom_blk[k >> 8] = q->at + (k - q->a);
        uint32_t run = (q->b - k) / 256 - 1;
        rom_blk_run[k >> 8] = (uint8_t)(run > 255 ? 255 : run);
    }
}
const uint8_t *rom_blk_in(uint32_t blk)
{
    if (!seg_drop) { fprintf(stderr, "halcheck: block $%05X not kept\n", blk << 8); abort(); }
    seg_map(blk_seg[blk]);
    return rom_blk[blk];
}
static void segs_drop(void)
{
    if (!seg_drop) return;
    for (int i = 0; i < nseg; i++) mprotect((void *)((uintptr_t)seg[i].at & ~(uintptr_t)(sysconf(_SC_PAGESIZE) - 1)), seg[i].room, PROT_NONE);
    memset(rom_blk, 0, sizeof rom_blk);
}
static void segs_make(const uint8_t *rom, int left)
{
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    int lo = ROM_SEGS, hi = -1;                           /* (HALCHECK_SEGS_JOIN=lo-hi: those cuts left out, to find a wrong one) */
    if (getenv("HALCHECK_SEGS_JOIN")) sscanf(getenv("HALCHECK_SEGS_JOIN"), "%d-%d", &lo, &hi);
    for (int i = 0, j; i < ROM_SEGS; i = j) {
        for (j = i + 1; j < ROM_SEGS && j >= lo && j <= hi; j++) { }
        uint32_t a = rom_seg_at[i] & ~255u, b = (rom_seg_at[j] + 255u) & ~255u, n = b - a;
        size_t room = (n + pg - 1) / pg * pg;
        uint8_t *m = mmap(0, room + 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) { perror("mmap"); exit(2); }
        uint8_t *at = left ? m + pg : m + pg + room - n;
        memcpy(at, rom + a, n);
        mprotect(m, pg, PROT_NONE);
        mprotect(m + pg + room, pg, PROT_NONE);
        seg[nseg] = (struct seg){ at, a, b, room };
        for (uint32_t k = a; k < b; k += 256) blk_seg[k >> 8] = (uint8_t)nseg;   /* (a block cut through belongs to the later segment) */
        nseg++;
    }
    for (int i = 0; i < nseg; i++) seg_map(i);
    seg_drop = getenv("HALCHECK_SEGS_DROP") != NULL;
    printf("halcheck: the cartridge in %d segments, guarded on the %s%s\n", nseg, left ? "left" : "right", seg_drop ? ", let go at each frame" : "");
}
#endif

#define FNV0 0xCBF29CE484222325ull
static uint64_t fnv(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

/* this side's copy of VRAM, inside the host renderer's state so that it can draw the reference
 * picture from it (ext/pulseman's render.c; a host tool only, never part of the Amiga build). A byte
 * of a sprite's first four also goes into the renderer's sprite cache, as its own VDP does it */
static mdrt_vdp refv;
#define vram refv.s.vram
static int bg_budget;                                     /* (HALCHECK_SKIP: the background work a pass not drawn may do) */
static int bg_more(void) { return bg_budget-- > 0; }
static unsigned long st_cell_bytes, st_tile_bytes, st_sat_bytes, st_hs_bytes;   /* this pass's VRAM bytes by what they are (HALCHECK_STATS) */
/* HALCHECK_VTRACE=FROM,TO (a build with HAL_TRACE): over those frames, VRAM's bytes by the game's call
 * site that set the address (hal_core.c: vdp_ctrl, vdp_ctrl16), by DMA or the data port, and by table;
 * how many of them were the same as VRAM held already. Printed at the end, the call sites as addresses
 * in the halcheck binary (addr2line -f -e build/amiga-tools/halcheck) */
static long vt_frame, vt_from = -1, vt_to = -1;
static int vt_block;                                      /* (in plat_vram_block: a DMA from the cartridge, as the Amiga takes it; the rest word by word) */
#ifdef HAL_TRACE
extern const void *hal_trace_caller, *hal_trace_up[2];
extern int hal_trace_dma;
static struct vt { const void *who, *up[2]; int dma, kind, blk; unsigned long bytes, same; } vt[512];
static int nvt;
static void vtrace(int kind, int same)
{
    if (vt_frame < vt_from || vt_frame > vt_to) return;
    int i;
    for (i = 0; i < nvt; i++) if (vt[i].who == hal_trace_caller && vt[i].blk == vt_block && vt[i].up[0] == hal_trace_up[0] && vt[i].up[1] == hal_trace_up[1] && vt[i].dma == hal_trace_dma && vt[i].kind == kind) break;
    if (i == nvt) { if (nvt == 512) return; vt[nvt].blk = vt_block; vt[nvt].who = hal_trace_caller; vt[nvt].up[0] = hal_trace_up[0]; vt[nvt].up[1] = hal_trace_up[1]; vt[nvt].dma = hal_trace_dma; vt[nvt].kind = kind; nvt++; }
    vt[i].bytes++;
    vt[i].same += (unsigned long)same;
}
static int vt_cmp(const void *x, const void *y) { const struct vt *p = x, *q = y; return p->bytes < q->bytes ? 1 : p->bytes > q->bytes ? -1 : 0; }
static void vtrace_print(void)
{
    if (vt_from < 0) return;
    static const char *names[6] = { "sprite table", "h-scroll", "plane A", "plane B", "window", "tiles" };
    long frames = vt_to - vt_from + 1;
    qsort(vt, (size_t)nvt, sizeof vt[0], vt_cmp);
    fprintf(stderr, "VTRACE frames %ld-%ld: bytes a frame, the same as before a frame, by call site\n", vt_from, vt_to);
    for (int i = 0; i < nvt; i++)
        fprintf(stderr, "VTRACE %p %p %p %s %-12s %8.1f %8.1f\n", vt[i].who, vt[i].up[0], vt[i].up[1], vt[i].dma ? (vt[i].blk ? "DMA-rom" : "DMA-ram") : "port", names[vt[i].kind], (double)vt[i].bytes / frames, (double)vt[i].same / frames);
}
#else
static void vtrace(int kind, int same) { (void)kind; (void)same; }
static void vtrace_print(void) {}
#endif
static void vput(uint16_t a, uint8_t b)
{
    {                                                     /* which table the byte is in, by the layout registers now */
        int h40x = core.reg[12] & 0x81;
        uint32_t ta = (uint32_t)(core.reg[2] & 0x38) << 10, tb = (uint32_t)(core.reg[4] & 7) << 13;
        uint32_t tw = h40x ? (uint32_t)(core.reg[3] & 0x3C) << 10 : (uint32_t)(core.reg[3] & 0x3E) << 10;
        uint32_t hs = (uint32_t)(core.reg[13] & 0x3F) << 10, sb = h40x ? (uint32_t)(core.reg[5] & 0x7E) << 9 : (uint32_t)(core.reg[5] & 0x7F) << 9;
        static const int cells[4] = { 32, 64, 32, 128 };
        uint32_t plane = (uint32_t)(cells[core.reg[16] & 3] * cells[(core.reg[16] >> 4) & 3] * 2);
        int kind;
        if (a >= sb && a < sb + (h40x ? 0x280u : 0x200u)) { st_sat_bytes++; kind = 0; }
        else if (a >= hs && a < hs + 0x380) { st_hs_bytes++; kind = 1; }
        else if (a >= ta && a < ta + plane) { st_cell_bytes++; kind = 2; }
        else if (a >= tb && a < tb + plane) { st_cell_bytes++; kind = 3; }
        else if (a >= tw && a < tw + 0x1000) { st_cell_bytes++; kind = 4; }
        else { st_tile_bytes++; kind = 5; }
        vtrace(kind, vram[a] == b);
    }
    vram[a] = b;
    int h40 = core.reg[12] & 0x81;
    uint32_t base = h40 ? (uint32_t)(core.reg[5] & 0x7E) << 9 : (uint32_t)(core.reg[5] & 0x7F) << 9, off = (uint32_t)a - base;
    if (a >= base && off < (h40 ? 0x280u : 0x200u) && (off & 7) < 4) refv.sat[off] = b;
}
static unsigned long n_words, n_block_words, n_bytes, n_fill, n_cram, frame_vwords;   /* this frame's requests (HALCHECK_FRAMES) */
/* each request goes into the display intent hash (intent.h: the Amiga's reference, -i) and, for the
 * golden check, into this side's copy of VRAM */
void plat_vram_byte(uint16_t a, uint8_t b) { intent_byte(a, b); disp_vram_byte(a, b); vput(a, b); n_bytes++; }
uint8_t plat_vram_read(uint16_t a) { return vram[a]; }
void plat_sprite_art(const uint32_t *tiles, const uint16_t *tw) { disp_sprite_art(tiles, tw); }
void plat_vram_block(uint16_t a, const uint8_t *src, uint32_t words, uint32_t from) { intent_block(a, src, words); disp_vram_block(a, src, words, from); vt_block = from != ~0u; for (uint32_t k = 0; k < 2 * words; k++) vput((uint16_t)(a + k), src[k]); vt_block = 0; n_block_words += words; }
void plat_vram_word(uint16_t a, uint16_t w) { intent_word(a, w); disp_vram_word(a, w); vput(a, (uint8_t)(w >> 8)); vput((uint16_t)(a + 1), (uint8_t)w); n_words++; }
void plat_vram_long(uint16_t a, uint32_t v) { intent_long(a, v); disp_vram_long(a, v); for (int k = 0; k < 4; k++) vput((uint16_t)(a + k), (uint8_t)(v >> (24 - 8 * k))); n_words += 2; }
void plat_vram_fill(uint16_t a, uint8_t b, uint32_t n, uint8_t step) { intent_fill(a, b, n, step); disp_vram_fill(a, b, n, step); n_fill += n; while (n--) { vput(a ^ 1, b); a = (uint16_t)(a + step); } }
void plat_vram_copy(uint16_t a, uint16_t src, uint32_t n, uint8_t step)
{
    intent_copy(a, src, n, step);
    disp_vram_copy(a, src, n, step);
    while (n--) { vput(a ^ 1, vram[src ^ 1]); src++; a = (uint16_t)(a + step); }
}
void plat_cram(int i, uint16_t c) { intent_cram(i, c); disp_cram(i, c); n_cram++; }
void plat_vsram(int i, uint16_t v) { intent_vsram(i, v); disp_vsram(i, v); }
static int lit_before;                                 /* palette entries not black when this frame began */
static int saw_blank;                                  /* this frame: the display was switched off at some point */
void plat_reg(int r, uint8_t v) { intent_reg(r, v); disp_reg(r, v); if (r == 1 && !(v & 0x40)) saw_blank = 1; }
/* HALCHECK_VOICES: how many voices the game's sound wants at once (FM keys on, the PSG's audible
 * channels, PCM), a histogram by pass, for sharing Paula's four channels (native_plan.md N4) */
static int vo_fm[7], vo_psg_att[4] = { 15, 15, 15, 15 }, vo_psg_latch, vo_pcm, vo_on;
static long vo_hist[16][16];                              /* [FM keys on][FM + PSG + PCM] */
void plat_sound_command(const uint8_t *z)
{
    sndcmd_command(z);
    for (int e = 0; e < 7; e++) { if (z[0x02] >> e & 1) vo_fm[e] = 0; if (z[0x03] >> e & 1) vo_fm[e] = 1; }
    if (z[0x03] & 0x40) vo_pcm = 0;
}
void plat_sound_reset(int running) { sndcmd_reset(running); if (!running) vo_pcm = 0; }
void plat_sound_restart(const uint8_t *z) { sndcmd_restart(z); vo_pcm = 1; }
void plat_psg(uint8_t v)
{
    sndcmd_psg(v);
    if (v & 0x80) { vo_psg_latch = (v >> 4) & 7; if (vo_psg_latch & 1) vo_psg_att[vo_psg_latch >> 1] = v & 15; }
}
static void voices_pass(void)
{
    if (!vo_on) return;
    int f = 0, p = 0;
    for (int e = 0; e < 7; e++) f += vo_fm[e];
    for (int c = 0; c < 4; c++) p += vo_psg_att[c] < 15;
    if (vo_pcm && core.z80[0x8E] == 0) vo_pcm = 0;
    vo_hist[f][f + p + vo_pcm]++;
}
static void voices_print(void)
{
    long tot = 0, over = 0, all[16] = { 0 };
    for (int f = 0; f < 16; f++) for (int t = 0; t < 16; t++) { tot += vo_hist[f][t]; all[t] += vo_hist[f][t]; if (t > 4) over += vo_hist[f][t]; }
    printf("voices: passes %ld; by voices wanted (FM + PSG + PCM):", tot);
    for (int t = 0; t < 16; t++) if (all[t]) printf(" %d:%ld", t, all[t]);
    printf("; FM keys on:");
    for (int f = 0; f < 16; f++) { long n = 0; for (int t = 0; t < 16; t++) n += vo_hist[f][t]; if (n) printf(" %d:%ld", f, n); }
    printf("; more than 4: %ld (%.1f%%)\n", over, tot ? 100.0 * over / tot : 0.0);
}

/* the script: "FRAME:BUTTON+BUTTON,..." held from that frame (native/main.c read_script) */
static struct { long frame; uint16_t b; } *script;
static size_t script_len;
static int load_script(const char *path)
{
    static const struct { const char *n; uint16_t bit; } names[] = {
        { "UP", 1 }, { "DOWN", 2 }, { "LEFT", 4 }, { "RIGHT", 8 }, { "B", 0x10 }, { "C", 0x20 }, { "A", 0x40 }, { "START", 0x80 },
    };
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    static char line[1 << 20];
    size_t cap = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        for (char *it = strtok(line, ",\r\n"); it; it = strtok(NULL, ",\r\n")) {
            char *colon = strchr(it, ':');
            if (!colon) continue;
            if (script_len == cap) script = realloc(script, (cap = cap ? 2 * cap : 256) * sizeof *script);
            script[script_len].frame = atol(it);
            uint16_t b = 0;
            for (char *nm = colon + 1; *nm;) {
                size_t n = strcspn(nm, "+"), i = 0;
                while (i < 8 && (strlen(names[i].n) != n || strncmp(names[i].n, nm, n))) i++;
                if (i == 8) { fprintf(stderr, "%s: button %.*s is not a 3-button pad's\n", path, (int)n, nm); return 0; }
                b |= names[i].bit;
                nm += n + (nm[n] == '+');
            }
            script[script_len++].b = b;
        }
    }
    fclose(f);
    return 1;
}
uint16_t plat_buttons(int pad, long h)
{
    if (pad != 0) return 0;
    uint16_t b = 0;
    for (size_t i = 0; i < script_len; i++) if (script[i].frame <= h) b = script[i].b;
    return b;
}

/* The picture amiga/host/disp_core.c's lists describe, drawn here on the host only, to check that
 * they hold everything the picture needs: the same rules as the host build's renderer (layers,
 * priority, the window, the sprite limits), but read from the tile cache in planar form, the cell
 * maps, the latched sprite entries, and the palette and scroll as the backend keeps them. */
static int dpix(unsigned e, int x, int y)                /* cell entry e: its tile's colour at x, y (flips applied) */
{
    if (e & 0x0800) x = 7 - x;
    if (e & 0x1000) y = 7 - y;
    uint32_t row = disp.tile[e & 0x7FF][y];
    int c = 0;
    for (int k = 0; k < 4; k++) c |= (int)((row >> (24 - 8 * k + 7 - x)) & 1) << k;
    return c;
}
struct dlayer { uint8_t col[320], pri[320]; };
static void dplane(int line, int k, int hscroll, int bug_x, struct dlayer *o)
{
    int w = disp.plane_w, h = disp.plane_h, width = disp.width, fine = hscroll & 15;
    int left = width == 320 ? (disp.vs[38] & disp.vs[39]) : 0;
    for (int x = 0; x < width; x++) {
        int vs = disp.vs[k];
        if (disp.reg[11] & 4) vs = x < fine ? left : disp.vs[(((x - fine) >> 4) * 2 + k) % 40];
        int py = (line + vs) & (h * 8 - 1);
        int px = (x - hscroll + (bug_x && x >= bug_x && x < bug_x + fine ? 16 : 0)) & (w * 8 - 1);
        unsigned e = disp.cell[k][(py >> 3) * w + (px >> 3)];
        int c = dpix(e, px & 7, py & 7);
        o->col[x] = (uint8_t)(c ? (((e >> 13) & 3) << 4) | c : 0);
        o->pri[x] = (uint8_t)(e >> 15);
    }
}
static void dsprites(int line, struct dlayer *o)
{
    int width = disp.width, h40 = width == 320, total = h40 ? 80 : 64, per_line = h40 ? 20 : 16, dots = h40 ? 320 : 256;
    memset(o->col, 0, sizeof o->col);
    int link = 0, seen = 0, shown = 0, masked = 0;
    while (seen++ < total) {
        const uint8_t *c = disp.sat + link * 8;
        int y = ((c[0] << 8 | c[1]) & 0x3FF) - 128, sh = (c[2] & 3) + 1, sw = ((c[2] >> 2) & 3) + 1, next = c[3] & 0x7F;
        if (line >= y && line < y + sh * 8) {
            if (++shown > per_line) break;
            uint16_t at = (uint16_t)(disp.sprites + (uint32_t)(link << 3));
            unsigned e = disp_word((uint16_t)(at + 4));
            int rawx = disp_word((uint16_t)(at + 6)) & 0x1FF, x = rawx - 128;
            if (rawx == 0 && shown > 1) masked = 1;
            int row = line - y;
            if (e & 0x1000) row = sh * 8 - 1 - row;
            for (int cx = 0; cx < sw * 8; cx++) {
                if (dots-- <= 0) break;
                int sx = x + cx;
                if (masked || sx < 0 || sx >= width || o->col[sx]) continue;
                int tx = (e & 0x0800) ? sw * 8 - 1 - cx : cx;
                unsigned t = ((e & 0x7FF) + (unsigned)((tx >> 3) * sh + (row >> 3))) & 0x7FF;
                int p = dpix(t, tx & 7, row & 7);
                if (!p) continue;
                o->col[sx] = (uint8_t)((((e >> 13) & 3) << 4) | p);
                o->pri[sx] = (uint8_t)(e >> 15);
            }
            if (masked || dots <= 0) break;
        }
        if (!next || next >= total) break;
        link = next;
    }
}
static void dline(int line, uint16_t *o)
{
    int width = disp.width;
    uint16_t back = disp.pal[disp.reg[7] & 0x3F];
    if (!(disp.reg[1] & 0x40)) { for (int x = 0; x < width; x++) o[x] = back; return; }
    struct dlayer a, b, s;
    int hl = (disp.reg[11] & 3) == 2 ? (line & ~7) : (disp.reg[11] & 3) == 3 ? line : 0;
    int hsa = disp_word((uint16_t)(disp.hscroll + (uint32_t)(hl << 2))) & 0x3FF, hsb = disp_word((uint16_t)(disp.hscroll + (uint32_t)(hl << 2) + 2)) & 0x3FF;
    int w0 = 0, w1 = 0, wy = (disp.reg[18] & 0x1F) * 8;
    if ((disp.reg[18] & 0x80) ? line >= wy : line < wy) w1 = width;
    else {
        int wx = (disp.reg[17] & 0x1F) * 16;
        if (wx > width) wx = width;
        if (disp.reg[17] & 0x80) { w0 = wx; w1 = width; } else w1 = wx;
    }
    dplane(line, 1, hsb, 0, &b);
    dplane(line, 0, hsa, (w0 == 0 && w1 > 0 && w1 < width) ? w1 : 0, &a);
    for (int x = w0; x < w1; x++) {
        unsigned e = disp.cell[2][(line >> 3) * disp.win_w + (x >> 3)];
        int c = dpix(e, x & 7, line & 7);
        a.col[x] = (uint8_t)(c ? (((e >> 13) & 3) << 4) | c : 0);
        a.pri[x] = (uint8_t)(e >> 15);
    }
    dsprites(line, &s);
    for (int x = 0; x < width; x++) {
        uint8_t c = 0;
        if (s.col[x] && s.pri[x]) c = s.col[x];
        else if (a.col[x] && a.pri[x]) c = a.col[x];
        else if (b.col[x] && b.pri[x]) c = b.col[x];
        else if (s.col[x]) c = s.col[x];
        else if (a.col[x]) c = a.col[x];
        else if (b.col[x]) c = b.col[x];
        if (x < 8 && (disp.reg[0] & 0x20)) c = 0;
        o[x] = c ? disp.pal[c] : back;
    }
}

static FILE *golden, *out, *intent_out, *stats, *planes_out, *audio_out;

/* HALCHECK_STATS=FILE: a line a frame of what the picture is made of, for the display backend's
 * design (amiga/tools/dispstats.py reads it): the mode, each plane's visible cells that are not
 * empty, their palette lines and priority, the sprites on screen, the scroll, and the pass's VRAM
 * bytes by kind */
static int tile_blank(unsigned t)
{
    const uint8_t *p = vram + ((t & 0x7FF) << 5);
    for (int i = 0; i < 32; i++) if (p[i]) return 0;
    return 1;
}
static unsigned vw(uint32_t a) { a &= 0xFFFE; return (unsigned)(vram[a] << 8 | vram[a + 1]); }
static void frame_stats(long frame)
{
    static const int cells[4] = { 32, 64, 32, 128 };
    int h40 = core.reg[12] & 0x81, width = h40 ? 320 : 256;
    int pw = cells[core.reg[16] & 3], ph = cells[(core.reg[16] >> 4) & 3];
    uint32_t tab[2] = { (uint32_t)(core.reg[2] & 0x38) << 10, (uint32_t)(core.reg[4] & 7) << 13 };
    uint32_t hs = (uint32_t)(core.reg[13] & 0x3F) << 10;
    int n[2] = { 0, 0 }, pal[2] = { 0, 0 }, pri[2] = { 0, 0 }, hsv[2], vsv[2];
    for (int k = 0; k < 2; k++) {
        hsv[k] = (int)(vw(hs + 2 * (uint32_t)k) & 0x3FF);
        vsv[k] = core.vsram[k];
        for (int cy = 0; cy <= 28; cy++)
            for (int cx = 0; cx <= width / 8; cx++) {
                int py = ((cy * 8 + vsv[k]) & (ph * 8 - 1)) >> 3, px = ((cx * 8 - hsv[k]) & (pw * 8 - 1)) >> 3;
                unsigned e = vw(tab[k] + (uint32_t)((py * pw + px) << 1));
                if (tile_blank(e)) continue;
                n[k]++;
                pal[k] |= 1 << ((e >> 13) & 3);
                pri[k] += e >> 15;
            }
    }
    /* the window: its rows or columns (R17, R18) */
    int wy = (core.reg[18] & 0x1F), wx = (core.reg[17] & 0x1F);
    int wrows = (core.reg[18] & 0x80) ? 28 - (wy < 28 ? wy : 28) : (wy < 28 ? wy : 28), wcols = (core.reg[17] & 0x80) ? width / 16 - wx : wx;
    /* the sprites, in link order */
    uint32_t sb = h40 ? (uint32_t)(core.reg[5] & 0x7E) << 9 : (uint32_t)(core.reg[5] & 0x7F) << 9;
    int total = h40 ? 80 : 64, link = 0, seen = 0, sn = 0, sarea = 0, spal = 0, spri = 0, sbig = 0;
    static int perline[240];
    memset(perline, 0, sizeof perline);
    while (seen++ < total) {
        uint32_t e = sb + (uint32_t)(link << 3);
        int y = (int)(vw(e) & 0x3FF) - 128, sh = (vram[e + 2] & 3) + 1, sw = ((vram[e + 2] >> 2) & 3) + 1, next = vram[e + 3] & 0x7F;
        unsigned t = vw(e + 4);
        int x = (int)(vw(e + 6) & 0x1FF) - 128;
        if (y < 224 && y + sh * 8 > 0 && x < width && x + sw * 8 > 0) {
            sn++;
            sarea += sw * sh * 64;
            spal |= 1 << ((t >> 13) & 3);
            spri += (int)(t >> 15);
            for (int l = y < 0 ? 0 : y; l < y + sh * 8 && l < 224; l++) if (++perline[l] > sbig) sbig = perline[l];
        }
        if (!next || next >= total) break;
        link = next;
    }
    int lit = 0;
    for (int i = 0; i < 64; i++) lit += core.cram[i] != 0;
    fprintf(stats, "%ld,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%lu,%lu,%lu,%lu,%06X\n", frame, width, core.reg[1] & 0x40 ? 1 : 0, lit,
            core.reg[11] & 7, pw, ph, n[0], pal[0], pri[0], n[1], pal[1], pri[1], wrows, wcols, sn, sarea, sbig, spal, spri,
            hsv[0], vsv[0], hsv[1], vsv[1], st_cell_bytes, st_tile_bytes, st_sat_bytes, st_hs_bytes, (unsigned)g.VBint);
}
static long frames_wanted, checked, bad_ram, bad_vdp, first_bad = -1, intent_passes, bad_pic, first_bad_pic, bad_disp, first_bad_disp, bad_draw, first_bad_draw, n_obj;
static jmp_buf done;
static int skipped;
void plat_frame_done(long frame)
{
    voices_pass();
    vt_frame = frame + 1;
#ifdef ROM_SEGMENTED
    segs_drop();                                          /* (HALCHECK_SEGS_DROP: the segments let go at each frame) */
#endif
    static uint8_t ram[RAM_SIZE];
    const char *want = getenv("HALCHECK_FRAMES");         /* "406,431,...": what those frames asked of the VDP */
    if (want) {
        char key[24];
        snprintf(key, sizeof key, ",%ld,", frame);
        static char list[4096];
        if (!list[0]) snprintf(list, sizeof list, ",%s,", want);
        if (strstr(list, key)) {
            int lit = 0;
            for (int i = 0; i < 64; i++) lit += core.cram[i] != 0;
            printf("(%d lit at its start) ", lit_before);
            printf("frame %ld: %lu words by the data port, %lu words by DMA blocks, %lu bytes, %lu fill bytes, %lu palette writes, VBint $%06X; display %s%s, %d colours lit\n",
                   frame, n_words, n_block_words, n_bytes, n_fill, n_cram, (unsigned)g.VBint,
                   core.reg[1] & 0x40 ? "on" : "off", saw_blank ? " (switched off in this pass)" : "", lit);
        }
    }
    lit_before = 0;
    for (int i = 0; i < 64; i++) lit_before += core.cram[i] != 0;
    frame_vwords = n_words + n_block_words;
    n_words = n_block_words = n_bytes = n_fill = n_cram = 0;
    saw_blank = !(core.reg[1] & 0x40);
    ram_pack(ram);
    uint64_t hr = fnv(FNV0, ram, sizeof ram);
    uint64_t hv = fnv(fnv(fnv(fnv(FNV0, core.reg, 24), vram, sizeof vram), core.cram, sizeof core.cram), core.vsram, sizeof core.vsram);
    /* the picture the host build shows for this frame: its renderer on this side's VDP state */
    static uint16_t pic[240 * 320];
    memcpy(refv.s.reg, core.reg, 24);
    memcpy(refv.s.cram, core.cram, sizeof refv.s.cram);
    memcpy(refv.s.vsram, core.vsram, sizeof refv.s.vsram);
    mdrt_vdp_render(&refv, pic, 320);
    uint64_t hp = FNV0;
    for (int y = 0; y < mdrt_vdp_height(&refv); y++) hp = fnv(hp, pic + y * 320, (size_t)mdrt_vdp_width(&refv) * 2);
    uint64_t hd = FNV0;                                   /* and the picture disp_core's lists describe */
    for (int y = 0; y < 224; y++) { dline(y, pic); hd = fnv(hd, pic, (size_t)disp.width * 2); }
    /* and the six bitplanes the drawing side keeps up to date, turned back into colours (with the
     * display switched off the Amiga shows no bitplanes: the backdrop) */
    static int was_obj;
    int objmode = !getenv("HALCHECK_NO_OBJ") && obj_scene();
    /* HALCHECK_SKIP=N: about N-1 passes in N not drawn, at random (D-18's undrawn passes); the passes
     * drawn must still be right */
    static uint32_t lcg = 12345;
    lcg = lcg * 1103515245u + 12345u;
    skipped = getenv("HALCHECK_SKIP") && (lcg >> 16) % (uint32_t)atoi(getenv("HALCHECK_SKIP")) != 0;
    /* (as verify.c's SKIP: a pass whose picture waits on much is not drawn, and a pass not drawn does
     * some of the next picture's work, here a random amount of it) */
    static int undrawn;
    if (!skipped && getenv("HALCHECK_SKIP") && objmode && obj_pending() > 96) skipped = 1;
    if (!skipped && getenv("HALCHECK_SKIP") && !objmode && undrawn < 60 && draw_pending() > 48) skipped = 1;
    undrawn = skipped ? undrawn + 1 : 0;
    if (objmode && getenv("HALCHECK_PENDLOG")) {           /* (each pass's rink cells and plane A cells waiting on the screen, before it is drawn) */
        static FILE *pf;
        if (!pf) pf = fopen(getenv("HALCHECK_PENDLOG"), "w");
        { int pn = obj_pending(); fprintf(pf, "%ld %d %u %d %d\n", frame, pn, obj.pend_rink, disp.layout_dirty, (int)disp.layout_regs); }
    }
    if (skipped) {
        bg_budget = (int)((lcg >> 8) % 24u);
        if (objmode && (was_obj || obj_rebuild_waits())) {
            obj_background(bg_more);
        }
        else if (!objmode) {
            if (was_obj) { obj_leave(); draw_invalidate(); was_obj = 0; }
            draw_background(bg_more);
        }
    }
    else if (objmode) { obj_update(); was_obj = 1; n_obj++; }
    else {
        if (was_obj) { obj_leave(); draw_invalidate(); was_obj = 0; }
        draw_update();
    }
    if (objmode && getenv("HALCHECK_DIFF") && atol(getenv("HALCHECK_DIFF")) == frame) {   /* (debugging: where the scene differs from the composer) */
        static uint8_t ln[320];
        int shown = 0;
        for (int y = 0; y < 224 && shown < 12; y++) {
            disp_compose_line(y, ln);
            for (int x = 0; x < 256 && shown < 12; x++)
                if (ln[x] != obj_pixel(x, y)) { printf("diff frame %ld at %d,%d: want %d, got %d (px0 %d py0 %d)\n", frame, x, y, ln[x], obj_pixel(x, y), obj.px0, obj.py0); shown++; }
        }
    }
    if (getenv("HALCHECK_LAYERDUMP") && atol(getenv("HALCHECK_LAYERDUMP")) == frame) {   /* (a frame's layers, line by line: A opaque, A high, B opaque, B high, A's and B's scroll) */
        static uint8_t pa[320], pb[320];
        for (int y = 0; y < 224; y++) {
            disp_layers_line(y, pa, pb);
            int ao = 0, ah = 0, bo = 0, bh = 0;
            for (int x = 0; x < disp.width; x++) { ao += (pa[x] & 63) != 0; ah += (pa[x] & 64) != 0; bo += (pb[x] & 63) != 0; bh += (pb[x] & 64) != 0; }
            printf("L %d %d %d %d %d %d %d\n", y, ao, ah, bo, bh, disp_hscroll(y, 0), disp_hscroll(y, 1));
        }
    }
    if (getenv("HALCHECK_LAYERS")) {                      /* HALCHECK_LAYERS=FILE: each frame's colours of plane A (and window) and of plane B, and how they meet */
        static FILE *lf;
        if (!lf) lf = fopen(getenv("HALCHECK_LAYERS"), "w");
        static uint8_t pa[320], pb[320];
        uint64_t ua = 0, ub = 0;
        long a_px = 0, b_under_a_lo = 0, b_hi_over_a = 0;
        for (int y = 0; y < 224; y++) {
            disp_layers_line(y, pa, pb);
            for (int x = 0; x < disp.width; x++) {
                if (pa[x] & 63) { ua |= 1ull << (pa[x] & 63); a_px++; if (!(pa[x] & 64) && (pb[x] & 63) && (pb[x] & 64)) b_hi_over_a++; }
                if (pb[x] & 63) ub |= 1ull << (pb[x] & 63);
                if ((pa[x] & 63) && (pb[x] & 63)) b_under_a_lo++;
            }
        }
        fprintf(lf, "%ld %d A %d B %d apx %ld both %ld bhi %ld %06X\n", frame, disp.width, __builtin_popcountll(ua), __builtin_popcountll(ub), a_px, b_under_a_lo, b_hi_over_a, (unsigned)g.VBint);
    }
    {                                                     /* HALCHECK_DRAWLOG=FILE: each frame's drawing (for finding what costs) */
        static FILE *dl;
        static uint32_t lc, lf, lw[26];
        if (!dl && getenv("HALCHECK_DRAWLOG")) dl = fopen(getenv("HALCHECK_DRAWLOG"), "w");
        if (dl) {
            static uint32_t lb;
            static uint32_t lsb, lbc;
            fprintf(dl, "%ld %s %d %u %u b%u v%lu s%u n%u", frame, objmode ? "obj" : "draw", disp.width, draw.cells_drawn - lc, draw.full_updates - lf, blit_words - lb,
                    frame_vwords, obj.sprite_builds - lsb, blit_count - lbc);
            lb = blit_words;
            lsb = obj.sprite_builds;
            lbc = blit_count;
            for (int i = 0; i < 26; i++) if (disp.why[i] != lw[i]) fprintf(dl, " w%d:%u", i, disp.why[i] - lw[i]);
            fprintf(dl, " %06X\n", (unsigned)g.VBint);
            lc = draw.cells_drawn; lf = draw.full_updates;
            memcpy(lw, disp.why, sizeof lw);
        }
    }
    uint64_t hw = FNV0;
    for (int y = 0; y < 224; y++) {
        for (int x = 0; x < disp.width; x++) {
            int c = 0;
            if (objmode) c = obj_pixel(x, y);
            else for (int k = 0; k < 6; k++) c |= ((draw.plane[k][y * DRAW_STRIDE + (x >> 3)] >> (7 - (x & 7))) & 1) << k;
            pic[x] = (c && (disp.reg[1] & 0x40)) ? disp.pal[c] : disp.pal[disp.reg[7] & 0x3F];
        }
        hw = fnv(hw, pic, (size_t)disp.width * 2);
    }
    {                                                     /* HALCHECK_PPM=DIR HALCHECK_FRAMES=...: the reference picture of those frames */
        const char *dir = getenv("HALCHECK_PPM"), *which = getenv("HALCHECK_FRAMES");
        char key[24], list[4096];
        snprintf(key, sizeof key, ",%ld,", frame);
        if (dir && which && snprintf(list, sizeof list, ",%s,", which) > 0 && strstr(list, key)) {
            static const uint8_t lv[8] = { 0, 34, 68, 102, 136, 170, 204, 238 };
            char path[512];
            snprintf(path, sizeof path, "%s/frame-%05ld.ppm", dir, frame);
            FILE *f = fopen(path, "wb");
            if (f) {
                fprintf(f, "P6 %d 224 255\n", disp.width);
                for (int y = 0; y < 224; y++) {
                    dline(y, pic);
                    for (int x = 0; x < disp.width; x++) {
                        uint16_t c = (disp.reg[1] & 0x40) ? pic[x] : disp.pal[disp.reg[7] & 0x3F];
                        uint8_t rgb[3] = { lv[(c >> 1) & 7], lv[(c >> 5) & 7], lv[(c >> 9) & 7] };
                        fwrite(rgb, 1, 3, f);
                    }
                }
                fclose(f);
            }
        }
    }
    if (planes_out) {                                     /* the Amiga's reference for its planes (NHL94VFY <script> SHOW) */
        static uint8_t win[6][DRAW_PLANE_BYTES];
        uint8_t *const wp[6] = { win[0], win[1], win[2], win[3], win[4], win[5] };
        if (objmode) obj_window(wp);
        uint32_t h = planes_hash32(objmode ? wp : draw.plane);
        uint8_t be[4] = { (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h };
        fwrite(be, 1, 4, planes_out);
    }
    if (out) {                                            /* the Amiga's reference: ram_hash32, big-endian */
        uint32_t h = ram_hash32(ram);
        uint8_t be[4] = { (uint8_t)(h >> 24), (uint8_t)(h >> 16), (uint8_t)(h >> 8), (uint8_t)h };
        fwrite(be, 1, 4, out);
    }
    if (stats) frame_stats(frame);
    st_cell_bytes = st_tile_bytes = st_sat_bytes = st_hs_bytes = 0;
    uint32_t ha = sndcmd_take();                          /* this pass's sound commands (sndcmd.h) */
    if (audio_out) {
        uint8_t be[4] = { (uint8_t)(ha >> 24), (uint8_t)(ha >> 16), (uint8_t)(ha >> 8), (uint8_t)ha };
        fwrite(be, 1, 4, audio_out);
    }
    uint32_t hi = intent_take();                          /* this pass's display requests (intent.h) */
    if (intent_out) {
        uint8_t be[4] = { (uint8_t)(hi >> 24), (uint8_t)(hi >> 16), (uint8_t)(hi >> 8), (uint8_t)hi };
        fwrite(be, 1, 4, intent_out);
    }
    if (hi != INTENT_START) intent_passes++;
    char line[256];
    unsigned long long gr, gv, gz, gp;
    if (golden && fgets(line, sizeof line, golden) && sscanf(line, "%llx %llx %llx %llx", &gr, &gv, &gz, &gp) == 4) {
        checked++;
        if (gr != hr) { bad_ram++; if (first_bad < 0) first_bad = frame; }
        if (gv != hv) { bad_vdp++; if (first_bad < 0) first_bad = frame; }
        if (gp != hp) { if (!bad_pic) first_bad_pic = frame; bad_pic++; }
        if (gp != hd) { if (!bad_disp) first_bad_disp = frame; bad_disp++; }
        if (gp != hw && !skipped) { if (!bad_draw) first_bad_draw = frame; bad_draw++; }
    }
    if (frame >= frames_wanted) longjmp(done, 1);
}

int main(int argc, char **argv_in)
{
    char **volatile argv = argv_in;
    const char *volatile outpath = NULL, *volatile intentpath = NULL, *volatile planespath = NULL;
    volatile int nargs = argc;
    const char *volatile audiopath = NULL;
    if (getenv("HALCHECK_VTRACE") && sscanf(getenv("HALCHECK_VTRACE"), "%ld,%ld", &vt_from, &vt_to) == 2) atexit(vtrace_print);
    if (getenv("HALCHECK_VOICES")) { vo_on = 1; atexit(voices_print); }
    while (nargs > 2 && (!strcmp(argv[1], "-o") || !strcmp(argv[1], "-i") || !strcmp(argv[1], "-p") || !strcmp(argv[1], "-a"))) {
        if (argv[1][1] == 'o') outpath = argv[2]; else if (argv[1][1] == 'i') intentpath = argv[2];
        else if (argv[1][1] == 'a') audiopath = argv[2]; else planespath = argv[2];
        argv += 2;
        nargs -= 2;
    }
    argc = nargs;
    if (argc < 4) { fprintf(stderr, "usage: halcheck [-o RAM_HASHES] [-i INTENT_HASHES] [-p PLANE_HASHES] ROM GOLDEN FRAMES [SCRIPT]\n"); return 2; }
    if (!rom_load(argv[1])) { fprintf(stderr, "cannot load %s\n", argv[1]); return 2; }
    if (getenv("HALCHECK_PACK")) {                        /* (the run played from an asset pack made of the ROM: the pages it leaves out blank) */
        static uint8_t *packrom;
        uint8_t *buf = malloc(pack_bound());
        packrom = malloc(ROM_SIZE);
        if (!buf || !packrom) return 2;
        size_t n = !strcmp(getenv("HALCHECK_PACK"), "data") ? pack_make_data(rom_cart, buf) : pack_make(rom_cart, buf);   /* (data: the one-disk build's, INFO and DATA only) */
        const char *err = pack_load(buf, n, packrom, 0);
        if (err) { fprintf(stderr, "pack: %s\n", err); return 2; }
        printf("halcheck: played from an asset pack of %lu bytes\n", (unsigned long)n);
        rom_cart = packrom;
        pack_tile_chunk = pack_tiles(buf, n, &pack_tile_len);   /* (buf kept: the tile cache's blocks made ahead) */
    }
#ifdef ROM_SEGMENTED
    segs_make(rom_cart, getenv("HALCHECK_SEGS") && !strcmp(getenv("HALCHECK_SEGS"), "left"));
#endif
    golden = fopen(argv[2], "r");
    frames_wanted = atol(argv[3]);
    if (argc > 4 && !load_script(argv[4])) return 2;
    if (outpath) out = fopen(outpath, "wb");
    if (intentpath) intent_out = fopen(intentpath, "wb");
    if (planespath) planes_out = fopen(planespath, "wb");
    if (audiopath) audio_out = fopen(audiopath, "wb");
    if (getenv("HALCHECK_STATS")) stats = fopen(getenv("HALCHECK_STATS"), "w");
    memcpy(rules, rule_classic, sizeof rules);            /* (the vanilla game: native/vanilla/stubs.c) */
    rom_art = NULL;
    rom_limit = ROM_SIZE;
    rosters_retail();
    core_power_on(0);
    disp_reset();
    disp_cartridge(rom_ptr(0), ROM_SIZE);                  /* (I-9: its tiles converted once) */
    if (pack_tile_chunk) pack_tiles_each(pack_tile_chunk, pack_tile_len, disp_tile_block);
    static uint8_t planes[6][DRAW_PLANE_BYTES];
    uint8_t *const pp[6] = { planes[0], planes[1], planes[2], planes[3], planes[4], planes[5] };
    draw_reset(pp);
    static uint8_t planes2[6][DRAW_PLANE_BYTES];          /* (HALCHECK_SKIP: whole composed pictures drawn ahead, as verify.c with Fast RAM) */
    uint8_t *const pp2[6] = { planes2[0], planes2[1], planes2[2], planes2[3], planes2[4], planes2[5] };
    if (getenv("HALCHECK_SKIP")) draw_set_back(pp2);
    static uint8_t objchip[OBJ_CHIP_BYTES];
    if (getenv("HALCHECK_SLOTS"))                         /* (fewer sprite image slots, as a machine without Fast RAM has: the same pictures) */
        obj_reset_parts(objchip, objchip + OBJ_BUF_BYTES, objchip + OBJ_BUF_BYTES + OBJ_A_BYTES, atoi(getenv("HALCHECK_SLOTS")));
    else obj_reset(objchip);
    if (!setjmp(done)) run68k(Start);
    if (out) fclose(out);
    if (intent_out) fclose(intent_out);
    if (planes_out) fclose(planes_out);
    if (audio_out) fclose(audio_out);
    if (stats) fclose(stats);
    if (getenv("HALCHECK_TILEMAP")) {                     /* (the cartridge tile cache's blocks this run made, for amiga/tools/mkpages.py) */
        FILE *tm = fopen(getenv("HALCHECK_TILEMAP"), "a");
        for (unsigned b = 0; tm && b < 0x100000 / 32 / 256 + 1; b++) if (disp_tile_phase(b) >= 0) fprintf(tm, "%u %d\n", b, disp_tile_phase(b));
        if (tm) fclose(tm);
    }
    printf("halcheck %s: %ld frames checked, RAM differs in %ld, VDP in %ld; %ld passes with display requests", argv[2], checked, bad_ram, bad_vdp, intent_passes);
    if (first_bad >= 0) printf(", first at frame %ld", first_bad);
    printf("; picture differs in %ld", bad_pic);
    if (bad_pic) printf(", first at frame %ld", first_bad_pic);
    printf("; the backend's lists give another picture in %ld", bad_disp);
    if (bad_disp) printf(", first at frame %ld", first_bad_disp);
    printf("; the drawn bitplanes differ in %ld", bad_draw);
    if (bad_draw) printf(", first at frame %ld", first_bad_draw);
    printf(" (%ld passes by the scrolled scene: %u rebuilds (%u made ahead), %u lines by the CPU", n_obj, obj.rebuilds, obj.pre_used, obj.cpu_lines);
    if (n_obj) printf("; a pass: %.0f blits, %.0f words blitted, %.1f rink cells, %.1f sprite images built, %.1f plane A cells", (double)blit_count / n_obj, (double)blit_words / n_obj,
                      (double)obj.rink_cells / n_obj, (double)obj.sprite_builds / n_obj, (double)obj.a_cells / n_obj);
    if (n_obj) printf("; words: restore %.0f, recut %.0f, plane A %.0f, sprites %.0f", (double)obj.w_restore / n_obj, (double)obj.w_recut / n_obj, (double)obj.w_a / n_obj, (double)obj.w_sprite / n_obj);
    printf(")");
    printf(" (%u screen cells drawn in %u updates, %u of them whole screens, %u drawn ahead; line bytes %u planar (%u by the wide path), %u a pixel at a time; %u tiles from the cartridge's converted cache)", draw.cells_drawn, draw.updates, draw.full_updates, draw.ahead, draw.bytes_fast, draw.bytes_wide, draw.bytes_slow, disp.tiles_cached);
    if (getenv("HALCHECK_WHY")) for (int i = 0; i < 26; i++) if (disp.why[i]) printf(" why[%d]=%u", i, disp.why[i]);
    printf(" (DMAs %u, fills %u, VRAM copies %u, VRAM reads %u, sound commands %u, restarts %u, other $96 %u)\n",
           core.dmas, core.fills, core.copies, core.vram_reads, core.commands, core.restarts, core.odd_targets);
    return checked && !bad_ram && !bad_vdp && !bad_pic && !bad_disp && !bad_draw ? 0 : 1;
}
