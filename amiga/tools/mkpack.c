/* The asset pack from your own cartridge dump, on the host (amiga/host/pack.h; on the Amiga, NHL94VFY
 * INSTALL makes the same). Private, as the dump is: never in git, never on a released disk.
 * Usage: mkpack [-d] DUMP OUT.pak [HALF1 HALF2]  (the halves: for the two floppies NHL94PAKA and NHL94PAKB;
 * -d: INFO and DATA only, the one-disk build's, amiga/tools/mkonedisk.sh) */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "pack.h"

#define ROM_BYTES 0x100000u
#define ROM_CRC 0x9438F5DDu

static int save(const char *path, const uint8_t *b, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(b, 1, n, f) != n) { fprintf(stderr, "mkpack: cannot write %s\n", path); if (f) fclose(f); return 0; }
    return fclose(f) == 0;
}

int main(int argc, char **argv)
{
    int data_only = argc > 1 && !strcmp(argv[1], "-d");
    if (data_only) { argv++; argc--; }
    if (argc != 3 && argc != 5) { fprintf(stderr, "usage: mkpack DUMP OUT.pak [HALF1 HALF2]\n"); return 2; }
    static uint8_t rom[ROM_BYTES + 1];
    FILE *f = fopen(argv[1], "rb");
    size_t n = f ? fread(rom, 1, sizeof rom, f) : 0;
    if (f) fclose(f);
    if (n != ROM_BYTES || pack_crc32(rom, ROM_BYTES) != ROM_CRC) {
        fprintf(stderr, "mkpack: %s is not the 1 MB US/Europe NHL '94 cartridge (CRC32 9438F5DD)\n", argv[1]);
        return 1;
    }
    uint8_t *pk = malloc(pack_bound()), *back = malloc(ROM_BYTES);
    if (!pk || !back) return 1;
    size_t pn = data_only ? pack_make_data(rom, pk) : pack_make(rom, pk);
    const char *err = pack_load(pk, pn, back, 0);         /* (read back, as the Amiga will) */
    if (err) { fprintf(stderr, "mkpack: the pack does not read back: %s\n", err); return 1; }
    if (!save(argv[2], pk, pn)) return 1;
    if (argc == 5 && !(save(argv[3], pk, pn / 2) && save(argv[4], pk + pn / 2, pn - pn / 2))) return 1;
    printf("mkpack: %s, %lu bytes\n", argv[2], (unsigned long)pn);
    return 0;
}
