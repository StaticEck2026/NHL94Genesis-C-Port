/* amiga/host/sndq.c: see sndq.h. The main program writes the frame at w; the interrupt plays frames r
 * up to w (w moves only once a frame is whole). A restart's samples are taken into sample memory at
 * once, with the interrupt held off (sound.c's allocator is shared with the voices' waveforms). */
#include <string.h>
#include "amiga.h"
#include "sndq.h"
#include "sound.h"
#include "audio.h"
#include "pace.h"

#define FRAMES 32
#define BYTES 1024
#define LATENCY 3                                 /* vblanks behind the pass's own: about 50 ms */
enum { E_CMD = 1, E_RESTART, E_RESET, E_PSG };
static struct qf { uint32_t due; uint16_t n; uint8_t rate; uint8_t b[BYTES]; } q[FRAMES];
static volatile unsigned qr, qw;
static volatile int on;
static uint8_t zsh[256];                          /* the Z80 RAM bytes the voices read, as of the frame played */

void sndq_start(void) { qr = qw = 0; q[0].n = 0; memset(zsh, 0, sizeof zsh); sound_use(zsh); on = 1; }
void sndq_stop(void) { on = 0; }
int sndq_on(void) { return on; }

static uint8_t *room(unsigned n)
{
    struct qf *f = &q[qw % FRAMES];
    if (f->n + n > BYTES) return 0;               /* (a frame full: the rest of its requests dropped) */
    uint8_t *p = f->b + f->n;
    f->n = (uint16_t)(f->n + n);
    return p;
}
static void lock(int hold) { CREG(INTENA) = hold ? 0x2000 : 0xA000; }
void sndq_command(const uint8_t *z)
{
    sound_prepare(z, lock);
    uint8_t *p = room(1 + 0x21);
    if (p) { p[0] = E_CMD; memcpy(p + 1, z + 2, 0x21); }
}
void sndq_restart(const uint8_t *z)
{
    struct pcm_rec r;
    CREG(INTENA) = 0x2000;                        /* (the timer's interrupt held off: the allocator) */
    sound_restart_take(z, &r);
    CREG(INTENA) = 0xA000;
    uint8_t *p = room(1 + sizeof r);
    if (p) { p[0] = E_RESTART; memcpy(p + 1, &r, sizeof r); }
}
void sndq_reset(int running) { uint8_t *p = room(2); if (p) { p[0] = E_RESET; p[1] = (uint8_t)running; } }
void sndq_psg(uint8_t v) { uint8_t *p = room(2); if (p) { p[0] = E_PSG; p[1] = v; } }

void sndq_end(uint32_t due, uint8_t rate)
{
    struct qf *f = &q[qw % FRAMES];
    f->due = due;
    f->rate = rate;
    if (qw - qr >= FRAMES - 1) {                  /* (the timer stopped: the oldest frame given up) */
        CREG(INTENA) = 0x2000;
        if (qw - qr >= FRAMES - 1) qr++;
        CREG(INTENA) = 0xA000;
    }
    __asm__ volatile ("" ::: "memory");
    qw++;
    q[qw % FRAMES].n = 0;
}

static void play(const struct qf *f)
{
    for (unsigned i = 0; i < f->n;) {
        const uint8_t *p = f->b + i;
        switch (p[0]) {
        case E_CMD: memcpy(zsh + 2, p + 1, 0x21); sound_command(zsh); i += 1 + 0x21; break;
        case E_RESTART: { struct pcm_rec r; memcpy(&r, p + 1, sizeof r); sound_restart_apply(&r); i += 1 + sizeof r; break; }
        case E_RESET: sound_reset(p[1]); i += 2; break;
        case E_PSG: sound_psg(p[1]); i += 2; break;
        default: i = f->n; break;
        }
    }
    zsh[0x8E] = f->rate;
    sound_use(zsh);
    sound_frame();
    audio_apply();
}

/* each vblank: the frame due (two when behind, to catch up without bunching the notes much) */
void sndq_tick(void)
{
    if (!on) return;
    for (int k = 0; k < 2 && qr != qw; k++) {
        const struct qf *f = &q[qr % FRAMES];
        if ((int32_t)(pace_count - (f->due + LATENCY)) < 0) break;
        if (k == 1 && (int32_t)(pace_count - (f->due + LATENCY)) < 2) break;   /* (a second only when two or more behind) */
        play(f);
        qr++;
    }
}
