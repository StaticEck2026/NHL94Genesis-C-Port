# The road to 100% speed (I-9, round 3)

The goal (PROMPT.md 3.3, D-15): the game keeps the cartridge's pace, 59.92 passes a second at 60 Hz and
the PAL rate at 50 Hz, with no pass late while a picture is shown; P11's A-SPEED wants 10% headroom on top.
The baseline machine is an A1200 with Fast RAM (D-14). The stock 2 MB A1200 is measured as a goal, after
the Chip RAM budget (D-20) lets a match load at all.

## Where it stands (emulated, D-13)

The paced playtest (P11.2: `NHL94VFY records_game SHOW TIME SKIP FRAMES 12000`, CIA-B pacing, D-18's
undrawn passes) on an A1200 + 8 MB Fast RAM:

| Commit | What | Speed against the cartridge |
|---|---|---|
| start of P11.2 | | 77.8% |
| 32ab314 | I-9 round 2 | 88.6% |
| 344c4ea | the rink's cells in 68020 code | 88.7% |
| 79a4d86 | a pass left undrawn when its drawing would overrun the allowance | (no playtest) |
| 091e4ec | players and puck from the cartridge's own art | **96.1%** |
| 05fd1fd | a rebuild remakes the rink only when its plane moved | not yet measured |

What 091e4ec's log says the last 4% is: the match's ordinary passes keep up. The time is lost in a few
**rebuilds**: the in-match message bar's window moves and the menus' screen changes. Each one shows a
picture after 20 to 30 vblanks, and the pacing drops anything past 3 vblanks of lateness (verify.c,
`next_due + 3`). Four rebuilds cost 32,233 raster lines in all: 13,093 for the rink and 19,115 for plane A.
The rink's changed cells are down to 9,566 lines.

## The steps

Run every step through the same gates: halcheck 7 of 7 (work RAM and every drawn frame equal), A-LOGIC
on the seven scripts, and emulated A-DISPLAY-PLANES. Measure each one by the paced playtest, and record the
figure in STATUS.md's I-9 row.

### S0. Baseline at the head

Run the paced playtest at the current head (05fd1fd plus the Chip RAM steps since). Log the lost vblanks by
cause: rebuilds, undrawn catch-up, ordinary passes over their allowance. Run it at 60 Hz and at PAL 50 Hz.
Every later step is judged against these numbers.

### S1. Rebuilds within the pacing's allowance (the measured 4%)

- **Plane A by its lines.** A window move redraws only the lines of plane A that the window uncovers or
  covers (the title's I-8 fix, applied in the match), not all of plane A.
- **The rink kept.** 05fd1fd already avoids remaking the rink when its plane hasn't moved. Measure what
  remains of the 13,093 lines.
- **Spread over passes.** When a rebuild would still take more than 2 vblanks, the old picture stays up while
  the game runs on undrawn (as 79a4d86 does for ordinary passes). The buffers are finished a slice a pass,
  and the new picture is shown once they're complete. The game's time is never lost, and the picture's change
  is late by a few frames, as the cartridge's own screen builds are.

The target is no rebuild costing more than 3 vblanks, with the playtest at 99% or better.

### S2. The pacing's catch-up (a decision for the owner, D-18)

The pacing gives up any lateness past 3 vblanks. A longer catch-up, for example up to 30 vblanks run undrawn
(about half a second), turns every remaining slip into game time kept: the game reaches 100% of the
cartridge's pace by construction, and the picture freezes briefly instead. This is one constant in verify.c
and costs nothing elsewhere. It changes what the player sees after a long pass, so it's the owner's call.
The recommendation is to do S1 first and use S2 for whatever S1 leaves.

### S3. Headroom in active play (A-SPEED's 10%)

Scrolling passes are a quarter of a match. At 32ab314 they took about 12.3 ms of logic and 20 ms of drawing,
and 091e4ec cut the players' uploads further. To get 10% headroom without leaning on undrawn passes:

1. **Profile one scrolling pass** at the head (`PROFILE FIRST LAST`) and split the time between the game's
   code, the HAL's VDP handling and the scene.
2. **The puck and its shadow as AGA hardware sprites.** Two of the eight sprites, in the 16-colour bank of
   their palette line (BPLCON4), with priority against plane A set by BPLCON2. They then need no blit, restore
   or cache slot. Players stay on the blitter: their 4 palette lines and up to 80 Genesis sprites don't fit
   eight hardware sprites without heavy multiplexing.
3. **The sprite table's path and the scene's per-sprite setup in 68020 code.** At 32ab314 that was about
   0.6 ms a sprite across op_sprite, the blit setup and the queue. Use the hand-written assembly route
   (D-16), as rink68.S did.
4. **The game's hottest routines** from the profile (addframe2, the players' AI, DoGameFrame), in 68020 code
   or with C changes under D-19. A-LOGIC checks that their behaviour is bit-for-bit the same.

### S4. 50 Hz

PAL gives 20 ms a pass at the PAL rate, so the same work has 20% more time. Confirm it with the playtest at
50 Hz after S1. No separate work is expected.

### S5. The stock A1200 (no Fast RAM)

This is measured only after D-20's budget lets a match load: about 400 KB is still missing (chip_budget.md).
The logic alone took 9.1 ms a pass on records_game at round 5, with Chip RAM contention, against 3.9 ms with
Fast RAM. A full-speed match on the stock machine isn't expected. The aim there is the best speed that fits,
reported with every timing run, as D-14 says.

### S6. Proof

- `tools/speedcheck.py` (D-15): no late pass with a picture shown, and never later than the cartridge with
  the screen black.
- P11's emulated soak of `PLAY`, three full games.
- Finally a real A1200 run (D-13: emulator figures are provisional), the owner's, at 60 Hz and 50 Hz.

## Order and the figure each step should reach

| Step | Expected playtest (Fast RAM, 60 Hz) |
|---|---|
| S0 | about 96% (measured) |
| S1 | 99% or more |
| S2 (if the owner agrees) | 100% by construction |
| S3 | 100% with headroom: most scrolling passes within a frame |
| S4, S6 | A-SPEED and the soak pass; the real machine confirms |

## Results (2026-12-05, emulated A1200 + 8 MB Fast RAM, records_game's 12,000 passes)

**S0, the baseline at the head (62b3110):** 96.4% at 60 Hz, 96.6% at 50 Hz; A-DISPLAY-PLANES PASS in both.
Where the 4% went, by a replay of the pacing over NAME.drw and SHOW's new log of drawings over 3 frames:
the 16-undrawn-then-forced cycle in active play (about 300 vblanks: a forced picture carries the work of the
16 passes and its slowness kept the drawing guess high, so the next 16 went undrawn too); screen builds and
rebuilds of 15 to 43 vblanks (about 180); the window's moves and plane A's changes (about 55). Plane A's tile
check looked at all 896 cells for any changed tile (about 224 raster lines a pass for nothing).

**S1:**

| Commit | Change | Speed | Match passes drawn (of 7,000) |
|---|---|---|---|
| 62b3110 | S0 baseline | 96.4% | 1,064 (the 96.8% rerun) |
| fa29b16 | plane A's tile check only on the rows drawn with a changed tile | 96.9% | |
| (tried) | forced pictures out of the guess (A) / and the median (B) | 98.0% / 97.8% | 339 / 583: faster by drawing less, rejected |
| this commit | the guess is the median of the last eight drawings (C) | 96.8% | **1,628**, forced 170 -> 81 |

A-DISPLAY-PLANES PASS in every run. **What S1 found:** the speed figure alone hides the picture rate. In
active play the logic (median 0.38 of a frame) and a drawing (median 0.26) fit a frame, yet only about one
pass in four is drawn: the pacing carries up to 3 vblanks of lateness, and while it is behind, a pass whose
next vblank is already due is not drawn. The remaining loss is the screen builds and the slow drawings'
tail (p90 1.2 frames), and the picture rate is the open measure next to the speed. Next: see STATUS.md.

**Option 2, the picture rate in active play (same playtest):**

| Commit | Change | Speed | Match passes drawn (of 7,000) |
|---|---|---|---|
| 3493466 | before (rebuilds made ahead, composed pictures drawn ahead) | 97.3% | 1,630 |
| b72eab3 | plane A's background work reaches its lower rows | 96.7% | **2,323** |
| f20563a | one mask row staged (and a_run timed: 5.4 raster lines a cell) | 96.5% | 2,321 |
| df873c7 | a_run's counts once a line (4.5 lines a cell) | 96.9% | 2,304 |
| 96a02fb | Chip RAM runs copied in longs from 4 bytes (4.2 lines a cell) | 96.9% | 2,308 |
| 43d0488 | plane A's cell rows in 68020 code, arow68.S (3.6 lines a cell) | 97.4% | 2,309 |
| 73dda14 | a sprite's image: each tile looked up once a band of 8 rows, not every row | 97.8% | 2,567 |
| abbcede | the profiler samples the whole frame, its lines moving (no effect on play) | | |
| 6ec7bc2 | a sprite image's band of eight rows in 68020 code, sprband68.S | **98.0%** | **2,656** |
| (reverted) | sprite_list's line limits counted only where sprites start or end | 97.9% | 2,324: the sprite phase 31 -> 35 lines |

b72eab3 fixes a real fault: after the message bar's window moved, the background redraw of plane A asked for
time after every row, empty ones included, and never reached the bottom rows, so 136 cells stayed waiting
and most match passes were held back for the scene (5,476 of them; now 1,444). More pictures cost drawing
time, hence the dip in speed. Plane A's cells are now the target: 25,994 cells in 117,827 raster lines (4.5
lines a cell after df873c7, from 5.4), about 2.6% of the run. With 96a02fb and 43d0488: 26,728 cells in 97,423 lines,
3.6 a cell, and the match draws 40% more pictures than before this round at a faster pace (97.4% against 97.3%).

Note: `SHOW SKIP` without `TIME` reported 115 differing pictures in a 2,500-pass run; with `TIME` (the
measured mode) A-DISPLAY-PLANES passes. That combination is to be looked at separately.

Profiling note: prof.c samples on a copper interrupt at 30 fixed raster lines a frame, and the passes are
paced to the vblank, so code that runs at the same point of every pass is over- or under-counted (ctrl16:
3.9% of the match's samples for about 13 calls a pass, bunched at its entry and after its call into
dma_68k). abbcede moves the sample lines over the whole frame; the profile came out much the same, so
ctrl16's share is real and not yet explained (about 14 calls a pass on the host). Timing it from inside
(40caeed, reverted) adds clock reads that cost as much as what they time; a playtest without the scene's
and blitter's statistics clocks (NO_STAT_CLOCKS) ran the same, 98.0% and 2,604 passes drawn, so those
clocks cost nothing measurable (PLAY goes without them since e189061).

**The sprite phase by part** (49d5d78, a drawn pass of the scene: 32 raster lines): the list 10.2, the images
built 7.6 (0.6 a pass, 12 lines each), the lines marked for plane A 4.2, the cache's marks 1.8. The list is
about 1.9% of the run: a 68020 list would win about 1%.

**Compiler settings:** `-O3` does not link (elf2hunk: an address past every section). `-Os` (9% smaller):
97.2%, 1,975 match passes drawn, the logic slower (the cartridge's pace 14,439 vblanks against 13,939):
worse than `-O2`, kept.

**Where the rest is:** the VDP layer (the game's DMAs, name-table cells, control port and VRAM words
translated to the Amiga's planes) is about 20% of the match's profile; the pads about 0.7%, the Z80 and the
music under 1%. A run moves about 1.7 million DMA words (about 140 a pass).

## Step 1 of the VDP layer: what the game sends (2026-12-06)

halcheck's VRAM trace (`HALCHECK_VTRACE=6000,11999`, a build with `-DHAL_TRACE -fno-omit-frame-pointer
-fno-inline -no-pie`; the call sites by `addr2line`), records_game's match, bytes a frame:

| Caller | How | Table | Bytes | Of them the same as before |
|---|---|---|---|---|
| DumpSprites2 | DMA from work RAM | the sprite table | 155 | 121 (78%) |
| dodmalist | DMA from the cartridge | tiles | 119 | 41 |
| DoDMApro | DMA from the cartridge | tiles | 60 | 24 |
| setVram | the data port | tiles | 18 | 5 |
| dodmalist | DMA from the cartridge | plane B | 11 | 4 |
| DoDMApro | DMA from work RAM | tiles | 5 | 0 |
| dobitmap, eraser, print_p, printsmall_p | the data port | planes B and the window | 13 | 8 |

About 400 bytes a frame: not much, so the cost is per entry and per tile. In the match's profile (Amiga,
dma_68k 5.5%): the sprite table's entries mirrored (compared, copied into the VRAM copy, the latched table
and the sprite mirror, their tiles marked stale) about 1.5%, the cartridge's tiles (the planar cache, a
compare, a copy) about 1%, the rest spread.

Step 2 (the VRAM check may change, the owner's decision of 2026-12-06): the display takes the sprite table
from the game's own buffer in work RAM, not through the DMA, and the cartridge's tiles that only sprites drawn
from the cartridge's art name are noted, not converted; halcheck's VDP comparison leaves out what is no longer
written there, work RAM still compared exactly.

### Step 2, item 1 tried: the sprite table kept as sent, put in only when read (ce9a324, reverted)

The table the game sends each pass kept in one copy; the per-entry work (compare, latched table, sprite
mirror, VRAM's copy, stale tiles) done only when something reads or writes there (a pass's drawing, a VRAM
read, a write to its tiles, a table moved). Exact: halcheck 7/7, plain and with HALCHECK_SKIP=4;
A-DISPLAY-PLANES passes. But records_game, paced, emulated: 97.8%, 2,470 match passes drawn of 7,000
(against 97.9-98.0%, 2,604-2,656), not drawn for the drawing's guess 1,754 (against 1,484-1,634). The work
saved on undrawn passes is small and what remains moved into the drawing, which the pacing's guess counts:
fewer pictures. Reverted. The upload path's per-entry cost is not where the picture rate is won.

## The menus: the title's credits drew 1 pass in 17 (2026-12-06)

NAME.drw now holds why a pass was not drawn (the drawing word's high byte: 1 behind already, 2 the guess,
3 passed over, 4 the rink's cells, 5 a composed picture drawn ahead; for 2 the low byte is the guess / 16
and bit 7 its kind; bit 14 of a drawn pass: drawn after 16 not drawn, NOT time). records_game passes
1000-1250 (the title, its credits scrolling): 17 drawn of 250, the rest "for the guess": the logo's few long
pictures (1,700-3,900 lines) left the median guess at 1,680 lines, a picture then drawn only after 16 passes,
each of those 16 passes' scroll and so 700-1,200 lines again: the guess never came down.

The fix: a guess of k frames holds a picture back for k passes at most. records_game, paced, emulated:

| | Before | After |
|---|---|---|
| Speed | 97.9-98.0% | 97.8% |
| Front end drawn (of 5,000) | 3,929 | 4,052 |
| Passes 1000-1999 drawn | 609 | 720 |
| Match drawn (of 7,000) | 2,604-2,656 | 3,005 |
| Not drawn for the guess | 1,484-1,634 | 227 |
| Not drawn, behind already | 2,519-2,603 | 3,319 |

A-DISPLAY-PLANES passes. Kept: 13% more pictures in the match for 0.1-0.2% of speed.
