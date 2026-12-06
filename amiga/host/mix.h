/* amiga/host/mix.c: sound.c's voices 4 up, summed onto Paula's channel PAULA_MIX in blocks (N4c), by
 * the channel's own audio interrupt (level 4), with the machine taken. */
#pragma once
#define MIX_PERIOD 322                    /* Paula's period for the sum: about 11.1 kHz */
void mix_start(void);
void mix_stop(void);
void mix_irq(void);
extern unsigned long mix_blocks, mix_voice_blocks;
