/* The game's sound on the timer (native_plan.md N4a): each pass's sound requests queued with the vblank
 * the pass belongs to, and played by CIA-B timer A's interrupt at the Genesis rate a few vblanks later,
 * so the music keeps its tempo when the passes come unevenly (a long picture, then passes back to back). */
#ifndef SNDQ_H
#define SNDQ_H
#include <stdint.h>

void sndq_start(void);                    /* the queue on (the pacing timer running; audio_start done) */
void sndq_stop(void);
int sndq_on(void);
void sndq_command(const uint8_t *z80ram);
void sndq_restart(const uint8_t *z80ram);
void sndq_reset(int running);
void sndq_psg(uint8_t v);
void sndq_end(uint32_t due, uint8_t rate);   /* the pass's requests done: played at vblank due + the latency */
void sndq_tick(void);                     /* the timer's interrupt, each vblank */
#endif
