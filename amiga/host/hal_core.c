/* src/hal.h for the Amiga port: the game's hardware requests answered the way the reference host
 * build answers them (native/hal_native.c over pulseman, in its golden-run mode), so that the same
 * pad input gives the same work RAM after every pass (gate A-LOGIC, PROMPT.md 3.1).
 *
 * This file is portable C with no Amiga or host calls. It is linked into the Amiga program and into
 * amiga/tools/halcheck (an x86 build that checks it against out/golden, frame by frame). What it
 * keeps is only what the game reads back, or what the backends need to know about a request:
 *
 *   the VDP's request state: its 24 registers, the command latch (code, address, the half-written
 *     flag), the palette (CRAM, which the game reads back for its fades), VSRAM and the last four
 *     data words. VRAM bytes are handed to the display backend as the game writes them
 *     (plat_vram_byte); nothing here draws or keeps a picture (PROMPT.md section 4);
 *   the I/O chip's registers (pads through TH select, the 4 Way Play adaptor, the version byte);
 *   the Z80's RAM as a mailbox: the bytes the game writes, its command marked done when the game
 *     releases the bus (the sound backend's input, plat_sound_command). No Z80 code runs;
 *   battery save RAM (8 KB, $FF at power on);
 *   the 68000's interrupt mask;
 *   the HV counter: the golden runs' stand-in (native/main.c golden_hv: 97 pixels on at each read
 *     from the start of the frame's wait, in a 342 or 420 pixel line and a 262-line frame). It is the
 *     game's random source (amiga/notes/hal_map.md, decision D-9). */
#include <string.h>
#include "game.h"
#include "hal.h"
#include "mem.h"
#include "hal_core.h"
#include "vid.h"

struct core core;

/* ---- power on (native_power_on, mdrt_vdp_init, mdrt_pads_init, mdrt_sram_init) ---------------- */

void core_power_on(int pal)
{
    memset(&core, 0, sizeof core);
    core.pal = pal ? 1 : 0;
    core.sr = 0x2700;
    core.io[0] = (uint8_t)(0x80 | (pal ? 0x40 : 0) | 0x20);   /* overseas, no expansion unit */
    core.io[7] = 0xFF;
    core.io[10] = 0xFF;
    core.io[13] = 0xFB;
    memset(core.sram, 0xFF, sizeof core.sram);
    elapsed = 0;
    assign_d2 = ASSIGN_D2_START;
    le_player = le_attr = 0;
}

/* ---- the VDP's requests ---------------------------------------------------------------------- */

int core_vdp_width(void) { return (core.reg[12] & 0x81) ? 320 : 256; }

/* the bytes at a 68000 address as one run the DMA can copy in a block: the cartridge's (as stored), or
 * work RAM's where the machine is big-endian (struct g at the 68000's offsets, src/ram.c); NULL
 * elsewhere (a little-endian host's RAM, art past the cartridge), which goes word by word */
static const uint8_t *dma_source(uint32_t a, uint32_t *bytes_left)
{
    a &= 0xFFFFFF;
    if (a < ROM_SIZE) { const uint8_t *p = rom_ptr(a); *bytes_left = rom_contig(a); return p; }   /* (to its segment's end: amiga/tools/mem_be.py) */
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    if (a >= 0xFF0000) { *bytes_left = 0x1000000 - a; return (const uint8_t *)&g + (a & 0xFFFF); }
#endif
    return 0;
}

/* the game's notes of its sprite table's art (src/hal.h hal_sprite_art), handed to the display when
 * the table is sent (a DMA into the sprite table's place) */
static uint32_t art_tiles[80];
static uint16_t art_tw[80];
void hal_sprite_art(uint16_t slot, uint32_t tiles, uint16_t tile_word) { if (slot < 80) { art_tiles[slot] = tiles; art_tw[slot] = tile_word; } }
int hal_skipping;                                         /* (the game in a screen the platform may pass over: verify.c's PLAY) */
void hal_skippable(int on) { hal_skipping = on; }
void hal_sprite_art_clear(void) { memset(art_tiles, 0, sizeof art_tiles); }

#ifdef HAL_TRACE                                          /* (amiga/tools/halcheck.c HALCHECK_VTRACE: who writes VRAM, and how) */
const void *hal_trace_caller, *hal_trace_up[2];           /* (the call site, and the two above it: a build with frame pointers) */
int hal_trace_dma;
#define TRACE_CALLER() (hal_trace_caller = __builtin_return_address(0), hal_trace_up[0] = __builtin_return_address(1), hal_trace_up[1] = __builtin_return_address(2))
#define TRACE_DMA(on) (hal_trace_dma = (on))
#else
#define TRACE_CALLER() ((void)0)
#define TRACE_DMA(on) ((void)0)
#endif

/* ---- src/vid.h: the display's operations (stage N1b, amiga/notes/native_plan.md) ----------------------
 * Each goes straight to the display (plat_*): no command latch, no FIFO, no transfer through ports. What the
 * display reads of the settings (the maps' places, mode, window, scroll mode: kept as the register values
 * the display backend takes) is kept as the operation leaves it, with the colours and the vertical scroll
 * the fades read back. */
static inline void reg_put(int r, uint8_t v) { core.reg[r] = v; plat_reg(r, v); core.inc = core.reg[15]; }

static void vram_word(uint16_t a, uint16_t w)           /* a word as the chip stores it: an odd address swaps the bytes */
{
    if (!(a & 1)) { plat_vram_word(a, w); return; }
    a &= 0xFFFE;
    plat_vram_byte(a, (uint8_t)w);
    plat_vram_byte((uint16_t)(a + 1), (uint8_t)(w >> 8));
}

void vid_upload(uint32_t src, uint16_t words, uint16_t vram)
{
    TRACE_CALLER();
    TRACE_DMA(1);
    uint32_t s = src >> 1, n = words ? words : 0x10000u;
    uint32_t bank = (s >> 16 & 0x7F) << 17, a = (s & 0xFFFF) << 1;
    uint16_t addr = vram;
    core.dmas++;
    uint32_t sat = (uint32_t)(core.reg[5] & 0x7F) << 9;
    if (addr < sat + 640 && addr + 2 * n > sat) plat_sprite_art(art_tiles, art_tw);   /* (into the sprite table's place: its art notes go with it) */
    while (n) {
        uint32_t avail = 0;
        const uint8_t *p = !(addr & 1) ? dma_source(bank | a, &avail) : 0;
        if (p) {
            uint32_t w = n;
            if (w > (0x20000 - a) / 2) w = (0x20000 - a) / 2;          /* (the source wraps in its bank) */
            if (w > avail / 2) w = avail / 2;
            if (w > (0x10000u - addr) / 2) w = (0x10000u - addr) / 2;   /* (VRAM wraps) */
            if (w) {
                uint32_t from = (bank | a) & 0xFFFFFF;
                plat_vram_block(addr, p, w, from < ROM_SIZE ? from : ~0u);
                addr = (uint16_t)(addr + 2 * w);
                a = (a + 2 * w) & 0x1FFFF;
                n -= w;
                core.dma_blocks++;
                continue;
            }
        }
        vram_word(addr, (uint16_t)(m8(bank | a) << 8 | m8(bank | (a + 1))));
        a = (a + 2) & 0x1FFFF;
        addr = (uint16_t)(addr + 2);
        n--;
    }
    TRACE_DMA(0);
    uint16_t end = (uint16_t)(s + words);                 /* (the registers as the chip's transfer leaves them) */
    core.reg[19] = core.reg[20] = 0;
    core.reg[21] = (uint8_t)end; core.reg[22] = (uint8_t)(end >> 8); core.reg[23] = (uint8_t)((s >> 16) & 0x7F);
    reg_put(15, 2);
    reg_put(1, 0x64);
    if ((int32_t)src < 0) vram_word(vram, m16(src));      /* (from RAM: the first word again, as the game does) */
}

void vid_copy(uint16_t words, uint16_t dst, uint16_t src)
{
    TRACE_CALLER();
    uint32_t n = words ? words : 0x10000u;
    core.copies++;
    plat_vram_copy(dst, src, n, 1);                       /* byte k from (src + k) ^ 1 to (dst + k) ^ 1 */
    uint16_t end = (uint16_t)(src + words);
    core.reg[19] = core.reg[20] = 0;
    core.reg[21] = (uint8_t)end; core.reg[22] = (uint8_t)(end >> 8); core.reg[23] = 0xC0;
    reg_put(1, 0x64);
    reg_put(15, 2);
}

/* words to VRAM from a, a step of the auto-increment each (2 nearly always): a run at an even address
 * with a step of 2 goes to the display as one block (its bytes as stored: high first) */
static uint8_t run_bytes[2 * 256];
static uint16_t put_words(uint16_t a, const uint16_t *w, uint32_t n, int same)
{
    uint16_t inc = core.inc;
    if (inc == 2 && !(a & 1)) {
        while (n) {
            uint32_t m = n > 256 ? 256 : n;
            if (m > (0x10000u - a) / 2) m = (0x10000u - a) / 2;   /* (VRAM wraps) */
            if (!m) m = 1;
            for (uint32_t k = 0; k < m; k++) { uint16_t v = same ? w[0] : w[k]; run_bytes[2 * k] = (uint8_t)(v >> 8); run_bytes[2 * k + 1] = (uint8_t)v; }
            if (m == 1) plat_vram_word(a, same ? w[0] : w[0]);
            else plat_vram_block(a, run_bytes, m, ~0u);
            if (!same) w += m;
            a = (uint16_t)(a + 2 * m);
            n -= m;
        }
        return a;
    }
    for (uint32_t k = 0; k < n; k++, a = (uint16_t)(a + inc)) vram_word(a, same ? w[0] : w[k]);
    return a;
}
void vid_write(uint16_t vram, const uint16_t *w, uint16_t n) { TRACE_CALLER(); put_words(vram, w, n, 0); }
void vid_write_fill(uint16_t vram, uint32_t n, uint16_t w) { TRACE_CALLER(); put_words(vram, &w, n, 1); }
void vid_fill(uint16_t vram, uint16_t pairs, uint32_t pair)
{
    TRACE_CALLER();
    uint16_t two[2] = { (uint16_t)(pair >> 16), (uint16_t)pair };
    while (pairs--) vram = put_words(vram, two, 2, 0);
}
void vid_write32(uint16_t vram, uint32_t v)
{
    TRACE_CALLER();
    uint16_t inc = core.inc;
    if (!((vram | inc) & 1) && inc == 2) { plat_vram_long(vram, v); return; }
    vram_word(vram, (uint16_t)(v >> 16));
    vram_word((uint16_t)(vram + inc), (uint16_t)v);
}
void vid_clear_vram(void)
{
    TRACE_CALLER();
    reg_put(15, 2);
    static const uint8_t zero[2048];
    for (uint32_t a = 0; a < 0x10000; a += sizeof zero) plat_vram_block((uint16_t)a, zero, sizeof zero / 2, ~0u);   /* (as blocks: the display skips what is 0 already) */
}

void vid_palette_set(int i, uint16_t colour) { i &= 0x3F; core.cram[i] = colour & 0x0EEE; plat_cram(i, core.cram[i]); }
uint16_t vid_palette_get(int i) { return core.cram[i & 0x3F]; }
void vid_palette_all(void) { for (int i = 0; i < 0x40; i++) vid_palette_set(i, g.palfadenew[i]); }
void vid_vscroll(int plane, uint16_t y) { TRACE_CALLER(); core.vsram[plane & 1] = y & 0x07FF; plat_vsram(plane & 1, core.vsram[plane & 1]); }

void vid_mode(int wide) { reg_put(12, wide ? 0x81 : 0); }
void vid_window(int x, int y) { if (x >= 0) reg_put(17, (uint8_t)x); reg_put(18, (uint8_t)y); }
void vid_scroll_mode(int h, int v) { reg_put(11, (uint8_t)(v << 2 | h)); }
void vid_hscroll_table(uint16_t vram) { reg_put(13, (uint8_t)(vram >> 10)); }
void vid_border(int colour) { reg_put(7, (uint8_t)colour); }
/* the cartridge's power-on (SegaInit) and its checksum's failure screen, as the chip would take them */
static void regs_end_transfer(void)                       /* (a transfer's end: its length to the source) */
{
    uint16_t end = (uint16_t)(core.reg[21] + (core.reg[22] << 8) + core.reg[19] + (core.reg[20] << 8));
    core.reg[21] = (uint8_t)end; core.reg[22] = (uint8_t)(end >> 8);
    core.reg[19] = core.reg[20] = 0;
}
__attribute__((noinline)) const uint8_t *vid_power_on(const uint8_t *t)
{
    for (int r = 0; r < 24; r++) reg_put(r, *t++);
    uint32_t cmd = rd32(t); t += 4;                       /* a VRAM fill: its first word, then the rest by the fill */
    uint16_t a = (uint16_t)((cmd >> 16 & 0x3FFF) | (cmd & 3) << 14);
    uint32_t n = (uint32_t)(core.reg[20] << 8 | core.reg[19]);
    vram_word(a, 0);
    a = (uint16_t)(a + core.inc);
    if ((cmd & 0x80) && (core.reg[1] & 0x10) && (core.reg[23] >> 6) == 2) { plat_vram_fill(a, 0, n ? n : 0x10000, core.reg[15]); regs_end_transfer(); }
    return t;
}
__attribute__((noinline)) const uint8_t *vid_power_on_clear(const uint8_t *t)
{
    uint32_t cmd = rd32(t); t += 4;                       /* two register writes */
    for (int h = 16; h >= 0; h -= 16) { uint16_t w = (uint16_t)(cmd >> h); if ((w & 0xC000) == 0x8000 && ((w >> 8) & 0x1F) < 24) reg_put((w >> 8) & 0x1F, (uint8_t)w); }
    t += 8;                                               /* (CRAM, then VSRAM: all 0) */
    for (int i = 0; i < 64; i++) vid_palette_set(i, 0);
    for (int i = 0; i < 40; i++) { core.vsram[i] = 0; plat_vsram(i, 0); }
    return t;
}
__attribute__((noinline)) void vid_all_red(void)
{
    reg_put(15, 2); reg_put(0, 4); reg_put(7, 0); reg_put(1, 0x44);
    for (int i = 0; i < 64; i++) vid_palette_set(i, 0x0E);
}

void vid_layout(int wide_map, uint16_t a, uint16_t b, uint16_t win, uint16_t sprites, uint16_t hscroll)
{
    reg_put(0, 0x04);
    reg_put(1, 0x64);
    reg_put(16, wide_map ? 3 : 1);
    reg_put(2, (uint8_t)((a >> 10) & 0x38));
    reg_put(4, (uint8_t)(b >> 13));
    reg_put(3, (uint8_t)((win >> 10) & 0x3E));
    reg_put(5, (uint8_t)(sprites >> 9));
    reg_put(13, (uint8_t)(hscroll >> 10));
}

/* the chip's ports: nothing in the game uses them now (every display request is a src/vid.h operation);
 * kept for hal.h, counted, and ignored */
void vdp_ctrl16(uint16_t v) { (void)v; core.port_uses++; }
void vdp_ctrl(uint32_t v) { (void)v; core.port_uses++; }
void vdp_data(uint16_t v) { (void)v; core.port_uses++; }
void vdp_data32(uint32_t v) { (void)v; core.port_uses++; }
uint16_t vdp_read(void) { core.port_uses++; return 0; }

uint16_t vdp_status(void)
{
    uint16_t s = (uint16_t)(0x3400 | 0x0200 | core.pal);
    if (core.vblank || !(core.reg[1] & 0x40)) s |= 0x0008;
    return s;
}

/* the HV counter: the golden runs' stand-in (native/main.c golden_hv) */
uint16_t vdp_hv16(void)
{
    uint32_t width = core_vdp_width() == 320 ? 420 : 342, lines = core.pal ? 313 : 262;
    core.beam += 97;
    uint32_t line = (224 + core.beam / width) % lines, h = core.beam % width;
    return (uint16_t)((line & 0xFF) << 8 | (h >> 1));
}
uint8_t vdp_hv8(void) { return (uint8_t)(vdp_hv16() >> 8); }

/* ---- the I/O chip: pads, the 4 Way Play adaptor, the version byte (mdrt pad.c) ---------------- */

static int th(int port) { return (core.io[4 + port] & 0x40) ? (core.io[1 + port] >> 6) & 1 : 1; }

static uint8_t lines3(uint16_t b, int t)
{
    uint8_t d = (uint8_t)((t << 6) | 0x3F);
    if (t) return (uint8_t)(d & ~(b & 0x3F));                                /* ?1CBRLDU */
    return (uint8_t)(d & ~(((b >> 2) & 0x30) | (b & 0x03) | 0x0C));          /* ?0SA00DU */
}

static uint8_t pad_lines(int port)
{
    int t = th(port);
    if (core.four_way) {
        if (port == 1) return 0x7F;
        uint8_t sel = core.io[2] & core.io[5];
        if (sel & 0x40) return (uint8_t)((t << 6) | 0x3C);
        return lines3(core.buttons[(sel >> 4) & 3], t);
    }
    return lines3(core.buttons[port], t);
}

static uint8_t io_read(uint32_t addr)
{
    int r = (int)((addr & 0x1F) >> 1);
    if (r >= 1 && r <= 3) {
        uint8_t mask = (uint8_t)(0x80 | core.io[r + 3]);
        uint8_t lines = r <= 2 ? pad_lines(r - 1) : 0x7F;
        return (uint8_t)((core.io[r] & mask) | (lines & ~mask));
    }
    return core.io[r & 15];
}

uint8_t pad_read(uint32_t port) { return io_read(port); }
void pad_write(uint32_t port, uint8_t v)
{
    int r = (int)((port & 0x1F) >> 1);
    if (r == 0) return;
    core.io[r & 15] = v;
}
static uint16_t io16(uint32_t addr) { uint8_t b = io_read(addr | 1); return (uint16_t)(b << 8 | b); }
uint16_t io_read16(uint32_t addr) { return io16(addr); }
uint32_t io_read32(uint32_t addr) { return (uint32_t)io16(addr) << 16 | io16(addr + 2); }
void tmss_write(uint32_t v) { (void)v; }

/* ---- the Z80's RAM, a mailbox ---------------------------------------------------------------- */

void z80_busreq(uint16_t v)
{
    /* the bus given back with the relay's jump target ($96-$97) moved off its streaming loop ($7D):
     * $D1 runs a command (the buffer at $02), $29 starts the relay again (and the PCM sample its
     * pointers at $23-$28 name). The sound backend takes it, and the target is back at $7D, as the Z80
     * leaves it when it is done (src/z80.c's header) */
    if (v == 0 && core.z80_running && core.z80[0x97] == 0 && core.z80[0x96] != 0x7D) {
        uint8_t what = core.z80[0x96];
        if (what == 0xD1) { plat_sound_command(core.z80); core.commands++; }
        else if (what == 0x29) { plat_sound_restart(core.z80); core.restarts++; }
        else core.odd_targets++;
        core.z80[0x96] = 0x7D;
    }
}
uint8_t z80_busack(void) { return 0; }                    /* granted at once */
void z80_reset(uint16_t v)
{
    core.z80_running = v != 0;
    plat_sound_reset(core.z80_running);
}
uint8_t z80_ram_read8(uint16_t off) { return core.z80[off & 0x1FFF]; }
void z80_ram_write8(uint16_t off, uint8_t v) { core.z80[off & 0x1FFF] = v; }
void psg_write(uint8_t v) { plat_psg(v); }

/* ---- save RAM: the bytes on the odd addresses ------------------------------------------------- */

uint8_t sram_read8(uint32_t off) { uint32_t i = (off | 1) >> 1; return i < sizeof core.sram ? core.sram[i] : 0xFF; }
void sram_write16(uint32_t off, uint16_t v)
{
    uint32_t i = (off | 1) >> 1;
    if (i < sizeof core.sram) { core.sram[i] = (uint8_t)v; core.sram_dirty = 1; }
}

/* ---- the interrupt mask ---------------------------------------------------------------------- */

uint16_t cpu_get_sr(void) { return core.sr; }
void cpu_set_sr(uint16_t sr) { core.sr = sr; }

/* ---- the frame's end (hal_native.c vblank, mdrt_wait_vblank) ---------------------------------- */

void hal_wait_vblank(void)
{
    core.frames++;
    plat_frame_done(core.frames);                         /* the pass is over: hash, pace, present */
    core.beam = 0;                                        /* (the beam starts again at the handshake) */
    for (int p = 0; p < 4; p++) core.buttons[p] = plat_buttons(p, core.handshakes);
    core.handshakes++;
    core.vblank = 1;
    if (core.reg[1] & 0x20) {                             /* the vblank interrupt */
        core.in_vblank = 1;
        call68k(g.VBint);
        core.in_vblank = 0;
    }
    core.vblank = 0;
}
