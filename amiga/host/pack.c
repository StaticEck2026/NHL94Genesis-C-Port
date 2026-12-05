/* The asset pack: see pack.h. */
#include <string.h>
#include "pack.h"
#include "pack_pages.h"
#include "fmpatch.h"

#define PACK_ROM 0x100000u
#define PACK_PAGE 4096u
#define PACK_CHUNKS 4
#define PACK_PATCHES 256
#define PACK_WAVE (128 + 64 + 32 + 16 + 8)                /* a patch's waveforms: lengths 128, 64, 32, 16, 8 */
#define PACK_PATCH_AT 0x2C248u                          /* (fm_instrument_patches: amiga/host/sound.c patch_bytes) */
#define PACK_HEAD (8 + 4 + 4 + PACK_CHUNKS * 16)

static int kept(unsigned p) { return pack_pages[p >> 5] >> (p & 31) & 1; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

uint32_t pack_crc32(const uint8_t *b, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *b++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

size_t pack_bound(void) { return PACK_HEAD + 4 + 8 * (PACK_ROM / PACK_PAGE) + PACK_ROM + PACK_TILE_BLOCKS * (4 + 8192) + PACK_PATCHES * PACK_WAVE; }

/* a row of a tile (its four bytes as the game keeps them: two pixels a byte, the left in the high nibble)
 * as the display's planar row: byte k is plane k, the left pixel bit 7 (disp_core.c's c2p, the same bits) */
static uint32_t planar_row(const uint8_t *p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 4; k++)
            v |= (uint32_t)(((p[i] >> (4 + k)) & 1) << (7 - 2 * i) | ((p[i] >> k) & 1) << (6 - 2 * i)) << (24 - 8 * k);
    return v;
}

static size_t make(const uint8_t *rom, uint8_t *out, int full)
{
    uint8_t *p = out + PACK_HEAD;
    uint8_t *info = p;                                    /* INFO: the dump's CRC32; each page left out, and the sum of its longs */
    put32(p, pack_crc32(rom, PACK_ROM));
    p += 4;
    for (unsigned pg = 0; pg < PACK_ROM / PACK_PAGE; pg++)
        if (!kept(pg)) {
            uint32_t sum = 0;
            for (unsigned a = 0; a < PACK_PAGE; a += 4) sum += get32(rom + pg * PACK_PAGE + a);
            put32(p, pg * PACK_PAGE); put32(p + 4, sum); p += 8;
        }
    uint8_t *data = p;                                    /* DATA */
    for (unsigned pg = 0; pg < PACK_ROM / PACK_PAGE; pg++)
        if (kept(pg)) { memcpy(p, rom + pg * PACK_PAGE, PACK_PAGE); p += PACK_PAGE; }
    uint8_t *tiles = p, *waves = p;
    if (full) {
    tiles = p;                                            /* TILE: each block's number, phase, two spare bytes, its 256 tiles' rows converted */
    for (int i = 0; i < PACK_TILE_BLOCKS; i++) {
        unsigned b = pack_tile_block[i][0], ph = pack_tile_block[i][1];
        p[0] = (uint8_t)(b >> 8); p[1] = (uint8_t)b; p[2] = (uint8_t)ph; p[3] = 0; p += 4;
        const uint8_t *src = rom + b * 8192 + ph;
        for (int r = 0; r < 256 * 8; r++, src += 4, p += 4) put32(p, planar_row(src));
    }
    waves = p;                                            /* WAVE: each FM patch rendered (fmpatch.c, the same function), its five lengths */
    for (int i = 0; i < PACK_PATCHES; i++)
        for (int j = 0; j < 5; j++) { fm_render(rom + PACK_PATCH_AT + (uint32_t)i * 32u, 128 >> j, (int8_t *)p); p += 128 >> j; }
    }
    memcpy(out, "NHL94PAK", 8);
    put32(out + 8, PACK_VERSION);
    int chunks = full ? PACK_CHUNKS : 2;                  /* (without TILE and WAVE: the program makes them as it goes) */
    put32(out + 12, (uint32_t)chunks);
    struct { const char *id; uint8_t *at; size_t n; } ch[PACK_CHUNKS] = { { "INFO", info, (size_t)(data - info) }, { "DATA", data, (size_t)(tiles - data) }, { "TILE", tiles, (size_t)(waves - tiles) }, { "WAVE", waves, (size_t)(p - waves) } };
    for (int i = 0; i < chunks; i++) {
        uint8_t *e = out + 16 + 16 * i;
        memcpy(e, ch[i].id, 4);
        put32(e + 4, (uint32_t)(ch[i].at - out));
        put32(e + 8, (uint32_t)ch[i].n);
        put32(e + 12, pack_crc32(ch[i].at, ch[i].n));
    }
    return (size_t)(p - out);
}

static const uint8_t *chunk(const uint8_t *pack, size_t n, const char *id, uint32_t *len, const char **err)
{
    uint32_t count = get32(pack + 12);
    for (uint32_t i = 0; i < count && 16 + 16 * (size_t)i + 16 <= n; i++) {
        const uint8_t *e = pack + 16 + 16 * i;
        if (memcmp(e, id, 4)) continue;
        uint32_t off = get32(e + 4), l = get32(e + 8);
        if (off > n || l > n - off) { *err = "a chunk past the file's end"; return 0; }
        if (pack_crc32(pack + off, l) != get32(e + 12)) { *err = "a chunk's CRC32 is wrong (the file is damaged)"; return 0; }
        *len = l;
        return pack + off;
    }
    *err = "a chunk is missing";
    return 0;
}

size_t pack_make(const uint8_t *rom, uint8_t *out) { return make(rom, out, 1); }
size_t pack_make_data(const uint8_t *rom, uint8_t *out) { return make(rom, out, 0); }

const uint8_t *pack_tiles(const uint8_t *pack, size_t n, uint32_t *len)
{
    const char *err = 0;
    const uint8_t *t = chunk(pack, n, "TILE", len, &err);
    return t && *len == (uint32_t)PACK_TILE_BLOCKS * (4 + 8192) ? t : 0;
}

const int8_t *pack_waves(const uint8_t *pack, size_t n)
{
    const char *err = 0;
    uint32_t len;
    const uint8_t *w = chunk(pack, n, "WAVE", &len, &err);
    return w && len == (uint32_t)PACK_PATCHES * PACK_WAVE ? (const int8_t *)w : 0;
}

void pack_tiles_each(const uint8_t *tiles, uint32_t len, void (*fn)(unsigned block, unsigned phase, const uint8_t *rows))
{
    for (uint32_t o = 0; o + 4 + 8192 <= len; o += 4 + 8192) fn((unsigned)tiles[o] << 8 | tiles[o + 1], tiles[o + 2], tiles + o + 4);
}

const char *pack_load(const uint8_t *pack, size_t n, uint8_t *rom, uint32_t *crc)
{
    const char *err = 0;
    if (n < 16 || memcmp(pack, "NHL94PAK", 8)) return "not an NHL94 asset pack";
    if (get32(pack + 8) != PACK_VERSION) return "an asset pack of another version (make it again from your dump)";
    uint32_t il, dl;
    const uint8_t *info = chunk(pack, n, "INFO", &il, &err);
    if (!info || il < 4) return err ? err : "INFO is short";
    const uint8_t *data = chunk(pack, n, "DATA", &dl, &err);
    if (!data) return err;
    unsigned want = 0;
    for (unsigned pg = 0; pg < PACK_ROM / PACK_PAGE; pg++) want += kept(pg);
    if (dl != want * PACK_PAGE) return "DATA is not this program's pages (make the pack again with this version)";
    memset(rom, 0, PACK_ROM);
    for (unsigned pg = 0; pg < PACK_ROM / PACK_PAGE; pg++)
        if (kept(pg)) { memcpy(rom + pg * PACK_PAGE, data, PACK_PAGE); data += PACK_PAGE; }
    /* a page left out: blank, but for the sum of its longs in its first (the game's power-on check adds
     * up every long of the cartridge: its sum comes out as the cartridge's) */
    for (uint32_t i = 4; i + 8 <= il; i += 8) {
        uint32_t at = get32(info + i);
        if (at >= PACK_ROM || (at & (PACK_PAGE - 1)) || kept(at / PACK_PAGE)) return "INFO names a page the pack keeps";
        put32(rom + at, get32(info + i + 4));
    }
    if (crc) *crc = get32(info);
    return 0;
}
