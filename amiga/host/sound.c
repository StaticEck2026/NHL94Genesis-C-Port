/* The game's sound on Paula: see sound.h.
 *
 * FM (six channels): a key on starts the channel's patch, rendered once by fmpatch.c into a looped
 * waveform (five lengths, for the range of pitches Paula's period can reach), at the period for the
 * channel's frequency; its level is the carriers' attenuation from the game's volume command plus an
 * envelope stepped once a pass from the first carrier's rates (attack, decay to the sustain level,
 * the second decay, and the release at key off).
 * PCM (the crowd, the organ, speech): at a restart the start pointer's sample and the end pointer's
 * (which repeats) are taken through the game's volume table in Z80 RAM, as the relay does, to signed
 * bytes; the rate byte sets the period.
 * PSG (three square channels and noise): square waves and a noise loop.
 * Voices (D-3, the starting rule): PCM keeps channel 3 while it plays; the newest FM key ons, then the
 * PSG's audible channels, take the others; a key on takes the quietest voice when none is free.
 * N4c: channel 2 plays mix.c's sum of four more voices (4-7), taken only when channels 0, 1 and 3 are
 * busy: the game wants up to seven at once (halcheck HALCHECK_VOICES: more than four in 3-23% of
 * passes), so none is cut. */
#include <string.h>
#include "sound.h"
#include "cart.h"
#include "fmpatch.h"
#include "fmtab.h"

struct paula_voice paula[SOUND_VOICES];
int8_t *sound_mix_buf;
static uint8_t *chip_keep;                                /* (the cache starts again after the fixed waveforms) */

#define FM_CLOCK 7670453u                                 /* the YM2612's clock (NTSC) */
#define PAULA_CLOCK 3579545u                              /* Paula's (NTSC) */
#define PATCHES 256
static uint8_t *chip, *chip_end, *chip_next;
static int8_t *patch_wave[PATCHES];                       /* fmpatch.c's tables: 1024, 512, ... 16 samples, two periods each */
static int8_t *square, *noise, *silence;
#define PCM_CACHE 32
static struct { uint32_t addr, key, len; const int8_t *s; } pcm_cache[PCM_CACHE];   /* (samples taken before: the same address through the same table) */
static int pcm_cache_next;

struct fm { int on, patch, att, env, phase, voice; uint16_t a4a0; uint32_t age; uint16_t pitch_for, per; int k; };   /* (the pitch worked out for a4a0 pitch_for) */
static struct fm fm[7];                                   /* by the command's channel number e: 0-2 and 4-6 */
static struct { uint16_t tone[4]; uint8_t att[4]; int latch; int voice[4]; } psg;
static struct { const int8_t *start, *loop; uint32_t start_len, loop_len; uint16_t per; int on, voice, fresh, held; } pcm;
static uint32_t now;
static const uint8_t *z80;

static void *alloc(uint32_t n)
{
    n = (n + 3) & ~3u;
    if (chip_next + n > chip_end) return 0;
    void *p = chip_next;
    chip_next += n;
    return p;
}

int sound_start(uint8_t *c, uint32_t bytes, const uint8_t *r)
{
    chip = c; chip_end = c + bytes; chip_next = c; (void)r;   /* (the cartridge read through rom_ptr: amiga/tools/mem_be.py's segments) */
    memset(patch_wave, 0, sizeof patch_wave);
    memset(pcm_cache, 0, sizeof pcm_cache);
    memset(fm, 0, sizeof fm);
    memset(&psg, 0, sizeof psg);
    memset(&pcm, 0, sizeof pcm);
    memset(paula, 0, sizeof paula);
    for (int i = 0; i < 7; i++) fm[i].voice = -1;
    for (int i = 0; i < 4; i++) { psg.voice[i] = -1; psg.att[i] = 15; }
    pcm.voice = -1;
    sound_mix_buf = alloc(2 * MIX_BLOCK);
    square = alloc(32);
    noise = alloc(4096);
    silence = alloc(4);
    if (!sound_mix_buf || !square || !noise || !silence) return 0;
    chip_keep = chip_next;
    memset(sound_mix_buf, 0, 2 * MIX_BLOCK);
    for (int i = 0; i < 32; i++) square[i] = (int8_t)(i < 16 ? 100 : -100);
    uint32_t lfsr = 0x8001;
    for (int i = 0; i < 4096; i++) { lfsr = (lfsr >> 1) ^ (-(lfsr & 1) & 0xB400u); noise[i] = (int8_t)((lfsr & 1) ? 90 : -90); }
    memset(silence, 0, 4);
    return 1;
}

/* ---- FM ----------------------------------------------------------------------------------------- */

static const uint8_t *patch_bytes(int idx)              /* (fm_instrument_patches: bank 5, $C248 in the relay's window) */
{
    static uint8_t b[32];
    uint32_t a = 0x2C248u + (uint32_t)idx * 32u;
    const uint8_t *p = rom_ptr(a);
    if (rom_contig(a) >= 32) return p;                    /* (in one buffer, as it nearly always is) */
    for (uint32_t i = 0; i < 32; i++) b[i] = rom_ptr(a + i)[0];
    return b;
}

void sound_waves(const int8_t *w) { (void)w; }          /* (the asset pack's short waveforms: no longer used) */

static void cache_restart(void);
static int8_t *store(int idx, const int8_t *tables)
{
    int8_t *w = alloc(FM_TABLES_BYTES);
    if (!w) { cache_restart(); w = alloc(FM_TABLES_BYTES); }   /* (full: the cache starts again, or every key on of the patch made it again) */
    if (!w) return 0;
    memcpy(w, tables, FM_TABLES_BYTES);
    patch_wave[idx] = w;
    return w;
}
static int8_t *wave(int idx, int k)
{
    if (!patch_wave[idx]) {                               /* (made before the key on reaches the voices, sound_prepare: here only after the cache started again) */
        static int8_t t[FM_TABLES_BYTES];
        fm_render_tables(patch_bytes(idx), t);
        if (!store(idx, t)) return silence;
    }
    int8_t *w = patch_wave[idx];
    for (int j = 0; j < k; j++) w += 1024 >> j;
    return w;
}
/* the patches a command sets, made now (where the game is), not when the voices take them */
void sound_prepare(const uint8_t *z, void (*lock)(int))
{
    for (int e = 0; e < 7; e++) {
        if (e == 3 || !(z[0x06] >> e & 1)) continue;
        int idx = z[0x1C + e];
        if (patch_wave[idx]) continue;
        static int8_t t[FM_TABLES_BYTES];
        fm_render_tables(patch_bytes(idx), t);
        if (lock) lock(1);
        if (!patch_wave[idx]) store(idx, t);
        if (lock) lock(0);
    }
}

/* the waveform length and Paula's period for a channel's block and F-number (64-bit divisions: done
 * once for each new frequency, by fm_pitch_of) */
static void fm_pitch(uint16_t a4a0, int *k, uint16_t *per)
{
    uint32_t fnum = a4a0 & 0x7FF, block = (a4a0 >> 11) & 7;
    if (!fnum) { *k = 0; *per = 65535; return; }
    /* the base frequency f = fnum 2^(block-1) FM_CLOCK / (144 2^20); two periods in L samples: the
     * rate is f L / 2, and the period PAULA_CLOCK / rate */
    for (int j = 0; j < FM_TABLES; j++) {
        uint32_t L = 1024u >> j;
        uint64_t num = (uint64_t)PAULA_CLOCK * 2u * 144u * (1u << 20);
        uint64_t den = (uint64_t)fnum * FM_CLOCK * L;
        if (block) den <<= (block - 1); else num <<= 1;
        uint64_t p = num / den;
        if (p >= 124 || j == FM_TABLES - 1) { *k = j; *per = (uint16_t)(p > 65535 ? 65535 : p < 124 ? 124 : p); return; }
    }
}

/* the envelope a pass: attenuation in 0.75 dB steps from the first carrier's rates (approximate: a
 * rate r of the chip's 64 takes about 6.7 ms 2^((60 - r) / 4) to cover 96 dB) */
static int env_step(int rate64)
{
    if (rate64 <= 0) return 0;
    if (rate64 >= 60) return 128;
    uint32_t t_ms10 = 67u << ((60 - rate64) / 4);         /* tenths of a ms */
    uint32_t steps = 128u * 167u / (t_ms10 ? t_ms10 : 1);  /* 128 steps of 0.75 dB over that time, a pass 16.7 ms */
    return steps ? (int)steps : 1;
}

static void fm_pitch_of(struct fm *c, int *k, uint16_t *per)
{
    if (c->pitch_for != c->a4a0 || !c->per) { fm_pitch(c->a4a0, &c->k, &c->per); c->pitch_for = c->a4a0; }
    *k = c->k;
    *per = c->per;
}

static void fm_envelope(struct fm *c)
{
    const uint8_t *p = patch_bytes(c->patch);
    int alg = p[28] & 7, op = 4;
    (void)alg;
    int ar = fm_reg(p, 2, op) & 31, d1r = fm_reg(p, 3, op) & 31, d2r = fm_reg(p, 4, op) & 31;
    int sl = fm_reg(p, 5, op) >> 4, rr = fm_reg(p, 5, op) & 15;
    int sustain = sl == 15 ? 124 : sl * 4;                /* (SL in 3 dB steps) */
    switch (c->phase) {
    case 0: c->env -= env_step(ar * 2) * 4; if (c->env <= 0 || ar >= 30) { c->env = 0; c->phase = 1; } break;
    case 1: c->env += env_step(d1r * 2); if (c->env >= sustain) { c->env = sustain; c->phase = 2; } break;
    case 2: c->env += env_step(d2r * 2); break;
    default: c->env += env_step(rr * 4 + 2); break;
    }
    if (c->env > 127) c->env = 127;
    if (c->env < 0) c->env = 0;
}

/* ---- PCM ------------------------------------------------------------------------------------------ */

/* a sample from a 24-bit cartridge address through the volume table, to its end (the table gives 0)
 * -> its bytes, signed, in sample memory */
static void cache_restart(void)
{
    chip_next = chip_keep;
    memset(patch_wave, 0, sizeof patch_wave);             /* (the patches made again as they are played) */
    memset(pcm_cache, 0, sizeof pcm_cache);
}
static const int8_t *pcm_take(const uint8_t *z, uint32_t addr, uint32_t *len)
{
    const uint8_t *tab = z + ((uint32_t)z[0x83] << 8 & 0x1F00);
    uint32_t key = 0;
    for (int i = 0; i < 256; i++) key = (key << 5 | key >> 27) ^ tab[i];
    for (int i = 0; i < PCM_CACHE; i++)
        if (pcm_cache[i].s && pcm_cache[i].addr == addr && pcm_cache[i].key == key) { *len = pcm_cache[i].len; return pcm_cache[i].s; }
    uint32_t n = 0;
    while (addr + n < 0x100000u && n < 0x1FFF0u && tab[rom_ptr(addr + n)[0]]) n++;
    n &= ~1u;
    if (n < 2) { *len = 4; return silence; }
    int8_t *s = alloc(n);
    if (!s) { cache_restart(); s = alloc(n); }            /* (full: the cache starts again) */
    if (!s) { *len = 4; return silence; }
    for (uint32_t i = 0; i < n; i++) s[i] = (int8_t)(tab[rom_ptr(addr + i)[0]] - 128);
    *len = n;
    pcm_cache[pcm_cache_next].addr = addr; pcm_cache[pcm_cache_next].key = key;
    pcm_cache[pcm_cache_next].len = n; pcm_cache[pcm_cache_next].s = s;
    pcm_cache_next = (pcm_cache_next + 1) % PCM_CACHE;
    return s;
}

/* the relay's loop: about 120 Z80 cycles a byte output, the rate byte's carries advancing the sample;
 * rate 0 holds the sample where it is (the DAC keeps one value: silence), which is how the game stops
 * PCM (StopPCMChannel) */
static uint16_t pcm_period(uint8_t rate)
{
    if (!rate) return 0;
    uint32_t hz = 3579545u / 120u * rate / 256u;
    uint32_t per = PAULA_CLOCK / (hz ? hz : 1);
    return (uint16_t)(per < 124 ? 124 : per > 65535 ? 65535 : per);
}

/* a restart in two halves: its samples taken (sample memory: where the game is) and played (where the
 * voices are: amiga/host/sndq.c, on the timer) */
void sound_restart_take(const uint8_t *z, struct pcm_rec *r)
{
    uint32_t a = (uint32_t)z[0x23] << 16 | (uint32_t)z[0x24] << 8 | z[0x25];
    uint32_t e = (uint32_t)z[0x26] << 16 | (uint32_t)z[0x27] << 8 | z[0x28];
    r->start = pcm_take(z, a & 0xFFFFF, &r->start_len);
    r->loop = pcm_take(z, e & 0xFFFFF, &r->loop_len);
    r->per = pcm_period(z[0x8E]);
}
void sound_restart_apply(const struct pcm_rec *r)
{
    pcm.start = r->start; pcm.start_len = r->start_len;
    pcm.loop = r->loop; pcm.loop_len = r->loop_len;
    pcm.per = r->per;
    pcm.on = 1;
    pcm.fresh = 1;
    pcm.held = 0;
}
void sound_restart(const uint8_t *z)
{
    struct pcm_rec r;
    z80 = z;
    sound_restart_take(z, &r);
    sound_restart_apply(&r);
}
void sound_use(const uint8_t *z) { z80 = z; }

void sound_reset(int running) { if (!running) pcm.on = 0; }

/* ---- the command ------------------------------------------------------------------------------------ */

void sound_command(const uint8_t *z)
{
    z80 = z;
    for (int e = 0; e < 7; e++) {
        if (e == 3) continue;
        struct fm *c = &fm[e];
        if (z[0x02] >> e & 1) { if (c->on) c->phase = 3; c->on = 0; }
        if (z[0x06] >> e & 1) c->patch = z[0x1C + e];
        if (z[0x05] >> e & 1) c->a4a0 = (uint16_t)(z[0x0E + 2 * e] << 8 | z[0x0F + 2 * e]);
        if (z[0x04] >> e & 1) c->att = z[0x07 + e] & 0x7F;
        if (z[0x03] >> e & 1) { c->on = 1; c->phase = 0; c->env = 127; c->age = ++now; c->voice = -2; }   /* (-2: wants a voice) */
    }
    if (z[0x03] & 0x40) pcm.on = 0;                       /* (channel 6 as FM: the DAC off) */
}

void sound_psg(uint8_t v)
{
    if (v & 0x80) {
        psg.latch = (v >> 4) & 7;
        int ch = psg.latch >> 1;
        if (psg.latch & 1) psg.att[ch] = v & 15;
        else psg.tone[ch] = (uint16_t)((psg.tone[ch] & 0x3F0) | (v & 15));
    } else if (!(psg.latch & 1)) {
        int ch = psg.latch >> 1;
        psg.tone[ch] = (uint16_t)((psg.tone[ch] & 15) | (v & 0x3F) << 4);
    }
}

/* ---- the voices, once a pass ----------------------------------------------------------------------------- */

static int owner[SOUND_VOICES];                           /* what each voice plays: 1-7 FM channel + 1, 10-13 PSG, 20 PCM, 0 nothing */
static const int8_t order[] = { 0, 1, 3, 4, 5, 6, 7 };     /* the voices to take, Paula's own channels first (2 plays the mix) */
#define NORDER ((int)sizeof order)
/* the sides (Paula's 0 and 3 are left, 1 and 2 right; the mix is on 2): each FM channel and PSG channel
 * has a side of its own, taken first while a channel there is free, so an instrument does not move
 * from ear to ear between notes */
static const int8_t side_of[SOUND_VOICES] = { 0, 1, 1, 0, 1, 1, 1, 1 };
static const int8_t fm_side[7] = { 0, 1, 0, 0, 1, 0, 1 }, psg_side[4] = { 1, 0, 1, 0 };
static int free_score(int i, int side) { return i < 4 ? -60 + (side_of[i] != side) : -40; }   /* (Paula's own channels before the mix, which costs time) */

static int fm_level(const struct fm *c) { int a = c->att + c->env; return a > 127 ? 0 : fm_vol[a]; }

void sound_frame(void)
{
    for (int i = 0; i < 4; i++) paula[i].restart = 0;
    /* PCM: channel 3 while it plays. The rate byte is read every pass, as the relay reads it every
     * sample: 0 stops the sound (the game's StopPCMChannel), another value is a new pitch */
    int held = 0;
    if (pcm.on && z80) {                                  /* (rate 0 holds the sample, silent: a later rate goes on with it) */
        uint16_t per = pcm_period(z80[0x8E]);
        held = !per;
        if (per && per != pcm.per) { pcm.per = per; if (owner[3] == 20) paula[3].per = per; }
        pcm.held = held ? pcm.held + 1 : 0;
        if (pcm.held > 3) pcm.on = 0;                     /* (stopped: channel 3 back to FM and the PSG) */
    }
    if (pcm.on) {
        if (owner[3] && owner[3] != 20) {
            if (owner[3] <= 7) fm[owner[3] - 1].voice = -2; else if (owner[3] < 20) psg.voice[owner[3] - 10] = -1;
        }
        owner[3] = 20;
        if (pcm.fresh) {
            paula[3].ptr = pcm.start; paula[3].len = pcm.start_len;
            paula[3].loop = pcm.loop; paula[3].loop_len = pcm.loop_len;
            paula[3].per = pcm.per ? pcm.per : 124; paula[3].restart = 1;
            pcm.fresh = 0;
        }
        paula[3].vol = held ? 0 : 64;
    } else if (owner[3] == 20) { owner[3] = 0; paula[3].vol = 0; }
    /* FM: envelopes, and voices for the key ons */
    for (int e = 0; e < 7; e++) {
        struct fm *c = &fm[e];
        if (e == 3 || (!c->on && c->phase != 3)) continue;
        fm_envelope(c);
        if (c->phase == 3 && c->env >= 127) { if (c->voice >= 0) { owner[c->voice] = 0; paula[c->voice].vol = 0; } c->voice = -1; c->phase = 4; continue; }
        if (c->voice == -2) {
            int v = -1, best = 999;
            for (int j = 0; j < NORDER; j++) {
                int i = order[j];
                if (owner[i] == 20) continue;
                int lvl = !owner[i] ? free_score(i, fm_side[e]) : owner[i] <= 7 ? fm_level(&fm[owner[i] - 1]) : 30;
                if (owner[i] == e + 1) lvl = i < 4 ? -100 : -40;   /* (its own mix voice no better than a free one: back on Paula's own at a key on, where the wave starts again anyway) */
                if (lvl < best) { best = lvl; v = i; }
            }
            if (v < 0) continue;
            for (int i = 4; i < SOUND_VOICES; i++) if (i != v && owner[i] == e + 1) { owner[i] = 0; paula[i].vol = 0; }
            if (owner[v] && owner[v] <= 7 && owner[v] != e + 1) fm[owner[v] - 1].voice = -1;
            else if (owner[v] >= 10 && owner[v] < 20) psg.voice[owner[v] - 10] = -1;
            owner[v] = e + 1;
            c->voice = v;
            int k; uint16_t per;
            fm_pitch_of(c, &k, &per);
            paula[v].ptr = paula[v].loop = wave(c->patch, k);
            paula[v].len = paula[v].loop_len = 1024u >> k;
            paula[v].per = per;
            paula[v].tables = 1;
            paula[v].restart = 1;
        } else if (c->voice >= 0) {
            int k; uint16_t per;
            fm_pitch_of(c, &k, &per);
            if (paula[c->voice].len != (1024u >> k)) {     /* (into another octave's waveform) */
                paula[c->voice].ptr = paula[c->voice].loop = wave(c->patch, k);
                paula[c->voice].len = paula[c->voice].loop_len = 1024u >> k;
                paula[c->voice].restart = 1;
            }
            paula[c->voice].per = per;
        }
        if (c->voice >= 0) paula[c->voice].vol = (uint16_t)fm_level(c);
    }
    /* the PSG: its audible channels on free voices */
    for (int ch = 0; ch < 4; ch++) {
        int audible = psg.att[ch] < 15 && (ch == 3 || psg.tone[ch] > 1);
        int v = psg.voice[ch];
        if (!audible) { if (v >= 0) { owner[v] = 0; paula[v].vol = 0; psg.voice[ch] = -1; } continue; }
        if (v < 0) {
            int best = 0;
            for (int j = 0; j < NORDER; j++) if (!owner[order[j]] && free_score(order[j], psg_side[ch]) < best) { best = free_score(order[j], psg_side[ch]); v = order[j]; }
            if (v < 0) continue;
            owner[v] = 10 + ch;
            psg.voice[ch] = v;
            paula[v].ptr = paula[v].loop = ch == 3 ? noise : square;
            paula[v].len = paula[v].loop_len = ch == 3 ? 4096 : 32;
            paula[v].tables = 0;
            paula[v].restart = 1;
        }
        /* a tone of N: 3579545 / (32 N) Hz; the square is 32 samples a period */
        uint32_t n = ch == 3 ? 16u << (psg.tone[3] & 3) : psg.tone[ch];
        uint32_t per = PAULA_CLOCK / (3579545u / (32u * (n ? n : 1)) * 32u);
        paula[v].per = (uint16_t)(per < 124 ? 124 : per > 65535 ? 65535 : per);
        paula[v].vol = (uint16_t)(64 >> (psg.att[ch] / 3));   /* (2 dB steps: about a halving every 3) */
    }
}
