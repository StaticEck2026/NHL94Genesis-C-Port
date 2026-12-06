/* amiga/host/sound.c: the game's sound on Paula (PROMPT.md 7.3, D-3). It takes what the game hands
 * the relay (hal_core.h's plat_sound_* and plat_psg: the command buffer, the PCM restarts, the PSG's
 * bytes) and plays it on Paula's four channels once a pass. */
#pragma once
#include <stdint.h>

/* where the sound backend writes Paula's registers (the Amiga) or a model of them (the host) */
struct paula_voice { const int8_t *ptr; uint32_t len; uint16_t per, vol; int8_t restart, tables; const int8_t *loop; uint32_t loop_len; };
/* 0-3: Paula's channels, of which PAULA_MIX plays mix.c's sum; SOUND_VOICES-4 more (4 up): looped voices
 * summed by mix.c (tables: an FM patch's, its half-length octave following each) */
#define SOUND_VOICES 8
#define PAULA_MIX 2
extern struct paula_voice paula[SOUND_VOICES];
extern int8_t *sound_mix_buf;                             /* 2 x MIX_BLOCK bytes of Chip RAM for mix.c */
#define MIX_BLOCK 200

int sound_start(uint8_t *chip, uint32_t chip_bytes, const uint8_t *rom);   /* chip: the platform's memory for samples */
void sound_waves(const int8_t *w);                        /* the asset pack's FM patches rendered already (pack.h WAVE; NULL: rendered here) */
void sound_command(const uint8_t *z80ram);
void sound_prepare(const uint8_t *z80ram, void (*lock)(int));   /* the command's new patches made (lock(1)/lock(0) around the store; NULL: none) */
void sound_restart(const uint8_t *z80ram);
struct pcm_rec { const int8_t *start, *loop; uint32_t start_len, loop_len; uint16_t per; };
void sound_restart_take(const uint8_t *z80ram, struct pcm_rec *r);   /* a restart's samples, into sample memory */
void sound_restart_apply(const struct pcm_rec *r);                   /* ... and played */
void sound_use(const uint8_t *z80ram);                    /* where sound_frame reads the PCM rate byte ($8E) */
void sound_reset(int running);
void sound_psg(uint8_t v);
void sound_frame(void);                   /* once a pass: envelopes, voices; then paula[] holds what to play */
#define SOUND_CHIP_BYTES (256u * 1024u)
