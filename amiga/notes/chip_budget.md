# The stock A1200 Chip RAM budget (D-20)

The owner's directive (2026-12-05): fit a stock Amiga 1200 (68EC020 at 14 MHz, AGA, 2,048 KB Chip RAM,
no Fast RAM), the Chip RAM budget below a hard ceiling; then speed again. One build for both machines:
with Fast RAM present, code and CPU-only data move there (the speed work so far assumed it).

## Where the port stands (0905568, measured)

On the emulated stock A1200 the verify program starts with 907 KB of Chip RAM free (the OS and the
program loaded) and stops at once: the cartridge's 1 MB will not fit. What it would need:

| What | Bytes now | Notes |
| :--- | ---: | :--- |
| Program code (text) | 330 KB | the game's C (most), the port |
| Static data (BSS) | 617 KB -> 485 KB | step 1 dropped the 128 KB ram_host_ table (77c796a) |
| Cartridge data, resident | 1,024 KB | the asset pack's DATA: read through the whole run |
| The scrolled scene | 1,103 KB | two 832x256 buffers, the rink and its mask, plane A images (3 x 6 planes), 128 sprite slots (masks 6 times) |
| The tile cache made ahead | 416 KB | the pack's TILE: a Fast RAM speed aid |
| Sound sample memory | 256 KB | |
| The composed screen, waveforms, stack, scratch | ~200 KB | |

## What a match and the menus read of the cartridge

records_game's page record (amiga/tools/rommap.sh), the boot checksum left out: a match touches 112
pages, 448 KB (graphics 312 KB, sound 88 KB, tables 48 KB); outside the match 104 pages, 416 KB; 66
pages are shared. The cartridge need not be resident whole: a bank for the menus and a bank for the
match, loaded from disk at the change (compressed, decrunched in place), is the way it fits.

## The target map

Each structure: its footprint, its bucket, its alignment, and why it cannot be smaller.

| Structure | Bucket (cap) | Footprint | Align | Why not smaller |
| :--- | :--- | ---: | :--- | :--- |
| Exception vectors, OS exit path, stacks (game 64 KB stack -> 32 KB) | System / Stacks (64 KB) | ~48 KB | 4 | The game's C recursion depth; the OS is given back on exit (system-legal takeover) |
| Program code: hot paths -O2, the rest -Os | Code & Engine (192 KB) | ~230 KB **over** | 4 | Measured: all -O2 330 KB, all -Os 213 KB (20% slower). The overrun (~40 KB) comes out of Scratchpad; with Fast RAM, all of it moves there |
| Scrolled scene: two corkscrew buffers, 320 px (screen + 64 px margin) x 240 lines x 6 planes, FMODE 3 | Bitplanes (256 KB) | 2 x 57.6 KB = 115 KB | **8** | Screen plus one 64-bit fetch of margin each side, 16 lines of margin; double-buffered because the blitter draws one while the other is shown |
| Composed picture (menus): the same memory as the scene's buffers (never both at once) | Bitplanes | 0 extra | 8 | Shared |
| Copper lists, two | Copper (32 KB) | ~4 KB | 4 | Per-line splits only where the picture needs them |
| Hardware sprites | Sprites (96 KB) | 0 now | 8 | A later step may move the puck and the HUD here, off the blitter |
| Sprite images: 128 slots, 6 interleaved planes + **one shared mask**, 32 x 32 at most | BOBs & Masks (512 KB) | 128 x 32 x (6+1) x 6 B = 172 KB | 2 | The images a match shows at once and soon (players share frames); fewer slots rebuild more |
| Plane A images: 6 planes + one high mask + one low mask | BOBs & Masks | 42 B x 8 x 224 = 75 KB | 2 | Plane A covers the screen; two masks because high and low priority cut at different times |
| The clean background (restore source): the corkscrew rink, 320 x 240 x 6 planes + one high-priority mask plane | BOBs & Masks | 57.6 + 9.6 = 67 KB | 8 | What the restores copy from; the rink's new columns and rows are made into it as it scrolls |
| Match bank of the cartridge: its art (rink tiles, players' frames, fonts) | Tilesets & Level Data (256 KB) + BOBs & Masks (rest) | 312 KB | 2 | Read at random through a match (the players' frames); kept as the cartridge keeps it, converted when used |
| Tables of the cartridge (team data, frame lists, rules) | Tilesets & Level Data | ~48 KB | 2 | The game's logic reads them byte for byte (A-LOGIC) |
| Sound: the match bank's sound data + Paula sample cache 128 KB | Audio (384 KB) | 88 + 128 = 216 KB | 2 | The cache holds converted PCM for the samples in play |
| Display tables: tile mirror (64 KB), VRAM raw copy (64 KB), cells, stale bits, slot index | Scratchpad (256 KB) | ~200 KB | 4 | The game's VDP requests are answered from these; vraw may go (step 4) |
| Game work RAM (68000's 64 KB), rosters | Scratchpad | 126 KB **over** | 4 | The game's own RAM, byte for byte |
| Decrunch margin | Scratchpad | ~8 KB | 4 | In place, backwards |

Overruns to reclaim, honestly: Code (~40 KB) and Scratchpad (~70 KB over with work RAM). The BOBs
bucket has room (172 + 75 + 67 + the art beyond 256 KB = ~370 KB of 512): the overruns are paid from it.

## The steps, in order (each checked: halcheck's seven golden runs, A-LOGIC and A-DISPLAY-PLANES emulated)

1. The 128 KB ram_host_ table out of the Amiga build (done, 77c796a; A-LOGIC to run).
2. Without Fast RAM: no tile cache made ahead (the pack's TILE not loaded), PCM cache 128 KB.
3. Shared masks: one mask plane for the sprite images and plane A's (BOBs: 467 KB -> 247 KB).
4. The corkscrew scene: screen-sized buffers and clean background, FMODE 3, 8-byte aligned, the copper
   split wrapping the pointers (Bitplanes and BOBs: 640 KB -> 182 KB). The largest change.
5. The cartridge in banks: menus and match, loaded at the change, compressed, decrunched in place.
   Done as segments instead of two banks (5b): `amiga/tools/mksegs.py` cuts the cartridge into 64
   segments of about 16 KB where the game's objects start (the asm rebuild's symbols; the players'
   frames, read by address only, every 16 KB at a tile). The one-disk build carries them as `nhl94.seg`,
   each deflated on its own (577 KB); `NHL94VFY` reads a segment from the disk the first time a block of
   it is read (the machine lent back to the OS for the read), all of them at the start when there is
   Fast RAM. Short of memory, segments are let go of at a pass's end and freed when room is needed.
   Checked on the host: `HALCHECK_SEGS=right|left` (each segment between pages with no access) and
   `HALCHECK_SEGS_DROP=1` (every segment unreadable at each frame's end, readable again through rom_ptr):
   the seven golden runs identical, so no pointer walks out of a segment or is kept across a pass. One
   wrong use was found and fixed in src/penalty.c (an address made from a pointer minus the cartridge's
   start). The power-on checksum is not run on the Amiga (hot.c: the cartridge was checked when loaded).
   Emulated stock A1200 (2 MB Chip, no Fast RAM), the one-disk build: the game starts and plays its
   intro, title and menus (it could not start before); the scrolled scene does not fit yet (every
   picture composed), the next step.
6. Code: -Os for the cold paths, measured against the speed it costs.
7. Then speed again, on both machines.
