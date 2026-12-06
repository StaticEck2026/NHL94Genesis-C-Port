/* amiga/host/mix.c: see mix.h. Channel PAULA_MIX plays two blocks of sound_mix_buf in turn; its
 * audio interrupt comes as Paula takes a block's location, which is the moment to give it the other
 * block's and to fill that one (a block's time, about 18 ms, to do it in). The fill runs at the
 * interrupted program's level, so the display's interrupt is not held off behind it; the voices are
 * read with every interrupt held off, as sound.c changes them from the pacing interrupt (level 6).
 *
 * A voice is a looped waveform: a position in 16.16 samples, its step the mix's period over the
 * voice's (Paula plays a sample a period), its level through a table (a sample times level / 64, as
 * Paula's volume does). An FM patch's waveform steps down to its half-length octave while the step is
 * above one sample, so the mix's lower rate does not fold the patch's top harmonics back down. */
#include <string.h>
#include "amiga.h"
#include "mix.h"
#include "sound.h"

#define AUD2LC  (0x0A0 + 16 * PAULA_MIX)
#define AUD2LEN (0x0A4 + 16 * PAULA_MIX)
#define AUD2PER (0x0A6 + 16 * PAULA_MIX)
#define AUD2VOL (0x0A8 + 16 * PAULA_MIX)
#define INTF_MIX (0x0080 << PAULA_MIX)

void mix_l4(void);                                        /* prof_asm.S */
void mix_out(int8_t *out, const int16_t *acc, const int8_t *clip, int n);   /* prof_asm.S */
static int8_t clip_tab[1024];                             /* [a sum + 512]: the sum held to a byte */
static int silent[2];                                     /* (a block left silent already) */
void mix_add(int16_t *acc, const int8_t *wave, const int16_t *vol, uint32_t *pos, uint32_t step, uint32_t len, int first, int n);   /* prof_asm.S */
static int16_t vol_tab[65][256];                          /* [level][a sample's byte]: the sample times level / 64 */
static int16_t acc[MIX_BLOCK];
static uint32_t pos[SOUND_VOICES];
static void *saved_l4;
static ULONG vbr;
static int running, next;
unsigned long mix_blocks, mix_voice_blocks;               /* (the blocks filled, and the voices summed in them: the cost) */

static void fill(int8_t *out)
{
    struct { const int8_t *w; uint32_t len, step; const int16_t *vt; int i; } v[SOUND_VOICES - 4];
    int n = 0;
    UWORD sr;
    __asm__ volatile ("move.w %%sr,%0\n\tori.w #0x0700,%%sr" : "=d"(sr) :: "memory");
    for (int i = 4; i < SOUND_VOICES; i++) {
        struct paula_voice *p = &paula[i];
        if (p->restart) { pos[i] = 0; p->restart = 0; }
        if (!p->vol || !p->loop || !p->per || p->loop_len < 2) continue;
        const int8_t *w = p->loop;
        uint32_t len = p->loop_len, step = ((uint32_t)MIX_PERIOD << 16) / p->per;
        if (p->tables) while (step > 0x10000u && len > 16) { w += len; len >>= 1; step >>= 1; }
        v[n].w = w; v[n].len = len; v[n].step = step;
        v[n].vt = vol_tab[p->vol > 64 ? 64 : p->vol]; v[n].i = i;
        n++;
    }
    __asm__ volatile ("move.w %0,%%sr" :: "d"(sr) : "memory");
    mix_blocks++;
    mix_voice_blocks += (unsigned long)n;
    int b = out != sound_mix_buf;
    if (!n) { if (!silent[b]) memset(out, 0, MIX_BLOCK); silent[b] = 1; return; }
    silent[b] = 0;
    for (int j = 0; j < n; j++) mix_add(acc, v[j].w, v[j].vt, &pos[v[j].i], v[j].step, v[j].len, j == 0, MIX_BLOCK);
    mix_out(out, acc, clip_tab + 512, MIX_BLOCK);
}

/* the level 4 interrupt's work (prof_asm.S mix_l4: the request cleared, the level lowered) */
void mix_irq(void)
{
    int8_t *b = sound_mix_buf + next * MIX_BLOCK;
    CREGL(AUD2LC) = (ULONG)b;                             /* (taken when the block playing ends) */
    CREG(AUD2LEN) = MIX_BLOCK / 2;
    fill(b);
    next ^= 1;
}

void mix_start(void)
{
    if (running || !sound_mix_buf) return;
    for (int l = 0; l <= 64; l++)
        for (int s = 0; s < 256; s++) vol_tab[l][s] = (int16_t)((int8_t)s * l / 64);
    for (int a = 0; a < 1024; a++) clip_tab[a] = (int8_t)(a - 512 > 127 ? 127 : a - 512 < -128 ? -128 : a - 512);
    memset(pos, 0, sizeof pos);
    silent[0] = silent[1] = 1;
    memset(sound_mix_buf, 0, 2 * MIX_BLOCK);
    vbr = get_vbr();
    void *volatile *vec = (void *volatile *)(vbr + 0x70);
    saved_l4 = *vec;
    *vec = (void *)mix_l4;
    CREG(DMACON) = 1 << PAULA_MIX;
    CREG(INTENA) = INTF_MIX;
    CREG(INTREQ) = INTF_MIX;
    CREGL(AUD2LC) = (ULONG)sound_mix_buf;
    CREG(AUD2LEN) = MIX_BLOCK / 2;
    CREG(AUD2PER) = MIX_PERIOD;
    CREG(AUD2VOL) = 64;
    next = 1;
    running = 1;
    CREG(INTENA) = (UWORD)(0x8000 | INTF_MIX);
    CREG(DMACON) = (UWORD)(0x8200 | 1 << PAULA_MIX);
}

void mix_stop(void)
{
    if (!running) return;
    CREG(INTENA) = INTF_MIX;
    CREG(DMACON) = 1 << PAULA_MIX;
    CREG(AUD2VOL) = 0;
    CREG(INTREQ) = INTF_MIX;
    CREG(INTREQ) = INTF_MIX;
    *(void *volatile *)(vbr + 0x70) = saved_l4;
    running = 0;
}
