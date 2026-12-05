/* The asset pack (amiga/host/pack.c): what the game reads of the user's own cartridge, made once from
 * their dump and loaded in its place. Private, as the dump is: never in git, never on a released disk
 * (amiga/tools/noretail.py). Portable C: the Amiga program (NHL94VFY PACK, and its loader), the host's
 * amiga/tools/mkpack and amiga/tools/halcheck (HALCHECK_PACK=1).
 *
 * Big-endian, in chunks: "NHL94PAK", the format's version (a long), the chunks' count (a long), then
 * each chunk's id (four letters), offset and length in the file and CRC32 (longs each). Chunks:
 *   INFO  the dump's CRC32 (the cartridge it was made from); then for each page left out, its address and
 *         the sum of its longs (the power-on check's: written in the blank page's first long)
 *   DATA  the cartridge's pages the game reads (amiga/host/pack_pages.h), page after page in order
 *   TILE  the display's tile cache, made ahead (amiga/host/disp_core.c tile_planar): for each block in
 *         pack_pages.h's list, its number (a word), its tiles' start in 32 (a byte), a spare byte, then
 *         its 256 tiles' rows as planar longs (8 KB)
 *   WAVE  the FM patches as Paula's waveforms (amiga/host/fmpatch.c fm_render): each of the 256, its five
 *         lengths (128, 64, 32, 16, 8 bytes) one after the other */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define PACK_VERSION 1
uint32_t pack_crc32(const uint8_t *b, size_t n);
size_t pack_bound(void);                                       /* the largest a pack can be, bytes */
/* the pack of a 1 MB cartridge image into out (pack_bound() bytes): its length */
size_t pack_make(const uint8_t *rom, uint8_t *out);
size_t pack_make_data(const uint8_t *rom, uint8_t *out);  /* INFO and DATA only (the one-disk build: TILE and WAVE made as the game goes) */
/* a pack into a 1 MB cartridge image (the pages it does not keep zero): 0 if good, else what is wrong */
const char *pack_load(const uint8_t *pack, size_t n, uint8_t *rom, uint32_t *crc);
/* the TILE chunk (checked), NULL if absent or not this program's; and each block of it to fn */
const uint8_t *pack_tiles(const uint8_t *pack, size_t n, uint32_t *len);
/* the WAVE chunk (checked): 256 patches of 248 bytes, NULL if absent */
const int8_t *pack_waves(const uint8_t *pack, size_t n);
void pack_tiles_each(const uint8_t *tiles, uint32_t len, void (*fn)(unsigned block, unsigned phase, const uint8_t *rows));
