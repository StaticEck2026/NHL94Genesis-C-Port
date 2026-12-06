/* NHL94VFY, phase P5 (amiga/STATUS.md): the game's own C on the A1200, with no display or sound
 * yet, played over the repository's input scripts. After every pass the work RAM hash
 * (amiga/host/hash.h) is checked against the reference (amiga/tools/halcheck's, from the host
 * build's golden runs), and the pass's time is measured with the E clock: gate A-LOGIC and the
 * feasibility measurement of PROMPT.md 6.5.
 *
 * It runs under the OS (Forbid while a script plays, so other tasks do not skew the times) and
 * reads everything first: the user's ROM (one file, or two halves on two disks named NHL94ROMA:
 * and NHL94ROMB:), each script, each reference. Between scripts the game is powered on again by
 * restoring the program's data and clearing its BSS, as a fresh load would. Results go to the
 * Shell, to the serial port (exec RawPutChar, 9600 baud) as it runs, and to NHL94VFY.log.
 * Left mouse button: stop the current script. */
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include "amiga.h"
#include "libc_amiga.h"
#include "version.h"
#include "game.h"
#include "mem.h"
#include "rom.h"
#include "rules.h"
#include "rosters.h"
#include "hal_core.h"
#include "hash.h"
#include "intent.h"
#include "sndcmd.h"
#include "sound.h"
#include "audio.h"
#include "prof.h"
#include "disp_core.h"
#include "disp_draw.h"
#include "disp_obj.h"
#include "blit.h"
#include "pack.h"
#include "screen.h"
#include "input.h"
#include "pace.h"
#include "hostmenu.h"
#include "inflate.h"
#include "romseg_gen.h"
#include "symbols_gen.h"
#include "sndq.h"
#include "mix.h"

const char nhl94vfy_vertag[] __attribute__((used)) = "\0$VER: NHL94VFY " NHL94AGA_VERSION " (" NHL94AGA_DATE ") " NHL94AGA_COMMIT;

extern char __data_start[], __data_end[], __bss_start[], __bss_end[];
extern void (*__init_array_start[])(void), (*__init_array_end[])(void);
void call_with_stack(void (*fn)(void), void *lower, void *upper);

#define LVO_RawPutChar (-516)
#define LVO_ReadEClock (-60)
#define ROM_CRC32 0x9438F5DDu
#define FRAME_US 16688u                         /* one NTSC Genesis frame: 1 / 59.923 Hz */

static const struct test { const char *name; long frames; const char *script; } tests[] = {
    { "attract", 7199, 0 },
    { "full_game", 15999, "full_game_30s.txt" },
    { "playoff_game", 14999, "playoff_game_30s.txt" },
    { "records_game", 15699, "records_game_30s.txt" },
    { "pause_menus", 8599, "pause_menus.txt" },
    { "shootout_menus", 4799, "shootout_menus.txt" },
    { "name_entry", 2999, "name_entry.txt" },
};
#define NTESTS (int)(sizeof tests / sizeof tests[0])

/* what survives the game's power on: kept in exec memory, its address in .keep */
struct result { long frames, bad, first_bad, max_us, max_frame, first_us, over90, over100, aborted, noref; unsigned long long sum_us; uint32_t dmas, commands;
                long draw_max, draw_max_frame, late, late_shown; unsigned long long draw_sum;
                long skipped, slip, deferred, und_behind, und_est, und_ahead, und_rebuild, und_cells, und_cells_max; };   /* (SKIP: passes not drawn, and vblanks the game's time fell behind by) */   /* (SHOW: the drawing's time, passes shown late) */
struct keep {
    void *sys, *dos, *timer;
    const uint8_t *rom;
    struct segs *segs;                          /* the cartridge read from its segment file instead (rom NULL) */
    const uint8_t *tiles; uint32_t tiles_len;   /* the asset pack's TILE chunk, if loaded (pack.h) */
    const int8_t *waves;                        /* its WAVE chunk */
    char *data_snap;
    struct result r[NTESTS];
    char log[6144];
    ULONG loglen;
    ULONG eclock_hz;
    int only;                                   /* -1: every test */
    int intent;                                 /* NHL94VFY <script> INTENT: check the display requests (A-DISPLAY-INTENT) */
    int audio;                                  /* NHL94VFY <script> AUDIO: check the sound commands (A-AUDIO-CMD) */
    int show, pal;                              /* NHL94VFY <script> SHOW [PAL]: the picture on screen (P6.5), checked by its planes' hash */
    long frames_max;
    int play;                                   /* NHL94VFY PLAY: the game itself, on screen, played with the Amiga's controllers; Esc quits */
    int timing;                                 /* NHL94VFY <script> SHOW TIME: no hashes (the speed alone) */
    int skip;                                   /* PLAY, and NHL94VFY <script> SHOW SKIP: a pass not drawn when the next one is due (D-18) */
    volatile ULONG *dbg;                        /* the debug block in Chip RAM (screen.h), for the whole run */                            /* NHL94VFY <script> ... FRAMES n: stop after n passes */
    int profile, profiling;                     /* NHL94VFY <script> PROFILE [FIRST LAST]: asked for, and running */
    int prof_logic;                             /* ... PROFILE ... LOGIC: the passes' logic only, not their drawing */
    int prof_draw;                              /* ... PROFILE ... DRAW: the passes' drawing only */
    long prof_first, prof_last;                 /* the passes sampled (all of them when none are named) */
};
static struct keep *K __attribute__((section(".keep")));

/* ---- the log: the Shell, the serial port, and the file at the end ----------------------------- */

static int machine_taken;                        /* (SHOW: the Shell and exec's serial output need the OS running: the log only) */
static void logs(const char *s)
{
    if (!machine_taken) libc_write(s);
    for (const char *p = s; *p; p++) {
        if (!machine_taken) CALL(K->sys, LVO_RawPutChar, REG(D0, (UBYTE)*p));
        if (K->loglen < sizeof K->log - 1) K->log[K->loglen++] = *p;
    }
}
static void logf_(const char *f, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, f);
    libc_vformat(b, sizeof b, f, ap);
    va_end(ap);
    logs(b);
}

/* ---- time: the E clock through timer.device ---------------------------------------------------- */

static ULONG eclock(void)
{
    ULONG ev[2];
    CALL(K->timer, LVO_ReadEClock, REG(A0, ev));
    return ev[1];
}
static long to_us(ULONG ticks) { return (long)((unsigned long long)ticks * 1000000u / K->eclock_hz); }

/* ---- one script --------------------------------------------------------------------------------- */

static struct { long frame; uint16_t b; } *script;
static long script_len, frames_wanted, test_index;
static const uint32_t *ref;
static uint32_t *over;                           /* the passes longer than a frame: (frame, microseconds) pairs, for NAME.over */
static long nover;
static int intent_on, show_on;                   /* (K->intent and K->show, beside the hooks that test them for every word) */
static ULONG t_lines, last_vb, due;               /* (SKIP: the vblank the pass was due to start at) */
static int due_set, paced;
static uint32_t draw_wait_total;
static ULONG due_first, ideal_ticks;                    /* (SKIP: the clock at the first pass, and the vblanks the passes are due: one each, or as many as their own logic took) */                       /* (D-2: the passes counted by CIA-B timer A at the Genesis rate, not by the beam) */
static __attribute__((unused)) uint32_t obj_lines(void) { return (uint32_t)screen_lines(); }   /* (disp_obj.c's clock: raster lines) */
static inline ULONG clock_now(void) { return paced ? pace_count : vb_count; }
#define DRAW_HEAVY 48                                     /* (the composed lines a picture drawn ahead may still wait on: a few frames' drawing) */
#ifndef OBJ_HEAVY
#define OBJ_HEAVY 96                                      /* (the rink's cells on the screen a picture may wait on: about one cell row and a half) */
#endif
/* the cartridge in segments (amiga/tools/mem_be.py's rom_ptr, amiga/tools/mksegs.py's cuts): where each
 * 256-byte block is kept, and how many blocks after it lie in the same buffer. From a dump or the asset
 * pack the whole cartridge is one block, every block kept. From the segment file (nhl94.seg, made with
 * the one-disk build: each segment deflated on its own) a segment is read from the disk when a block of
 * it is first read (rom_blk_in), the machine lent back to the OS for that; with Fast RAM all of them at
 * the start. Short of memory, the segments are let go of at a pass's end (their blocks not kept: the
 * next read keeps them again) and those not read again are freed when room is needed. amiga/tools/
 * halcheck.sh HALCHECK_SEGS_DROP checks that the game keeps no pointer into one across a pass */
const uint8_t *rom_blk[ROM_SIZE >> 8];
uint8_t rom_blk_run[ROM_SIZE >> 8];
struct segs {
    ULONG fh;                                   /* the segment file, kept open */
    uint32_t off[ROM_SEGS], clen[ROM_SEGS];     /* each segment's deflated stream in it */
    uint8_t *buf[ROM_SEGS];                     /* kept, or NULL */
    uint8_t mapped[ROM_SEGS];                   /* its blocks in rom_blk */
    ULONG used[ROM_SEGS], epoch;                /* the let-go round it was last read in */
    ULONG resident, loads, freed, peak;
    int lean;                                   /* no Fast RAM: let go of at a pass's end when memory is short */
};
static inline uint32_t seg_lo(int i) { return rom_seg_at[i] & ~255u; }
static inline uint32_t seg_hi(int i) { return (rom_seg_at[i + 1] + 255u) & ~255u; }
static inline uint32_t seg_len(int i) { uint32_t h = seg_hi(i); return h - seg_lo(i) + (h < ROM_SIZE ? 4u : 0u); }   /* (4 bytes more: a word or long read at its end) */
static int seg_of(uint32_t blk)                          /* (a block cut through belongs to the later segment) */
{
    int lo = 0, hi = ROM_SEGS - 1;
    while (lo < hi) { int m = (lo + hi + 1) / 2; if (seg_lo(m) <= blk << 8) lo = m; else hi = m - 1; }
    return lo;
}
static void seg_map(int i)
{
    struct segs *S = K->segs;
    uint32_t lo = seg_lo(i), hi = seg_hi(i), end = i + 1 < ROM_SEGS ? seg_lo(i + 1) : ROM_SIZE;
    for (uint32_t k = lo; k < end; k += 256) {
        uint32_t run = (hi - k) / 256 - 1;
        rom_blk[k >> 8] = S->buf[i] + (k - lo);
        rom_blk_run[k >> 8] = (uint8_t)(run > 255 ? 255 : run);
    }
    S->mapped[i] = 1;
    S->used[i] = S->epoch;
}
static void *seg_alloc(ULONG n)                          /* (room made by freeing segments let go of and not read since) */
{
    struct segs *S = K->segs;
    void *p;
    while (!(p = malloc(n))) {
        int v = -1;
        for (int i = 0; i < ROM_SEGS; i++) if (S->buf[i] && !S->mapped[i] && (v < 0 || S->used[i] < S->used[v])) v = i;
        if (v < 0) return NULL;
        free(S->buf[v]);
        S->buf[v] = NULL;
        S->resident -= seg_len(v);
        S->freed++;
    }
    return p;
}
static int seg_load(int i)
{
    struct segs *S = K->segs;
    uint32_t n = seg_len(i);
    uint8_t *b = seg_alloc(n), *c = b ? seg_alloc(S->clen[i]) : NULL;
    if (!c) { free(b); return 0; }
    int lend = machine_taken;                             /* (the disk wants the OS: the machine lent back meanwhile) */
    if (lend) { blit_wait(); input_suspend(); pace_suspend(); screen_suspend(); }
    int ok = libc_read_at(S->fh, S->off[i], c, S->clen[i]);
    if (lend) { screen_resume(); pace_resume(); input_resume(); }
    ok = ok && inflate_raw(c, S->clen[i], b, n) == (long)n;
    free(c);
    if (!ok) { free(b); return 0; }
    S->buf[i] = b;
    S->resident += n;
    S->loads++;
    if (S->resident > S->peak) S->peak = S->resident;
    return 1;
}
static void memlog(const char *where)                     /* (Chip RAM budget, amiga/notes/chip_budget.md: what is free where) */
{
    logf_("memory %s: %lu KB free, the largest block %lu KB\n", where, (unsigned long)(CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_ANY)) >> 10),
          (unsigned long)(CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_ANY | MEMF_LARGEST)) >> 10));
}
const uint8_t *rom_blk_in(uint32_t blk)
{
    int i = K->segs ? seg_of(blk) : 0;
    if (K->segs && (K->segs->buf[i] || seg_load(i))) { seg_map(i); return rom_blk[blk]; }
    logf_("ROM: $%05lx: %s\n", (unsigned long)(blk << 8), K->segs ? "its segment could not be read (the disk, or not enough memory)" : "read but not kept");
    if (K->segs) {
        int m = 0;
        for (int k = 0; k < ROM_SEGS; k++) m += K->segs->mapped[k];
        logf_("ROM: segment %d, %lu bytes; %lu KB kept in %d segments read this round; ", i, (unsigned long)seg_len(i), (unsigned long)(K->segs->resident >> 10), m);
        memlog("then");
    }
    rom_bad_address(blk << 8);
}
static void segs_pass_end(void)                          /* (short of memory: every segment let go of, kept until room is needed) */
{
    struct segs *S = K->segs;
    if (!S || !S->lean || CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_ANY)) > 192 * 1024) return;
    memset(rom_blk, 0, sizeof rom_blk);
    memset(S->mapped, 0, sizeof S->mapped);
    S->epoch++;
}
static void rom_keep_all(const uint8_t *rom)
{
    if (!rom) {                                           /* (the segment file: what is kept is read again as needed) */
        memset(K->segs->mapped, 0, sizeof K->segs->mapped);
        return;
    }
    for (uint32_t b = 0; b < ROM_SIZE >> 8; b++) {
        uint32_t run = (ROM_SIZE >> 8) - 1 - b;
        rom_blk[b] = rom + (b << 8);
        rom_blk_run[b] = (uint8_t)(run > 255 ? 255 : run);
    }
}
static uint32_t get32be(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
/* nhl94.seg (amiga/tools/mkonedisk.sh): "NHL94SEG", version 1, the cartridge's CRC32, the segments, the
 * cuts (amiga/host/romseg_gen.h's, which it must match), each segment's offset and deflated length, the
 * raw deflate streams. -> 1: the cartridge is read from it */
static int load_segs(void)
{
    static const char *const where[] = { "NHL94AGA:nhl94.seg", "PROGDIR:nhl94.seg", "NHL94PAK:nhl94.seg", "RAM:nhl94.seg" };
    void *me = (void *)CALL(SysBase, LVO_FindTask, REG(A1, 0));
    void **winptr = (void **)((UBYTE *)me + 184);
    void *saved = *winptr;
    *winptr = (void *)-1;
    ULONG fh = 0;
    for (unsigned i = 0; !fh && i < sizeof where / sizeof where[0]; i++) fh = libc_open(where[i]);
    *winptr = saved;
    if (!fh) return 0;
    static uint8_t h[20 + 4 * (ROM_SEGS + 1) + 8 * ROM_SEGS];
    struct segs *S = malloc(sizeof *S);
    const char *err = !S ? "not enough memory" : !libc_read_at(fh, 0, h, sizeof h) || memcmp(h, "NHL94SEG", 8) || get32be(h + 8) != 1 ? "not a segment file of this version"
                    : get32be(h + 12) != ROM_CRC32 ? "made from another cartridge than the US/Europe one" : get32be(h + 16) != ROM_SEGS ? "cut otherwise than this program's" : 0;
    for (int i = 0; !err && i <= ROM_SEGS; i++) if (get32be(h + 20 + 4 * i) != rom_seg_at[i]) err = "cut otherwise than this program's";
    if (err) { logf_("segment file: %s\n", err); free(S); libc_close(fh); return 0; }
    memset(S, 0, sizeof *S);
    S->fh = fh;
    for (int i = 0; i < ROM_SEGS; i++) { S->off[i] = get32be(h + 20 + 4 * (ROM_SEGS + 1) + 8 * i); S->clen[i] = get32be(h + 24 + 4 * (ROM_SEGS + 1) + 8 * i); }
    K->segs = S;
    S->lean = CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_FAST)) == 0;
    if (!S->lean) {                                       /* (Fast RAM: all of it now, in one read, no disk while the game runs) */
        uint32_t total = S->off[ROM_SEGS - 1] + S->clen[ROM_SEGS - 1];
        uint8_t *all = malloc(total);
        int ok = all && libc_read_at(fh, 0, all, total);
        for (int i = 0; ok && i < ROM_SEGS; i++) {
            uint32_t n = seg_len(i);
            if (!(S->buf[i] = malloc(n)) || inflate_raw(all + S->off[i], S->clen[i], S->buf[i], n) != (long)n) { free(S->buf[i]); S->buf[i] = NULL; ok = 0; }
            else { S->resident += n; S->loads++; }
        }
        free(all);
        S->peak = S->resident;
        if (!ok) logs("segment file: not read whole at the start; each segment read when first needed\n");
        S->lean = !ok;
    }
    logf_("cartridge: from the segment file (made from the US/Europe cartridge, CRC32 9438F5DD), %s\n", S->lean ? "each segment read when first needed" : "all of it read");
    return 1;
}
static ULONG bg_due;
static ULONG snd_bytes;                                  /* (the sample cache's size: see its allocation) */
static ULONG draw_hist[2][8];                             /* (SKIP: the last pictures' drawing, raster lines: the composed picture's, the scrolled scene's) */
static unsigned draw_hpos[2], undrawn_run;
static int bg_more(void) { return clock_now() < bg_due; }   /* (the pass has time left: the next one not due yet) */
static uint16_t *times;
static UBYTE *obj_chip, *obj_a, *obj_spr, *win_planes, *snd_chip;
static int obj_slots;                            /* (the sprite image slots: 128, 64 without Fast RAM) */
static int sound_on;                             /* (SHOW: sound.c plays the game's sound on Paula) */             /* (SHOW: the scrolled scene's bitmaps in Chip RAM; the window for the planes' hash) */
static struct spike { long frame; uint32_t lines, rebuild, rink, a, redo, rb, ph[6], wait, cells, acells, blits; } spikes[12];   /* (SHOW: the drawings over 3 frames, by part) */
static int n_spike;
static UBYTE *draw_back;                         /* (the second set of composed planes, with Fast RAM) */
static int was_obj;                          /* (SHOW: each pass's logic and drawing in raster lines, for NAME.drw) */                   /* (SHOW: the time base is the beam, raster lines; the E clock stops while the machine is taken) */
static long line_ns(void) { return screen_pal ? 64000 : 63556; }
#define OVER_MAX 4096
static uint32_t *made;                           /* (no reference on the disk: the hashes, written for the host to compare) */
static ULONG ref_len, t_start;
static jmp_buf stop;
static struct result *R;

/* PLAY: no songs for now (the native sound is not good enough yet: native_plan.md N4), the sound
 * effects kept; the title held without its credits until Start */
int music_wanted(void) { return !K->play; }
int title_credits_wanted(void) { return !K->play; }

uint16_t plat_buttons(int pad, long h)
{
    if (K->play) {                                        /* (PLAY: on the title any button is Start: a joystick has none) */
        uint16_t b = input_pad(pad);
        if (g.VBint == SYM_VBlank_TitleScreen && (b & (PAD_A | PAD_B | PAD_C))) b |= PAD_START;
        return b;
    }
    static long at;                                       /* (the script's entry in force: frames only go up) */
    if (pad) return 0;
    while (at + 1 < script_len && script[at + 1].frame <= h) at++;
    return script_len && script[at].frame <= h ? script[at].b : 0;
}

void plat_frame_done(long frame)
{
    segs_pass_end();
    if (K->profiling) prof_sample(0);                     /* (this check is not the game's time) */
    long us, draw_us = 0;
    uint32_t h;
    int drawn = 1;
    if (show_on) {                                        /* the pass, then its picture: drawn, then shown from the next vblank */
        screen_dbg[2] = (ULONG)frame;
        screen_dbg[5] = 1;
        ULONG t1 = screen_lines();
        if (K->prof_logic) prof_on = 0;                   /* (LOGIC: the drawing is not sampled) */
        if (K->prof_draw) prof_on = frame >= K->prof_first && frame <= K->prof_last;   /* (DRAW: only the drawing) */
        /* D-18: the game's passes keep their vblanks; a pass whose next one is due already is not drawn
         * (what it changed is drawn with the next pass drawn). The next pass is due a vblank after this
         * one, or as many as its logic took (a long pass is the game's own time, as on the cartridge) */
        ULONG next_due = 0;
        ULONG dbg_est = 0;
        int why = 0;                                      /* (TIME: why a pass was not drawn, in NAME.drw: 1 behind, 2 the guess, 3 passed over, 4 the rink's cells, 5 drawn ahead) */
        if (K->skip) {
            ULONG T = (ULONG)screen_frame_lines(), f = (t1 - t_lines + T - 1) / T;
            next_due = due + (f ? f : 1);
            ideal_ticks += f ? f : 1;
            if (clock_now() >= next_due) { drawn = 0; R->und_behind++; why = 1; }
            /* nor one whose drawing would put the game more than the pacing's allowance behind: the
             * median of the last eight pictures' drawing (of this kind: the scrolled scene or the composed
             * picture) as its guess; after 16 passes not drawn, one is drawn all the same */
            else if (undrawn_run < 16) {
                int kind = obj_chip && obj_scene();
                ULONG est = 0, top = 0;                   /* (the second worst: one picture out of the way, a window's move, does not hold the next eight back) */
#ifndef EST_RANK
#define EST_RANK 4                                        /* (the median: the second worst left a match drawing 1 pass in 7, emulated; the median 1 in 4.3 at the same speed) */
#endif
                {                                         /* (the EST_RANK-th worst of the eight) */
                    ULONG v8[8];
                    for (int i = 0; i < 8; i++) v8[i] = draw_hist[kind][i];
                    for (int a = 0; a < EST_RANK; a++)
                        for (int b = a + 1; b < 8; b++) if (v8[b] > v8[a]) { ULONG x = v8[a]; v8[a] = v8[b]; v8[b] = x; }
                    est = v8[EST_RANK - 1]; (void)top;
                }
                /* (a guess of k frames holds a picture back for k passes at most, not 16: the title's credits drew 1
                 * pass in 17 after the logo's few long pictures, each of them 16 passes' scroll and so long again) */
                if (clock_now() + (est + T - 1) / T > next_due + 1 && undrawn_run < (est + T - 1) / T + 1) { drawn = 0; R->und_est++; why = 2; dbg_est = (est >> 4 > 0x7F ? 0x7F : est >> 4) | (ULONG)kind << 7; }
            }
        }
        int passing = K->play && hal_skipping;            /* (PLAY: a screen the game lets the port pass over, the EA Sports screen: run at once, undrawn) */
        if (passing) { drawn = 0; why = 3; }
        int objmode = obj_chip && obj_scene();
        /* a pass whose picture would wait on many of the rink's cells (the game writing much of the rink
         * again, a window's move) is not drawn: the cells are made while the pass has time, over the
         * passes that follow if need be, the last picture staying up (disp_obj.c obj_pending) */
        if (drawn && K->skip && objmode) {
            int pend = obj_pending();
            if (pend > OBJ_HEAVY) { drawn = 0; why = 4; R->deferred++; if (pend == 0x7FFF) R->und_rebuild++; else { R->und_cells += pend; if (pend > R->und_cells_max) R->und_cells_max = pend; } }
        }
        if (drawn && K->skip && !objmode && undrawn_run < 60 && draw_pending() > DRAW_HEAVY) { drawn = 0; why = 5; R->deferred++; R->und_ahead++; }   /* (at most a second: then drawn whole) */
        static uint32_t draw_waits;                       /* (the blitter waits inside the drawing, against those of the check after it) */
        uint32_t w0 = blit_wait_time;
        if (!drawn) {                                     /* (a pass not drawn: its time left goes to the next picture's work, the rink's cells and plane A's) */
            R->skipped++;
            if (K->skip && !passing && objmode && (was_obj || obj_rebuild_waits()) && clock_now() < next_due) { bg_due = next_due; obj_background(bg_more); }
            else if (K->skip && !passing && !objmode && clock_now() < next_due) {   /* (a whole composed picture to come: drawn ahead into the second set of planes) */
                if (was_obj) { obj_leave(); draw_invalidate(); was_obj = 0; }
                bg_due = next_due; draw_background(bg_more);
            }
        }
        else if (objmode) {
            struct obj o0 = obj;
            obj_update(); was_obj = 1; draw_waits += blit_wait_time - w0; draw_wait_total = draw_waits;
            ULONG dl_ = screen_lines() - t1;              /* (SHOW: a drawing of more than 3 frames noted by its parts, logged at the end) */
            if (dl_ > 3u * (ULONG)screen_frame_lines() && n_spike < 12) {
                struct spike *k = &spikes[n_spike++];
                k->frame = frame; k->lines = dl_; k->rebuild = obj.ph_rebuild - o0.ph_rebuild; k->rink = obj.ph_rink - o0.ph_rink;
                k->a = obj.ph_a - o0.ph_a; k->redo = obj.a_redos - o0.a_redos; k->rb = obj.rebuilds - o0.rebuilds;
                for (int q = 0; q < 6; q++) k->ph[q] = obj.ph[q] - o0.ph[q];
                k->wait = blit_wait_time - w0; k->cells = obj.rink_cells - o0.rink_cells; k->acells = obj.a_cells - o0.a_cells; k->blits = obj.w_restore + obj.w_recut + obj.w_a + obj.w_sprite - o0.w_restore - o0.w_recut - o0.w_a - o0.w_sprite;
            }
        }
        else {
            if (was_obj) { obj_leave(); draw_invalidate(); was_obj = 0; }
            draw_update();
            for (int k = 0; k < 6; k++) screen_plane[k] = draw.plane[k];   /* (a picture drawn ahead: the other set shown now) */
        }
        screen_dbg[5] = 2;
        ULONG t2 = screen_lines();
        prof_on = 0;
        us = (long)((t1 - t_lines) * (ULONG)line_ns() / 1000);
        draw_us = (long)((t2 - t1) * (ULONG)line_ns() / 1000);
        int forced = drawn && K->skip && undrawn_run >= 16;
#ifdef EST_SKIP_FORCED
        if (drawn && !forced) { int kind = objmode; draw_hist[kind][draw_hpos[kind]++ & 7] = t2 - t1; }   /* (a picture drawn after 16 not drawn: their work, not a pass's: not a guess for the next) */
        if (drawn) undrawn_run = 0;
#else
        if (drawn) { int kind = objmode; draw_hist[kind][draw_hpos[kind]++ & 7] = t2 - t1; undrawn_run = 0; }
#endif
        else undrawn_run++;
        if (times && frame <= frames_wanted) {
            ULONG l = t1 - t_lines, dl = t2 - t1;
            times[2 * (frame - 1)] = (uint16_t)(l > 0xFFFF ? 0xFFFF : l);
            times[2 * (frame - 1) + 1] = (uint16_t)((drawn ? (dl > 0x3FFF ? 0x3FFF : dl) : (ULONG)why << 8 | (why == 2 ? dbg_est : dl > 0xFF ? 0xFF : dl)) | (drawn ? 0x8000u : 0) | (drawn && forced ? 0x4000u : 0));   /* (bit 15: drawn; bit 14: drawn after 16 not drawn) */
        }
        if (frame > 1) {
            R->draw_sum += (unsigned long long)draw_us;
            if (draw_us > R->draw_max) { R->draw_max = draw_us; R->draw_max_frame = frame; }
            if (vb_count > last_vb + 1) { R->late++; if (disp.reg[1] & 0x40) { int lit = 0; for (int i = 0; i < 64; i++) lit |= disp.pal[i]; if (lit) R->late_shown++; } }
        }
        if (!drawn) h = 0;
        else if ((ref || made) && objmode && win_planes) {
            uint8_t *const wp[6] = { win_planes, win_planes + DRAW_PLANE_BYTES, win_planes + 2 * DRAW_PLANE_BYTES,
                                     win_planes + 3 * DRAW_PLANE_BYTES, win_planes + 4 * DRAW_PLANE_BYTES, win_planes + 5 * DRAW_PLANE_BYTES };
            obj_window(wp);
            h = planes_hash32(wp);
        } else h = (ref || made) ? planes_hash32(screen_plane) : 0;
        if (!drawn) { }
        else if (objmode) {                               /* (shown once its blits are done: a mark in the queue, the next pass's blits behind it) */
            while (screen_pending) { }                    /* (the last pass's list still waiting for its commit: not built over) */
            screen_prepare_obj(obj.buf[obj.shown], obj.px0, obj.py0);
            screen_pending = 1;
            blit_when_done(screen_commit);
        }
        else { blit_wait(); screen_present(); }
        if (sndq_on()) sndq_end(due, core.z80[0x8E]);   /* (N4a: played by the timer, LATENCY vblanks after the pass's own) */
        else if (sound_on) { sound_frame(); audio_apply(); }
        screen_dbg[5] = 3;
        if (K->skip && passing) due = clock_now();        /* (no wait: the game's time there is not shown) */
        else if (K->skip) {
            while (clock_now() < next_due) { }            /* (the next pass's vblank, unless it is past) */
            ULONG now = clock_now();
            if (now > next_due + 3) { R->slip += (long)(now - next_due); next_due = now; }   /* (too far behind to catch up: that time is lost) */
            due = next_due;
        } else screen_wait_vblank();
        screen_dbg[5] = 0;
        last_vb = vb_count;
    } else {
        us = to_us(eclock() - t_start);
        h = K->audio ? sndcmd_take() : intent_on ? intent_take() : ram_hash32((const uint8_t *)&g);
    }
    us += draw_us;
    if (frame == 1) R->first_us = us;                     /* (power on: the cartridge's checksum of 1 MB) */
    else {
        R->sum_us += (unsigned long long)us;
        if (us > R->max_us) { R->max_us = us; R->max_frame = frame; }
        if (us * 10 > (long)FRAME_US * 9) R->over90++;
        if (us > (long)FRAME_US) {
            R->over100++;
            if (over && nover < OVER_MAX) {               /* (bit 31: the screen is black after it, a screen being built) */
                uint32_t dark = 0x80000000u;
                for (int i = 0; i < 64; i++) if (core.cram[i]) dark = 0;
                over[2 * nover] = (uint32_t)frame;
                over[2 * nover + 1] = (uint32_t)us | dark;
                nover++;
            }
        }
    }
    if (drawn && (ULONG)frame <= ref_len && h != ref[frame - 1]) { if (!R->bad) R->first_bad = frame; R->bad++; }
    if (made && frame <= frames_wanted) made[frame - 1] = h;
    R->frames = frame;
    if (frame % 1200 == 0 && !K->profile) logf_("  %s: frame %ld, %ld differ\n", tests[test_index].name, frame, R->bad);
    if (K->play ? input_quit() : !(CIAA_PRA & 0x40)) { R->aborted = 1; longjmp(stop, 1); }
    if (frame >= frames_wanted) longjmp(stop, 1);
    if (K->profiling) prof_sample(frame + 1 >= K->prof_first && frame + 1 <= K->prof_last);
    if (show_on) {
        t_lines = screen_lines();
        if (!due_set) { due = clock_now(); due_set = 1; due_first = due; ideal_ticks = 0; }
        if (K->profile) prof_on = !K->prof_draw && frame + 1 >= K->prof_first && frame + 1 <= K->prof_last;
    }
    else t_start = eclock();
}

/* the display requests: with SHOW to the display backend (disp_core.c); with INTENT into the pass's
 * hash (intent.h) */
void plat_vram_byte(uint16_t a, uint8_t b) { if (show_on) disp_vram_byte(a, b); if (intent_on) intent_byte(a, b); }
uint8_t plat_vram_read(uint16_t a) { return show_on ? disp_byte(a) : 0; }
/* PLAY: the title's logo and picture do not slide in (the line scroll table the title sends each vblank shown
 * as it ends, all 0): the slide is five frames a picture here, and the title's song waits on it */
static const uint8_t no_slide[0x380];
void plat_vram_block(uint16_t a, const uint8_t *src, uint32_t words, uint32_t from) {
    if (K->play && g.VBint == SYM_VBlank_TitleScreen && a == g.VSCRLPM && words <= sizeof no_slide / 2) src = no_slide;
    if (show_on) disp_vram_block(a, src, words, from);
    if (intent_on) intent_block(a, src, words);
}
void plat_vram_copy(uint16_t a, uint16_t src, uint32_t n, uint8_t step) { if (show_on) disp_vram_copy(a, src, n, step); if (intent_on) intent_copy(a, src, n, step); }
void plat_vsram(int i, uint16_t v) { if (show_on) disp_vsram(i, v); if (intent_on) intent_vsram(i, v); }
void plat_vram_word(uint16_t a, uint16_t w) { if (show_on) disp_vram_word(a, w); if (intent_on) intent_word(a, w); }
void plat_vram_long(uint16_t a, uint32_t v) { if (show_on) disp_vram_long(a, v); if (intent_on) intent_long(a, v); }
void plat_vram_fill(uint16_t a, uint8_t b, uint32_t n, uint8_t step) { if (show_on) disp_vram_fill(a, b, n, step); if (intent_on) intent_fill(a, b, n, step); }
void plat_cram(int i, uint16_t c) { if (show_on) disp_cram(i, c); if (intent_on) intent_cram(i, c); }
void plat_sprite_art(const uint32_t *tiles, const uint16_t *tw) { disp_sprite_art(tiles, tw); }
void plat_reg(int r, uint8_t v) { if (show_on) disp_reg(r, v); if (intent_on) intent_reg(r, v); }
/* the sound requests: with SHOW (and PLAY) to the sound backend (sound.c, Paula); with AUDIO into
 * the pass's hash (sndcmd.h) */
void plat_sound_command(const uint8_t *z) { if (sndq_on()) sndq_command(z); else if (sound_on) sound_command(z); if (K->audio) sndcmd_command(z); }
void plat_sound_restart(const uint8_t *z) { if (sndq_on()) sndq_restart(z); else if (sound_on) sound_restart(z); if (K->audio) sndcmd_restart(z); }
void plat_sound_reset(int running) { if (sndq_on()) sndq_reset(running); else if (sound_on) sound_reset(running); if (K->audio) sndcmd_reset(running); }
void plat_psg(uint8_t v) { if (sndq_on()) sndq_psg(v); else if (sound_on) sound_psg(v); if (K->audio) sndcmd_psg(v); }

static void stopped(const char *why) { (void)why; R->aborted = 2; longjmp(stop, 1); }
static int log_if_taken(const char *s) { if (!machine_taken) return 0; logs(s); return 1; }   /* (fprintf and the rest while the machine is taken: to the log) */

/* the game powered on: the program's data and BSS as LoadSeg left them, the constructors again */
static void power_on(void)
{
    struct keep *k = K;
    memcpy(__data_start, k->data_snap, (size_t)(__data_end - __data_start));
    memset(__bss_start, 0, (size_t)(__bss_end - __bss_start));
    SysBase = k->sys;
    DOSBase = k->dos;
    for (void (**c)(void) = __init_array_start; c < __init_array_end; c++) (*c)();
    libc_abort_hook = stopped;
    libc_write_hook = log_if_taken;
}

static int parse_script(char *t)
{
    static const struct { const char *n; uint16_t bit; } names[] = {
        { "UP", 1 }, { "DOWN", 2 }, { "LEFT", 4 }, { "RIGHT", 8 }, { "B", 0x10 }, { "C", 0x20 }, { "A", 0x40 }, { "START", 0x80 },
    };
    long cap = 0;
    for (char *p = t; *p; p++) if (*p == ':') cap++;
    script = malloc((size_t)(cap + 1) * sizeof *script);
    if (!script) return 0;
    script_len = 0;
    for (char *p = t; *p;) {
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (*p < '0' || *p > '9') { p++; continue; }
        long f = 0;
        while (*p >= '0' && *p <= '9') f = f * 10 + (*p++ - '0');
        if (*p != ':') continue;
        p++;
        uint16_t b = 0;
        while (*p && *p != ',' && *p != '\n' && *p != '\r') {
            char *e = p;
            while (*e && *e != '+' && *e != ',' && *e != '\n' && *e != '\r') e++;
            for (int i = 0; i < 8; i++)
                if ((size_t)(e - p) == strlen(names[i].n) && !memcmp(p, names[i].n, (size_t)(e - p))) b |= names[i].bit;
            p = *e == '+' ? e + 1 : e;
        }
        script[script_len].frame = f;
        script[script_len++].b = b;
    }
    return 1;
}

static void run_one(void)
{
    const struct test *t = &tests[test_index];
    char path[96];
    ULONG n;
    script = NULL;
    script_len = 0;
    if (t->script) {
        libc_format(path, sizeof path, "PROGDIR:scripts/%s", t->script);
        char *text = libc_load(path, &n);
        if (!text || !parse_script(text)) { logf_("%s: cannot read %s\n", t->name, path); R->aborted = 3; return; }
        free(text);
    }
    const char *ext = K->show ? "p32" : K->audio ? "a32" : K->intent ? "i32" : "h32";
    libc_format(path, sizeof path, "PROGDIR:refs/%s.%s", t->name, ext);
    ref = K->play || K->timing ? NULL : libc_load(path, &n);
    ref_len = ref ? n / 4 : 0;
    made = ref || K->play || K->timing ? NULL : malloc((size_t)t->frames * 4);
    if (!ref && !K->play && !K->timing) logf_("%s: no reference on this disk: its hashes go to PROGDIR:%s.%s for amiga/tools/h32compare.py\n", t->name, t->name, ext);
    if (K->intent) logf_("%s: INTENT: the hashes are of the display requests, and the pass times include the hashing\n", t->name);
    over = K->profile || K->play ? NULL : malloc(OVER_MAX * 8);
    nover = 0;
    frames_wanted = K->play ? 0x7FFFFFFF : K->frames_max && K->frames_max < t->frames ? K->frames_max : t->frames;
    memcpy(rules, rule_classic, sizeof rules);            /* the vanilla game (native/vanilla/stubs.c) */
    rom_cart = K->rom;
    rom_keep_all(K->rom);                                 /* (every segment kept, in one block: amiga/notes/chip_budget.md step 5) */
    rom_art = NULL;
    rom_limit = ROM_SIZE;
    rosters_retail();
    if (K->play) {                                        /* the host menu (PROMPT.md 7.6), its choices kept beside the program */
        struct hostprefs hp = { K->pal, 0, 0, 1, 1 };
        hostmenu_load(&hp, "PROGDIR:NHL94.prefs");
        if (K->pal) hp.pal = 1;                           /* (PLAY PAL asks for it) */
        hostmenu_font(SysBase);
        CALL(DOSBase, -198, REG(D1, 50));                 /* Delay(1 s): the floppy motor stops before the machine is taken */
        int go = 1;
        if (screen_open(hp.pal, 0)) {
            machine_taken = 1;
            input_start();
            go = hostmenu_run(&hp);
            input_stop();
            screen_close();
            machine_taken = 0;
        }
        if (!hostmenu_save(&hp, "PROGDIR:NHL94.prefs")) logf_("host menu: NHL94.prefs could not be written (a write-protected disk?)\n");
        if (!go) { logf_("host menu: Quit\n"); R->aborted = 1; return; }
        K->pal = hp.pal;
        input_cfg.swap = hp.swap;
        input_cfg.keyboard = hp.keyboard;
        input_cfg.fourway = hp.fourway;
        input_cfg.filter = hp.filter;
        logf_("host menu: %s, player 1 in port %d, the keyboard player %d, 4 Way Play adapter %s, audio filter %s\n", hp.pal ? "50 Hz (PAL)" : "60 Hz (NTSC)",
              hp.swap ? 1 : 2, hp.keyboard + 1, hp.fourway ? "on" : "off", hp.filter ? "on" : "off");
    }
    core_power_on(K->play && K->pal);                     /* (PLAY PAL: a PAL console, 50 passes a second; the checks are NTSC's) */
    intent_on = K->intent;
    intent_take();
    if (K->play) {                                        /* the save RAM: records and playoffs, kept beside the program (P10) */
        ULONG sn;
        uint8_t *sv = libc_load("PROGDIR:NHL94.sav", &sn);
        if (sv && sn == sizeof core.sram) { memcpy(core.sram, sv, sizeof core.sram); logf_("save RAM: NHL94.sav read\n"); }
        free(sv);
        core.sram_dirty = 0;
    }
    CALL(DOSBase, -198, REG(D1, 150));                    /* Delay(3 s): the floppy motor stops before Forbid */
    int profiling = !K->show && K->profile && prof_start();
    K->profiling = profiling;
    if (K->show) {
        if (K->profile && !prof_alloc()) K->profile = 0;
        screen_dbg = K->dbg;                              /* (power_on cleared the BSS) */
        paced = K->skip && K->eclock_hz && pace_claim(SysBase);
        if (K->skip && !paced) logf_("%s: pacing: CIA-B timer A is not free; the passes follow the beam\n", t->name);
        if (!screen_open(K->pal, K->profile)) { logf_("%s: SHOW: not enough Chip RAM for the screen\n", t->name); R->aborted = 3; return; }
        machine_taken = 1;                                /* (at once: the log not to the Shell, a segment read with the machine lent back) */
        memlog("the screen taken");
        disp_reset();
        disp_cartridge(rom_ptr(0), ROM_SIZE);                  /* (I-9: its tiles converted once) */
        if (K->tiles) pack_tiles_each(K->tiles, K->tiles_len, disp_tile_block);   /* (the asset pack's tiles, converted already) */
        draw_reset(screen_plane);
        draw_back = NULL;
        if (K->skip && CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_FAST)) != 0) {   /* (with Fast RAM: a second set of planes, whole composed pictures drawn ahead; 53 KB of Chip RAM) */
            draw_back = (UBYTE *)CALL(SysBase, LVO_AllocMem, REG(D0, 6 * SCREEN_PLANE_BYTES), REG(D1, MEMF_CHIP | MEMF_CLEAR));
            if (draw_back) { uint8_t *const bp[6] = { draw_back, draw_back + SCREEN_PLANE_BYTES, draw_back + 2 * SCREEN_PLANE_BYTES, draw_back + 3 * SCREEN_PLANE_BYTES, draw_back + 4 * SCREEN_PLANE_BYTES, draw_back + 5 * SCREEN_PLANE_BYTES }; draw_set_back(bp); }
        }
        /* (in three blocks, not one: a 2 MB machine's Chip RAM has no 789 KB in one piece; without Fast RAM,
         * 64 sprite image slots, 144 KB less: the same pictures, amiga/tools/halcheck.sh HALCHECK_SLOTS=64) */
        int lean = CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_FAST)) == 0;
        obj_slots = lean ? 64 : OBJ_SPR_SLOTS;
        obj_chip = (UBYTE *)CALL(SysBase, LVO_AllocMem, REG(D0, OBJ_BUF_BYTES), REG(D1, MEMF_CHIP | MEMF_CLEAR));
        obj_a = obj_chip ? (UBYTE *)CALL(SysBase, LVO_AllocMem, REG(D0, OBJ_A_BYTES), REG(D1, MEMF_CHIP | MEMF_CLEAR)) : NULL;
        obj_spr = obj_a ? (UBYTE *)CALL(SysBase, LVO_AllocMem, REG(D0, OBJ_SPR_BYTES(obj_slots)), REG(D1, MEMF_CHIP | MEMF_CLEAR)) : NULL;
        if (!obj_spr) {
            if (obj_a) CALL(SysBase, LVO_FreeMem, REG(A1, obj_a), REG(D0, OBJ_A_BYTES));
            if (obj_chip) CALL(SysBase, LVO_FreeMem, REG(A1, obj_chip), REG(D0, OBJ_BUF_BYTES));
            obj_chip = obj_a = NULL;
        }
        win_planes = K->play ? NULL : malloc(6 * DRAW_PLANE_BYTES);   /* (only for the planes' hash: none in PLAY) */
        if (obj_chip) {
            obj_reset_parts(obj_chip, obj_a, obj_spr, obj_slots);
            blit_async(1);
            /* the scene's and the blitter's clocks are for SHOW's figures only (phases, waits, long
             * drawings): a read is about 300 cycles, dozens a pass; PLAY goes without (NO_STAT_CLOCKS:
             * SHOW too, to measure what they cost) */
#ifndef NO_STAT_CLOCKS
            if (!K->play) { obj_clock = obj_lines; blit_clock = obj_lines; }
#endif
        }
        else logf_("%s: SHOW: no Chip RAM for the scrolled scene (%lu KB in three blocks; %lu KB free, the largest block %lu KB); every picture composed\n", t->name,
                   (unsigned long)((OBJ_BUF_BYTES + OBJ_A_BYTES + OBJ_SPR_BYTES(obj_slots)) >> 10), (unsigned long)(CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_CHIP)) >> 10),
                   (unsigned long)(CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_CHIP | MEMF_LARGEST)) >> 10));
        was_obj = 0;
        /* (the sample cache: 256 KB of Chip RAM, 128 KB on a machine without Fast RAM, the Audio bucket of
         * amiga/notes/chip_budget.md: the PCM in play converted, the FM waveforms) */
        snd_bytes = lean ? SOUND_CHIP_BYTES / 4 : SOUND_CHIP_BYTES;   /* (64 KB without Fast RAM: the cartridge's segments need the room) */
        disp_tile_cache_max = lean ? 8 : 0x7FFF;          /* (the tile cache: 64 KB at most without Fast RAM) */
        snd_chip = (UBYTE *)CALL(SysBase, LVO_AllocMem, REG(D0, snd_bytes), REG(D1, MEMF_CHIP | MEMF_CLEAR));
        sound_on = snd_chip && sound_start(snd_chip, snd_bytes, K->rom);
        sound_waves(K->waves);
        if (sound_on) { audio_start(); mix_start(); }
        times = K->play ? NULL : malloc((size_t)frames_wanted * 4);
        if (times) memset(times, 0, (size_t)frames_wanted * 4);
        show_on = 1;
        machine_taken = 1;
        if (K->play) input_start();
        if (paced) {
            pace_start(K->eclock_hz, K->pal);
            ULONG mhz;
            long ppm;
            pace_measure(50, &mhz, &ppm);
            int lock = ppm >= -500 && ppm <= 500;         /* D-2: within 0.05%, the beam itself */
            logf_("%s: pacing: the vblank %lu.%03lu Hz, the Genesis %lu.%03lu Hz, %ld ppm: %s\n", t->name, mhz / 1000, mhz % 1000,
                  pace_genesis_mhz() / 1000, pace_genesis_mhz() % 1000, ppm, lock ? "beam-locked" : "paced by CIA-B timer A");
            if (lock) { pace_stop(); paced = 0; }
            if (paced && sound_on) sndq_start();
        }
        due_set = 0;
        last_vb = vb_count;
        t_lines = screen_lines();
    } else if (profiling) prof_sample(K->prof_first <= 1);
    else CALL(SysBase, LVO_Forbid);
    t_start = eclock();
    if (!setjmp(stop)) run68k(Start);
    if (show_on) {
        show_on = 0;
        prof_on = 0;
        if (K->dbg) K->dbg[5] = 10;
        blit_async(0);
        if (K->play) input_stop();
        sndq_stop();
        pace_stop();
        screen_close();
        pace_release();
        paced = 0;
        if (K->dbg) K->dbg[5] = 11;
        machine_taken = 0;
        if (K->dbg) K->dbg[5] = 17;
        if (K->dbg) K->dbg[5] = 14;   /* (after the save RAM) */
        if (sound_on) { mix_stop(); audio_stop(); }
        sound_on = 0;
        if (K->dbg) K->dbg[5] = 15;
        if (snd_chip) CALL(SysBase, LVO_FreeMem, REG(A1, snd_chip), REG(D0, snd_bytes));
        if (draw_back) { draw_set_back(NULL); CALL(SysBase, LVO_FreeMem, REG(A1, draw_back), REG(D0, 6 * SCREEN_PLANE_BYTES)); draw_back = NULL; }
        snd_chip = NULL;
        if (obj_chip) {
            CALL(SysBase, LVO_FreeMem, REG(A1, obj_spr), REG(D0, OBJ_SPR_BYTES(obj_slots)));
            CALL(SysBase, LVO_FreeMem, REG(A1, obj_a), REG(D0, OBJ_A_BYTES));
            CALL(SysBase, LVO_FreeMem, REG(A1, obj_chip), REG(D0, OBJ_BUF_BYTES));
        }
        obj_chip = obj_a = obj_spr = NULL;
        free(win_planes);
        win_planes = NULL;
        if (K->dbg) K->dbg[5] = 16;
        if (K->play && core.sram_dirty) {                 /* (after the screen's memory is given back; no requester if it cannot be written) */
            void **winptr = (void **)((UBYTE *)CALL(SysBase, LVO_FindTask, REG(A1, 0)) + 184);
            void *saved_win = *winptr;
            *winptr = (void *)-1;
            int ok = libc_save("PROGDIR:NHL94.sav", core.sram, sizeof core.sram);
            *winptr = saved_win;
            logf_(ok ? "save RAM: NHL94.sav written\n" : "save RAM: NHL94.sav could not be written (a write-protected disk, or no memory?)\n");
        }
        if (K->profile) {
            libc_format(path, sizeof path, "PROGDIR:%s.prof", t->name);
            prof_write(path);
        }
        if (times) {                                      /* NAME.drw: big-endian (logic lines, drawing lines) a pass */
            libc_format(path, sizeof path, "PROGDIR:%s.drw", t->name);
            if (K->dbg) K->dbg[5] = 12;
            libc_save(path, times, (ULONG)R->frames * 4);
            if (K->dbg) K->dbg[5] = 13;
            free(times);
            times = NULL;
        }
        logf_("%s: SHOW: drawing mean %ld us, max %ld us at frame %ld; %ld passes shown late (%ld with a picture); %ld not drawn (SKIP; %ld of them for the rink's cells), the game %ld vblanks behind; %lu line bytes composed, %lu whole screens; scrolled scene %lu passes, %lu rebuilds, %lu CPU lines\n",
              t->name, (long)(R->draw_sum / (unsigned long long)(R->frames > 1 ? R->frames - 1 : 1)), R->draw_max, R->draw_max_frame,
              R->late, R->late_shown, R->skipped, R->deferred, R->slip, (unsigned long)draw.cells_drawn, (unsigned long)draw.full_updates,
              (unsigned long)obj.updates, (unsigned long)obj.rebuilds, (unsigned long)obj.cpu_lines);
        if (obj.updates) logf_("%s: SHOW: the scrolled scene waited %lu raster lines in all for the last pass's blits at the start of its updates (%lu a pass)\n",
                               t->name, (unsigned long)obj.wait_start, (unsigned long)(obj.wait_start / obj.updates));
        if (K->skip) {
            ULONG took = clock_now() - due_first;
            logf_("%s: pace: held back for a rebuild made ahead %ld; for the rink's cells %ld, %ld cells waiting on average, %ld at most\n", t->name, R->und_rebuild, R->deferred - R->und_ahead - R->und_rebuild,
                  R->deferred - R->und_ahead - R->und_rebuild ? R->und_cells / (R->deferred - R->und_ahead - R->und_rebuild) : 0, R->und_cells_max);
            logf_("%s: pace: not drawn %ld: %ld behind already, %ld for the drawing's guess, %ld waiting on the rink's cells or a rebuild made ahead, %ld on a composed picture drawn ahead\n", t->name, R->skipped, R->und_behind, R->und_est, R->deferred - R->und_ahead, R->und_ahead);
            logf_("%s: pace: %ld passes took %lu Genesis vblanks; the cartridge's pace (a vblank a pass, or the pass's own logic time) %lu: the game ran at %lu.%lu%% of its speed\n",
                  t->name, R->frames, took, ideal_ticks, took ? ideal_ticks * 100u / took : 0, took ? (ideal_ticks * 1000u / took) % 10 : 0);
        }
        if (mix_blocks) logf_("%s: sound: the mix's blocks %lu, voices summed in them %lu (%lu.%02lu a block)\n", t->name, mix_blocks, mix_voice_blocks,
                              mix_voice_blocks / mix_blocks, mix_voice_blocks * 100 / mix_blocks % 100);
        if (obj.updates) logf_("%s: SHOW: the scrolled scene by phase, raster lines a pass: changes %lu, restores %lu, sprite list %lu, low layers %lu, high layers %lu, CPU lines %lu\n", t->name,
                               (unsigned long)(obj.ph[0] / obj.updates), (unsigned long)(obj.ph[1] / obj.updates), (unsigned long)(obj.ph[2] / obj.updates),
                               (unsigned long)(obj.ph[3] / obj.updates), (unsigned long)(obj.ph[4] / obj.updates), (unsigned long)(obj.ph[5] / obj.updates));
        if (obj.updates) logf_("%s: SHOW: phase 0 in all, raster lines: the rebuilds %lu (%lu of them), the rink's changed cells %lu, plane A's changes %lu, the first wait %lu\n", t->name,
                               (unsigned long)obj.ph_rebuild, (unsigned long)obj.rebuilds, (unsigned long)obj.ph_rink, (unsigned long)obj.ph_a, (unsigned long)obj.wait_start);
        if (obj.updates) logf_("%s: SHOW: the sprite phase's parts, raster lines in all: the list %lu, the cache's marks %lu, the images built %lu (%lu of them), the lines marked for plane A %lu\n", t->name, (unsigned long)obj.t_slist, (unsigned long)obj.t_sinval, (unsigned long)obj.t_sbuild, (unsigned long)obj.sprite_builds, (unsigned long)obj.t_smarks);
        if (obj.a_cells) logf_("%s: SHOW: plane A's cells made %lu, in %lu raster lines (a_run)\n", t->name, (unsigned long)obj.a_cells, (unsigned long)obj.t_arun);
        if (obj.rebuilds) logf_("%s: SHOW: the rebuilds by part, raster lines: the stale tiles before %lu, the rink %lu, plane A %lu, the wait %lu, the buffers copied %lu; plane A alone drawn again %lu times (the window moved)\n", t->name,
                                (unsigned long)obj.rb[0], (unsigned long)obj.rb[1], (unsigned long)obj.rb[2], (unsigned long)obj.rb[3], (unsigned long)obj.rb[4], (unsigned long)obj.a_redos);
        for (int q = 0; q < n_spike; q++) {
            const struct spike *k = &spikes[q];
            logf_("%s: SHOW: long drawing at pass %ld, %lu lines: rebuilds %lu (%lu), rink cells %lu (%lu made), plane A %lu (%lu cells, %lu redrawn whole); phases %lu %lu %lu %lu %lu %lu; blitter waits %lu; words blitted %lu\n", t->name,
                  k->frame, (unsigned long)k->lines, (unsigned long)k->rebuild, (unsigned long)k->rb, (unsigned long)k->rink, (unsigned long)k->cells, (unsigned long)k->a, (unsigned long)k->acells, (unsigned long)k->redo,
                  (unsigned long)k->ph[0], (unsigned long)k->ph[1], (unsigned long)k->ph[2], (unsigned long)k->ph[3], (unsigned long)k->ph[4], (unsigned long)k->ph[5], (unsigned long)k->wait, (unsigned long)k->blits);
        }
        logf_("%s: SHOW: waits for the blitter: %lu raster lines in blit_wait (%lu of them inside the scrolled scene's drawing), %lu with the queue full\n", t->name,
              (unsigned long)blit_wait_time, (unsigned long)draw_wait_total, (unsigned long)blit_full_time);
    } else if (profiling) {
        K->profiling = 0;
        prof_stop();
        libc_format(path, sizeof path, "PROGDIR:%s.prof", t->name);
        prof_save(path);
        logf_("%s: profile written to %s (pass times are not measured while profiling)\n", t->name, path);
    } else {
        CALL(SysBase, LVO_Permit);
    }
    R->dmas = core.dmas;
    R->commands = core.commands;
    if (over) {
        libc_format(path, sizeof path, "PROGDIR:%s.over", t->name);
        libc_save(path, over, (ULONG)nover * 8);
        free(over);
    }
    if (made) {
        libc_format(path, sizeof path, "PROGDIR:%s.%s", t->name, ext);
        if (!libc_save(path, made, (ULONG)R->frames * 4)) logf_("%s: cannot write %s\n", t->name, path);
        free(made);
        R->noref = 1;
    }
    free((void *)ref);
    free(script);
}

static void run_tests(void)
{
    for (int i = 0; i < NTESTS; i++) {                    /* (i on the stack: power_on clears the BSS) */
        if (K->only >= 0 && i != K->only) continue;
        power_on();
        test_index = i;
        R = &K->r[test_index];
        memset(R, 0, sizeof *R);
        R->first_bad = -1;
        logf_("%s: %ld frames\n", tests[test_index].name, tests[test_index].frames);
        run_one();
        while (!(CIAA_PRA & 0x40)) {}                     /* (a skip's button let go, or it skips the next too) */
        struct result *r = &K->r[test_index];
        long passes = r->frames > 1 ? r->frames - 1 : 1;
        logf_("%s: %ld frames, %ld differ%s; pass time max %ld us (%ld%% of a frame) at frame %ld, mean %ld us, %ld over 90%%, %ld over 100%%; power-on pass %ld us%s\n",
              tests[test_index].name, r->frames, r->bad, r->bad ? " (FAIL)" : "", r->max_us, r->max_us * 100 / (long)FRAME_US, r->max_frame,
              (long)(r->sum_us / (unsigned long long)passes), r->over90, r->over100, r->first_us,
              r->aborted == 1 ? " (stopped by the mouse button)" : r->aborted ? " (stopped)" : "");
        if (r->first_bad >= 0) logf_("%s: first difference at frame %ld\n", tests[test_index].name, r->first_bad);
    }
}

/* ---- the ROM: one file, or two halves on two disks ------------------------------------------------ */

static uint32_t crc32(const uint8_t *b, ULONG n)
{
    static uint32_t table[256];
    for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; table[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = table[(c ^ *b++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* the asset pack (pack.h), made by NHL94VFY INSTALL from the user's dump: one file, or two halves on
 * the floppies NHL94PAKA: and NHL94PAKB:. Into rom (ROM_SIZE): 1 if found and good */
static int load_pack(uint8_t *rom)
{
    static const char *const single[] = { "NHL94PAK:nhl94.pak", "PROGDIR:nhl94.pak", "RAM:nhl94.pak" };
    size_t cap = pack_bound();
    uint8_t *buf = malloc(cap + 1);
    if (!buf) return 0;
    void *me = (void *)CALL(SysBase, LVO_FindTask, REG(A1, 0));
    void **winptr = (void **)((UBYTE *)me + 184);
    void *saved = *winptr;
    *winptr = (void *)-1;                                 /* (no "insert volume" requester while looking) */
    LONG n = -1;
    for (unsigned i = 0; n < 0 && i < 3; i++) n = libc_read_into(single[i], buf, (ULONG)cap + 1);
    LONG a = n < 0 ? libc_read_into("NHL94PAKA:nhl94.pak.1", buf, (ULONG)cap + 1) : -1;
    *winptr = saved;
    if (n < 0 && a > 0) {                                 /* (the halves: the second disk asked for) */
        LONG b = libc_read_into("NHL94PAKB:nhl94.pak.2", buf + a, (ULONG)(cap + 1 - (size_t)a));
        n = b > 0 ? a + b : -1;
    }
    if (n < 0) { free(buf); return 0; }
    uint32_t crc = 0, tl = 0;
    const char *err = pack_load(buf, (size_t)n, rom, &crc);
    /* (the tile cache made ahead and the FM waveforms rendered ahead: kept only with Fast RAM, where they are
     * a speed aid; on a stock A1200 the 416 KB and 62 KB they take are Chip RAM the budget has not got:
     * the tiles are converted and the waveforms rendered when first used, as with a dump) */
    int fast = CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_FAST)) != 0;
    const uint8_t *t = err || !fast ? 0 : pack_tiles(buf, (size_t)n, &tl);
    if (t && (K->tiles = malloc(tl))) { memcpy((void *)K->tiles, t, tl); K->tiles_len = tl; }   /* (the tile cache's blocks made ahead: kept across power-ons) */
    const int8_t *w = err || !fast ? 0 : pack_waves(buf, (size_t)n);
    if (w && (K->waves = malloc(256 * 248))) memcpy((void *)K->waves, w, 256 * 248);   /* (the FM patches rendered already) */
    free(buf);
    if (!err && crc != ROM_CRC32) err = "made from another cartridge than the US/Europe one";
    if (err) { logf_("asset pack: %s\n", err); return 0; }
    logs("asset pack: loaded (made from the US/Europe cartridge, CRC32 9438F5DD)\n");
    return 1;
}

static const uint8_t *load_rom(const char *given)
{
    void *me = (void *)CALL(SysBase, LVO_FindTask, REG(A1, 0));
    void **winptr = (void **)((UBYTE *)me + 184);         /* pr_WindowPtr: no "insert volume" requester while looking */
    void *saved = *winptr;
    static const char *const single[] = { "NHL94ROM:nhl94.bin", "PROGDIR:nhl94.bin", "RAM:nhl94.bin" };
    if (!given && load_segs()) return NULL;              /* (the segment file first: the cartridge read as needed, K->segs) */
    uint8_t *rom = malloc(ROM_SIZE + 1);                  /* (one buffer: the halves are read straight into it) */
    if (!rom) { logs("ROM: not enough memory for 1 MB\n"); return NULL; }
    if (!given && load_pack(rom)) return rom;             /* (the asset pack first: the dump is not needed then) */
    LONG n = given ? libc_read_into(given, rom, ROM_SIZE + 1) : -1;
    *winptr = (void *)-1;
    for (unsigned i = 0; n < 0 && i < 3; i++) n = libc_read_into(single[i], rom, ROM_SIZE + 1);
    *winptr = saved;
    if (n < 0) {                                          /* the halves: DOS asks for each disk */
        logs("ROM: no nhl94.bin in NHL94ROM:, beside the program or in RAM: (copy your cartridge dump there as nhl94.bin,\n"
             "     or Cancel and run NHL94VFY INSTALL <your dump> TO <directory>); else insert the disk NHL94ROMA when asked, then NHL94ROMB\n");
        LONG a = libc_read_into("NHL94ROMA:nhl94.rom.1", rom, ROM_SIZE / 2);
        LONG b = a == ROM_SIZE / 2 ? libc_read_into("NHL94ROMB:nhl94.rom.2", rom + ROM_SIZE / 2, ROM_SIZE / 2 + 1) : -1;
        n = a == ROM_SIZE / 2 && b == ROM_SIZE / 2 ? (LONG)ROM_SIZE : -1;
    }
    if (n < 0) { logs("ROM: not found (NHL94ROM:nhl94.bin, PROGDIR:nhl94.bin, RAM:nhl94.bin, or NHL94ROMA: + NHL94ROMB:)\n"); free(rom); return NULL; }
    uint32_t c = n == (LONG)ROM_SIZE ? crc32(rom, ROM_SIZE) : 0;
    if (c != ROM_CRC32) { logf_("ROM: %ld bytes, CRC32 %08lx: not the 1 MB US/Europe NHL '94 cartridge\n", n, c); free(rom); return NULL; }
    logs("ROM: the US/Europe cartridge (CRC32 9438F5DD)\n");
    return rom;
}

/* ---- main ---------------------------------------------------------------------------------------- */

static void *open_lib(const char *name, ULONG v) { return (void *)CALL(SysBase, LVO_OpenLibrary, REG(A1, name), REG(D0, v)); }

LONG amiga_main(const char *args, LONG arglen);
LONG amiga_main(const char *args, LONG arglen)
{
    SysBase = *(void **)4;
    DOSBase = open_lib("dos.library", 36);
    if (!DOSBase) return 20;
    K = (struct keep *)CALL(SysBase, LVO_AllocMem, REG(D0, sizeof *K), REG(D1, MEMF_ANY | MEMF_CLEAR));
    size_t dsize = (size_t)(__data_end - __data_start);
    char *snap = K ? malloc(dsize + 4) : NULL;
    if (!K || !snap) { libc_write("NHL94VFY: not enough memory\n"); return 20; }
    memcpy(snap, __data_start, dsize);                    /* (before anything changes the data) */
    K->data_snap = snap;
    K->sys = SysBase;
    K->dos = DOSBase;
    K->only = -1;
    K->dbg = (volatile ULONG *)CALL(SysBase, LVO_AllocMem, REG(D0, 64), REG(D1, MEMF_CHIP | MEMF_CLEAR));   /* (a debug block for the whole run) */
    if (K->dbg) { K->dbg[0] = 0x4E484C39; K->dbg[1] = 0x34444247; }
    for (int i = 0; i < NTESTS; i++) {                    /* NHL94VFY <name>: that script alone */
        size_t n = strlen(tests[i].name);
        if ((size_t)arglen > n && !memcmp(args, tests[i].name, n) && (args[n] == '\n' || args[n] == ' ' || args[n] == '\r')) K->only = i;
    }
    K->prof_first = 1;
    K->prof_last = 0x7FFFFFFF;
    for (LONG i = 0; i + 6 <= arglen; i++)
        if (!memcmp(args + i, "INTENT", 6)) K->intent = 1;
    for (LONG i = 0; i + 5 <= arglen; i++)
        if (!memcmp(args + i, "AUDIO", 5)) { K->audio = 1; K->intent = 0; }
    for (LONG i = 0; i + 4 <= arglen; i++) {
        if (!memcmp(args + i, "SHOW", 4)) K->show = 1;
        if (i + 3 <= arglen && !memcmp(args + i, "PAL", 3)) K->pal = 1;
    }
    for (LONG i = 0; i + 4 <= arglen; i++)
        if (!memcmp(args + i, "PLAY", 4)) { K->play = K->show = K->skip = 1; K->only = 0; K->frames_max = 0x7FFFFFFF; }
    for (LONG i = 0; i + 4 <= arglen; i++)
        if (!memcmp(args + i, "SKIP", 4)) K->skip = 1;
    for (LONG i = 0; i + 5 <= arglen; i++)
        if (!memcmp(args + i, "LOGIC", 5)) K->prof_logic = 1;
    for (LONG i = 0; i + 4 <= arglen; i++)
        if (!memcmp(args + i, "DRAW", 4)) K->prof_draw = 1;
    for (LONG i = 0; i + 4 <= arglen; i++)
        if (!memcmp(args + i, "TIME", 4)) K->timing = 1;
    for (LONG i = 0; i + 6 <= arglen; i++)               /* (UNLOAD: the one-disk build's copy of this program in RAM: deleted once loaded, its memory the game's) */
        if (!memcmp(args + i, "UNLOAD", 6)) CALL(DOSBase, LVO_DeleteFile, REG(D1, "RAM:NHL94VFY"));
    if (K->show) K->intent = 0;
    for (LONG i = 0; i + 7 <= arglen; i++) {
        if (memcmp(args + i, "FRAMES ", 7)) continue;
        for (i += 7; i < arglen && args[i] >= '0' && args[i] <= '9'; i++) K->frames_max = K->frames_max * 10 + (args[i] - '0');
        break;
    }
    for (LONG i = 0; i + 7 <= arglen; i++) {
        if (memcmp(args + i, "PROFILE", 7)) continue;
        K->profile = 1;
        long v[2] = { 0, 0 };                             /* PROFILE FIRST LAST: those passes only */
        int n = 0;
        for (i += 7; i < arglen && n < 2; n++) {
            while (i < arglen && args[i] == ' ') i++;
            if (i >= arglen || args[i] < '0' || args[i] > '9') break;
            while (i < arglen && args[i] >= '0' && args[i] <= '9') v[n] = v[n] * 10 + (args[i++] - '0');
        }
        if (n == 2) { K->prof_first = v[0]; K->prof_last = v[1]; }
        break;
    }
    logs("NHL94VFY " NHL94AGA_VERSION " " NHL94AGA_COMMIT " (P5: the game's logic on this Amiga, checked against the reference)\n");
    UWORD attn = EXEC_ATTNFLAGS(SysBase);
    logf_("Kickstart %u.%u, CPU %s, chip free %lu KB, other free %lu KB\n", EXEC_VERSION(SysBase), EXEC_SOFTVER(SysBase),
          attn & AFF_68040 ? "68040+" : attn & AFF_68030 ? "68030" : attn & AFF_68020 ? "68020" : "68000/010",
          CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_CHIP)) >> 10, CALL(SysBase, LVO_AvailMem, REG(D1, MEMF_FAST)) >> 10);
    LONG rc = 20;
    void *port = (void *)CALL(SysBase, LVO_CreateMsgPort);
    void *io = port ? (void *)CALL(SysBase, LVO_CreateIORequest, REG(A0, port), REG(D0, 40)) : NULL;
    if (!io || CALL(SysBase, LVO_OpenDevice, REG(A0, "timer.device"), REG(D0, 2), REG(A1, io), REG(D1, 0)) != 0) {
        logs("timer.device would not open\n");
    } else {
        K->timer = *(void **)((UBYTE *)io + 20);          /* io_Device */
        ULONG ev[2];
        K->eclock_hz = CALL(K->timer, LVO_ReadEClock, REG(A0, ev));
        logf_("E clock %lu Hz\n", K->eclock_hz);
        static char install_from[128], install_to[128];
        int install = 0;
        for (LONG i = 0; i + 8 <= arglen; i++) {          /* NHL94VFY INSTALL <rom file> [TO <directory>] (P4) */
            if (memcmp(args + i, "INSTALL ", 8)) continue;
            install = 1;
            LONG j = i + 8, n = 0;
            while (j < arglen && args[j] == ' ') j++;
            while (j < arglen && args[j] != ' ' && args[j] != '\n' && n < 127) install_from[n++] = args[j++];
            install_from[n] = 0;
            while (j < arglen && args[j] == ' ') j++;
            if (j + 3 <= arglen && !memcmp(args + j, "TO ", 3)) {
                j += 3; n = 0;
                while (j < arglen && args[j] == ' ') j++;
                while (j < arglen && args[j] != ' ' && args[j] != '\n' && n < 120) install_to[n++] = args[j++];
                install_to[n] = 0;
            }
            break;
        }
        memlog("before the cartridge");
        K->rom = load_rom(install ? install_from : 0);
        memlog("after the cartridge");
        if (install) {                                    /* the cartridge checked, then where the game looks for it */
            rc = 10;
            if (!K->rom) logs("INSTALL: nothing written\n");
            else {                                        /* the asset pack made of it, written where the game looks for it */
                uint8_t *pk = malloc(pack_bound());
                size_t pn = pk ? pack_make(K->rom, pk) : 0;
                if (!pk) logs("INSTALL: not enough memory for the asset pack\n");
                else if (install_to[0]) {
                    char to[160];
                    size_t l = strlen(install_to);
                    libc_format(to, sizeof to, "%s%snhl94.pak", install_to, l && (install_to[l - 1] == ':' || install_to[l - 1] == '/') ? "" : "/");
                    if (libc_save(to, pk, (ULONG)pn)) { logf_("INSTALL: the asset pack written to %s (assign NHL94PAK: to it, or keep it beside NHL94VFY); your dump is not needed to play\n", to); rc = 0; }
                    else logf_("INSTALL: could not write %s\n", to);
                } else {
                    logs("INSTALL: two floppies formatted with the names NHL94PAKA and NHL94PAKB (FORMAT DRIVE DF0: NAME NHL94PAKA), insert each when asked\n");
                    ULONG half = (ULONG)pn / 2;
                    if (libc_save("NHL94PAKA:nhl94.pak.1", pk, half) && libc_save("NHL94PAKB:nhl94.pak.2", pk + half, (ULONG)pn - half)) {
                        logs("INSTALL: both halves of the asset pack written; your dump is not needed to play\n");
                        rc = 0;
                    } else logs("INSTALL: a half could not be written\n");
                }
                free(pk);
            }
            free((void *)K->rom);
            K->rom = NULL;
        }
        void *stack = K->rom || K->segs ? malloc(65536) : NULL;
        if (stack) {
            call_with_stack(run_tests, stack, (char *)stack + 65536);
            free(stack);
            long bad = 0, ran = 0, noref = 0;
            for (int i = 0; i < NTESTS; i++) { bad += K->r[i].bad; if (K->r[i].frames) ran++; noref += K->r[i].noref; }
            const char *gate = K->show ? "A-DISPLAY-PLANES" : K->audio ? "A-AUDIO-CMD" : K->intent ? "A-DISPLAY-INTENT" : "A-LOGIC";
            if (noref) logf_("%s: checked on the host (%ld scripts' hashes written beside the program)\n", gate, noref);
            else logf_("%s: %s (%ld scripts, %ld differing %s)\n", gate, bad || !ran ? "FAIL" : "PASS", ran, bad, K->intent || K->show || K->audio ? "passes" : "frames");
            rc = bad || !ran ? 10 : 0;
        }
        if (K->segs) logf_("cartridge segments: %lu read from the disk, %lu freed again, at most %lu KB kept\n",
                           (unsigned long)K->segs->loads, (unsigned long)K->segs->freed, (unsigned long)(K->segs->peak >> 10));
        free((void *)K->rom);
        CALL(SysBase, LVO_CloseDevice, REG(A1, io));
    }
    if (io) CALL(SysBase, LVO_DeleteIORequest, REG(A0, io));
    if (port) CALL(SysBase, LVO_DeleteMsgPort, REG(A0, port));
    if (K->dbg) K->dbg[5] = 20;
    if (!libc_save("PROGDIR:NHL94VFY.log", K->log, K->loglen)) libc_save("RAM:NHL94VFY.log", K->log, K->loglen);
    if (K->dbg) K->dbg[5] = 21;
    free(snap);
    if (K->dbg) CALL(SysBase, LVO_FreeMem, REG(A1, K->dbg), REG(D0, 64));   /* (its words stay readable in a memory dump) */
    CALL(SysBase, LVO_FreeMem, REG(A1, K), REG(D0, sizeof *K));
    CALL(SysBase, LVO_CloseLibrary, REG(A1, DOSBase));
    return rc;
}
