# The native Amiga game (the owner's directive, 2026-12-06)

The owner's words: no Mega Drive emulation of any kind in the game; 100% native Amiga hardware; the graphics
and the sound in efficient native Amiga formats; no WHDLoad; the game's own boot, Workbench and AmigaDOS
gone while it runs; the game on one floppy; the gameplay at 100% of the cartridge's speed; menus instant.
Budget: 10% of the owner's weekly usage. Order: the native rewrite first.

Credit: a derivative of NHL94Genesis (abdulahmad), carried in every shipped text (AGENTS.md).
Copyright: everything made from the cartridge (art, sound, tables) is made on the owner's machine from
their own dump, at install; never in git, never on a published disk.

## What runs today, and what is "emulation"

The game's logic is already native 68020 code (C translated from the 68000 source). No 68000 or Z80 code
is interpreted. What remains Mega Drive shaped is the **hardware boundary**: the game calls `src/hal.h`
as if it drove a Mega Drive, and the port translates.

| Boundary (src/hal.h) | Call sites in src/ | Translated today by |
| :--- | ---: | :--- |
| vdp_ctrl16 (registers, half commands) | 59 in 9 files | hal_core.c's VDP model |
| vdp_ctrl (address commands) | 20 in 7 files | hal_core.c |
| vdp_data, vdp_data32 (data port) | 38 in 11 files | hal_core.c, then disp_core.c |
| DoDMA (VRAM uploads) | 7 in 4 files | hal_core.c dma_68k, then disp_core.c |
| VRAM format (4-bit packed 8x8 tiles, name tables, the sprite table) | everywhere above | disp_core.c: converted to planar, composed |
| z80_*, psg_write (sound commands through Z80 RAM, the PSG) | sound files | hal_core.c mailbox, sound.c |
| FM synthesis (YM2612) | the songs and effects | fmpatch.c: one looped waveform a patch |
| pad_read / pad_write (TH select, 4 Way Play) | input files | hal_core.c's I/O chip model, input.c |
| vdp_hv16 (random seed), cpu_set_sr, sram_* | few | hal_core.c |

## The stages (each kept checked: work RAM exact (A-LOGIC); the picture checked against the reference)

| Stage | What | Removes | Estimate |
| :--- | :--- | :--- | :--- |
| N1 | A native display API (`amiga/host/nd.h`): tiles, cell rows, sprite list, scroll, palette, mode, given in Amiga terms; src/'s 124 VDP call sites moved onto it | the VDP model, its command latch, DMA registers, auto-increment, the VRAM image | 6-10 h of work |
| N2 | Native assets: at install, every graphic of the cartridge to planar tiles and bitmaps (interleaved, mask ready), deflated; read from disk by bank (menus, match) | the 4-bit tile conversion at run time, 1 MB resident cartridge | 4-6 h |
| N3 | Native menus and title: full-screen planar pictures, double buffered, the text by blitter; drawn once, changed in place | composing the menus from cells each pass (the lag) | 3-5 h |
| N4 | Native sound: at install the songs to a native sequence and the FM patches to 8-bit samples with their envelopes (a patch a pitch range), the effects and speech as 8SVX Fibonacci-delta (4 bits a sample); a player on a CIA timer, 4 Paula voices by priority | the Z80 mailbox, the PSG and FM models | 8-12 h |
| N5 | Own boot: a bootblock and trackloader, no AmigaDOS; the records saved by an own MFM track writer | Workbench, AmigaDOS (about 200-300 KB of memory back) | 4-6 h |
| N6 | One floppy: program and banks deflated, the disk laid out by tracks | the second pack disk | 2 h |
| N7 | Speed to 100% and a resource report printed by the game itself (CPU by part, Chip / Fast RAM by bucket, disk) | | ongoing |

The in-match renderer (hardware scroll, blitter objects) already draws from planar data; N1 to N3 move its
input from VRAM requests to the native API. Of the 10% budget: N1 and N3 first (the menus' lag), then N4.

## Resources now (measured, emulated A1200 with Fast RAM; 0a8290b)

CPU in a match (profile of passes 6500-8600, % of the time):

| Part | % |
| :--- | ---: |
| The game's logic (DoGameFrame and its callees) | about 45 |
| The VDP boundary (dma_68k, ctrl16, cell_word, disp_vram_word) | about 13 |
| Drawing (sprite list and images, plane A, rink cells, blits, marks) | about 25 |
| Sound (pcm_take, the FM driver, Paula) | about 4 |
| Input | about 0.7 |
| Waiting for the blitter / the pacing | the rest |

Speed: 97.8% of the cartridge's; 3,005 of 7,000 match passes drawn (43%); front end 4,052 of 5,000.

Memory (Fast RAM machine): Chip free at start 1,949 KB; Fast RAM free 7,205 KB; the cartridge and its
pack take 1,505 KB; the screen taken, 7,495 KB left. Program: code 364 KB, static data 526 KB.

Disk (the private one-disk build): program deflated 213 KB, the pack deflated 570 KB, launcher 8 KB,
texts 3 KB: about 795 KB of 880 KB (90%).


## N1 progress (2026-12-06)

Every display write in src/ now goes through src/vid.h's operations (a424d0b .. this commit; halcheck 7/7
after each): uploads, copies, fills, palette (set, get, all), vertical scroll, mode (32/40 columns), window,
scroll mode, horizontal scroll table, layout (the maps' and tables' places), border, VRAM clear, runs of map
cells (vid_write: the printing, dobitmap's rows, remap's tiles, the team blocks), single longs, and the
power-on and checksum-failure screens. Left in src/: reads only (vdp_hv16 as a random source in the game's
logic, vdp_status for PAL and WaitDMA) and Vmaddr / xyVmMap (no callers left in src/ but their own).

The Amiga gives its own vid_upload, vid_copy, vid_vscroll; the rest are the weak defaults, which still go
through hal_core's chip model. Next (N1b): the Amiga's own version of every operation, straight to the
display (disp_*), and the model's command latch, DMA registers, auto-increment and FIFO history removed. The
VRAM/VSRAM image the display needs stays (as the display's own data, not a chip's); halcheck's VDP hash
then changes meaning (allowed: work RAM stays exact).

## N2 progress (2026-12-07)

Paced records_game (12000 passes, emulated A1200, Fast RAM): dev15 97.2%, dev17 97.1%, dev18 97.5%,
dev19 97.2%, dev20 97.3% (runs differ by about 0.4%). Match pictures 3228 (dev15) -> 3293 (dev20).
- PCM samples kept (32, by address and volume table); an FM patch's store starts the cache again when
  sample memory is full.
- A cell table's planar rows left stale and out of disp_unstale_used's search while no cell names them
  (dev19: the match's drawing 3% fewer raster lines); disp_byte reads vraw.
- Where the time is lost now (a model from the .drw: logic and drawing lines a pass): about 60 vblanks
  in the front end, 150-180 in the match. The match is the next target, not the menus.
- The profiler samples on 30 fixed raster lines: work that runs at the same point of every frame can be
  over- or under-counted. cell_word shows 8% though halcheck counts about 23 calls a pass.
- fm_render_tables is still 2.4%: the patches rendered at their first key on (soft-float). Candidate:
  render them ahead into the private asset pack.
