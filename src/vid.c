/* src/vid.h sent through the video chip's ports, as middle94.asm did (the reference build's way).
 * Weak: a platform with its own display gives its own (the Amiga's: amiga/host/hal_core.c). */
#include "game.h"
#include "hal.h"
#include "symbols_gen.h"
#include "vid.h"

static uint32_t vram_write_cmd(uint16_t a) { return (uint32_t)(0x4000 | (a & 0x3FFF)) << 16 | (a >> 14); }

/* DoDMA's .nd, the chip's part (the caller holds the Z80's bus and the interrupt mask) */
__attribute__((weak)) void vid_upload(uint32_t src, uint16_t words, uint16_t vram)
{
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x54);
    vdp_ctrl16(SYM_VDPR_AUTOINC + 0x02);
    vdp_ctrl16((uint16_t)(0x9300 | (words & 0xFF)));
    vdp_ctrl16((uint16_t)(0x9400 | (words >> 8)));
    uint32_t s = src >> 1;
    vdp_ctrl16((uint16_t)(0x9500 | (s & 0xFF)));
    vdp_ctrl16((uint16_t)(0x9600 | ((s >> 8) & 0xFF)));
    vdp_ctrl16((uint16_t)(SYM_VDPR_DMASRCH | ((s >> 16) & 0x7F)));
    uint32_t cmd = (uint32_t)(vram >> 14) << 16 | (vram & 0x3FFF) | 0x804000;
    vdp_ctrl16((uint16_t)cmd);
    vdp_ctrl16((uint16_t)(cmd >> 16));
    while (vdp_status() & 2) {}
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x64);
    if ((int32_t)src < 0) {                               /* (from RAM: the first word again by hand, the DMA bug) */
        vdp_ctrl(vram_write_cmd(vram));
        vdp_data(m16(src));
    }
}

/* DoDMA_nd2, the chip's part */
__attribute__((weak)) void vid_copy(uint16_t words, uint16_t dst, uint16_t src)
{
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x54);
    vdp_ctrl16(SYM_VDPR_AUTOINC + 0x01);
    vdp_ctrl16((uint16_t)(0x9300 | (words & 0xFF)));
    vdp_ctrl16((uint16_t)(0x9400 | (words >> 8)));
    vdp_ctrl16((uint16_t)(0x9500 | (src & 0xFF)));
    vdp_ctrl16((uint16_t)(0x9600 | (src >> 8)));
    vdp_ctrl16(SYM_VDPR_DMASRCH + 0xC0);
    uint32_t cmd = (uint32_t)(dst & 0x3FFF) << 16 | (dst >> 14) | 0xC0;
    vdp_ctrl16((uint16_t)(cmd >> 16));
    vdp_ctrl16((uint16_t)cmd);
    while (vdp_status() & 2) {}
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x64);
    vdp_ctrl16(SYM_VDPR_AUTOINC + 0x02);
}

__attribute__((weak)) void vid_fill(uint16_t vram, uint16_t pairs, uint32_t pair)
{
    vdp_ctrl(vram_write_cmd(vram));
    while (pairs--) { vdp_data((uint16_t)(pair >> 16)); vdp_data((uint16_t)pair); }
}

__attribute__((weak)) void vid_palette_set(int i, uint16_t colour)
{
    vdp_ctrl((uint32_t)(0xC000 | (2 * i)) << 16);
    vdp_data(colour);
}
__attribute__((weak)) uint16_t vid_palette_get(int i)
{
    vdp_ctrl((uint32_t)(2 * i) << 16 | 0x20);
    return vdp_read();
}
__attribute__((weak)) void vid_palette_all(void)
{
    vdp_ctrl(CRAM_W);
    for (int i = 0; i < 0x40; i += 2) vdp_data32((uint32_t)g.palfadenew[i] << 16 | g.palfadenew[i + 1]);
}

__attribute__((weak)) void vid_vscroll(int plane, uint16_t y)
{
    vdp_ctrl(VSRAM_W + ((uint32_t)(2 * plane) << 16));
    vdp_data(y);
}

__attribute__((weak)) void vid_mode(int wide) { vdp_ctrl16((uint16_t)(SYM_VDPR_MODE4 + (wide ? 0x81 : 0))); }
__attribute__((weak)) void vid_window(int x, int y)
{
    if (x >= 0) vdp_ctrl16((uint16_t)(SYM_VDPR_WINX + x));
    vdp_ctrl16((uint16_t)(SYM_VDPR_WINY + y));
}
__attribute__((weak)) void vid_scroll_mode(int h, int v) { vdp_ctrl16((uint16_t)(SYM_VDPR_MODE3 + (v << 2 | h))); }
__attribute__((weak)) void vid_hscroll_table(uint16_t vram) { vdp_ctrl16((uint16_t)(SYM_VDPR_HSCROLL | vram >> 10)); }

__attribute__((weak)) void vid_write(uint16_t vram, const uint16_t *w, uint16_t n)
{
    vdp_ctrl(vram_write_cmd(vram));
    for (uint16_t i = 0; i < n; i++) vdp_data(w[i]);
}
__attribute__((weak)) void vid_write_fill(uint16_t vram, uint32_t n, uint16_t w)
{
    vdp_ctrl(vram_write_cmd(vram));
    while (n--) vdp_data(w);
}
__attribute__((weak)) void vid_write32(uint16_t vram, uint32_t v)
{
    vdp_ctrl(vram_write_cmd(vram));
    vdp_data32(v);
}
__attribute__((weak)) void vid_clear_vram(void)
{
    vdp_ctrl16(SYM_VDPR_AUTOINC + 0x02);
    vdp_ctrl(vram_write_cmd(0));
    for (int i = 0; i < 0x4000; i++) vdp_data32(0);
}
__attribute__((weak)) void vid_layout(int wide_map, uint16_t a, uint16_t b, uint16_t win, uint16_t sprites, uint16_t hscroll)
{
    vdp_ctrl16(SYM_VDPR_MODE1 + 0x04);
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x64);
    vdp_ctrl16(wide_map ? 0x9003 : 0x9001);
    vdp_ctrl16((uint16_t)(0x8200 | ((a >> 8 >> 2) & 0x38)));
    vdp_ctrl16((uint16_t)(0x8400 | (b >> 8 >> 5)));
    vdp_ctrl16((uint16_t)(0x8300 | ((win >> 8 >> 2) & 0x3E)));
    vdp_ctrl16((uint16_t)(0x8500 | (sprites >> 8 >> 1)));
    vdp_ctrl16((uint16_t)(0x8D00 | (hscroll >> 8 >> 2)));
}
__attribute__((weak)) void vid_border(int colour) { vdp_ctrl16((uint16_t)(SYM_VDPR_BGCOL + colour)); }

__attribute__((weak)) const uint8_t *vid_power_on(const uint8_t *t)
{
    for (int r = 0; r < 24; r++) vdp_ctrl16((uint16_t)(0x8000 | r << 8 | *t++));
    vdp_ctrl(rd32(t)); t += 4;                            /* VRAM fill from 0, $FFFF bytes */
    vdp_data(0);
    return t;
}
__attribute__((weak)) const uint8_t *vid_power_on_clear(const uint8_t *t)
{
    vdp_ctrl(rd32(t)); t += 4;                            /* reg 1 = 4 (display off), reg 15 = 2 */
    vdp_ctrl(rd32(t)); t += 4;                            /* CRAM */
    for (int i = 0; i < 32; i++) vdp_data32(0);
    vdp_ctrl(rd32(t)); t += 4;                            /* VSRAM */
    for (int i = 0; i < 20; i++) vdp_data32(0);
    return t;
}
__attribute__((weak)) void vid_all_red(void)
{
    vdp_ctrl16(SYM_VDPR_AUTOINC + 2);
    vdp_ctrl16(SYM_VDPR_MODE1 + 4);
    vdp_ctrl16(SYM_VDPR_BGCOL);
    vdp_ctrl16(SYM_VDPR_MODE2 + 0x44);                    /* display on, no interrupt */
    vdp_ctrl16(0xC000);                                   /* CRAM, colour 0 */
    for (int i = 0; i < 64; i++) vdp_data(0xE);
}
