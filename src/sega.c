/* sega/SegaInit.asm: Sega's standard startup code. It runs from reset before anything
 * else, checks the hardware, sets up the video chip, the Z80 and the sound chip, clears
 * RAM and then starts the game. */
#include "game.h"
#include "hal.h"
#include "rom.h"
#include "symbols_gen.h"
#include "vid.h"

/* sega/SegaInit.asm:SegaInit. A cold start (the I/O chip's control registers still 0) sets
 * everything up from the tables at reg_set; a reset (hot start) only checks the VDP. */
void SegaInit(void)
{
    if (io_read32(0xA10008) == 0 && io_read16(0xA1000C) == 0) {
        const uint8_t *t = rom_ptr(SYM_vreg_dt);          /* the VDP's registers, then the rest */
        if (pad_read(0xA10001) & 0xF) tmss_write(0x53454741);   /* 'SEGA' to the TMSS register */
        vdp_status();
        t = vid_power_on(t);                              /* the 24 registers, VRAM filled from 0 */
        z80_busreq(0x100);
        z80_reset(0x100);
        while (z80_busack() & 1) {}
        for (int i = 0; i < 38; i++) z80_ram_write8((uint16_t)i, *t++);   /* the startup program */
        z80_reset(0);
        z80_busreq(0);
        z80_reset(0x100);
        ram_fill(ram_at(RAM_BASE), 0, RAM_SIZE);
        t = vid_power_on_clear(t);                        /* display off, the colours and the vertical scroll 0 */
        for (int i = 0; i < 4; i++) psg_write(*t++);      /* the four channels silent */
        z80_reset(0);
    }
    vdp_status();                                         /* CHECK_VDP */
}
