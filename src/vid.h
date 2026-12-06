/* The game's display requests as whole operations (amiga/notes/native_plan.md, stage N1): what each one
 * does, not the video chip's command protocol. The defaults (src/vid.c, weak) send them as the cartridge
 * did, through hal.h's ports, for the reference build; the Amiga build gives its own, straight to its
 * display (amiga/host/hal_core.c). Each leaves the game's work RAM as the original sequence did: the
 * callers keep their own RAM writes (dmaram, disflags) and the interrupt mask changes. */
#ifndef VID_H
#define VID_H
#include <stdint.h>

void vid_upload(uint32_t src, uint16_t words, uint16_t vram);   /* words from a 68000 address (cartridge or work RAM) to VRAM */
void vid_copy(uint16_t words, uint16_t dst, uint16_t src);      /* VRAM to VRAM, byte by byte */
void vid_fill(uint16_t vram, uint16_t pairs, uint32_t pair);    /* pairs of words, the same pair each time */
void vid_palette_set(int i, uint16_t colour);                   /* colour RAM entry i (0-63) */
uint16_t vid_palette_get(int i);
void vid_palette_all(void);                                     /* all 64 of palfadenew, as CopyPaletteToCRAM */
void vid_vscroll(int plane, uint16_t y);                        /* a plane's (A 0, B 1) whole-screen vertical scroll */
void vid_mode(int wide);                                        /* 40 columns (1) or 32 (0): no interlace, no shadow */
void vid_window(int x, int y);                                  /* the window plane's split (the chip's values; -1: x left as it is) */
void vid_scroll_mode(int h, int v);                             /* h: 0 whole screen, 2 by cells, 3 by lines; v: 0 whole, 1 by columns */
void vid_hscroll_table(uint16_t vram);                          /* where the horizontal scroll table is */
void vid_write(uint16_t vram, const uint16_t *w, uint16_t n);  /* n words to VRAM from vram up (a row of map cells) */
void vid_write_fill(uint16_t vram, uint32_t n, uint16_t w);     /* n of the same word (65536 at most) */
void vid_write32(uint16_t vram, uint32_t v);                    /* two words, as one long */
void vid_clear_vram(void);                                      /* all of VRAM 0 (the increment 2) */
void vid_layout(int wide_map, uint16_t a, uint16_t b, uint16_t win, uint16_t sprites, uint16_t hscroll);   /* display on, the maps 64 (128 if wide_map) x 32, where each table is */
void vid_border(int colour);                                    /* the backdrop colour's index */
const uint8_t *vid_power_on(const uint8_t *t);                  /* SegaInit's: the 24 registers from t, then its VRAM fill -> past them */
const uint8_t *vid_power_on_clear(const uint8_t *t);            /* SegaInit's: display off, CRAM and VSRAM cleared (t: its three commands) -> past them */
void vid_all_red(void);                                         /* the checksum's failure screen */
#endif
