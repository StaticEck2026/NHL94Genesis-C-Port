/* NHL94RUN: the one-disk build's launcher (amiga/tools/mkonedisk.sh). That disk carries the program and
 * the program deflated (NHL94VFY.z: "NHLZ", the length unpacked, then a raw deflate stream) and the
 * cartridge's segment file (nhl94.seg, read by NHL94VFY from the disk as the game needs it: amiga/notes/
 * chip_budget.md step 5b); this unpacks the program into RAM: (where it runs; NHL94VFY UNLOAD deletes
 * that copy once loaded), with the save and the host menu's settings. NHL94RUN SAVE puts those two, and the log, back on the disk after the game. A private
 * disk, as the pack is: made from the user's own dump, never published. */
#include <stdlib.h>
#include <string.h>
#include "amiga.h"
#include "libc_amiga.h"
#include "inflate.h"

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static int unpack(const char *from, const char *to)
{
    ULONG n = 0;
    uint8_t *in = libc_load(from, &n);
    if (!in) { libc_write("NHL94RUN: cannot read "); libc_write(from); libc_write("\n"); return 0; }
    if (n < 8 || memcmp(in, "NHLZ", 4)) { libc_write("NHL94RUN: not a packed file: "); libc_write(from); libc_write("\n"); free(in); return 0; }
    uint32_t len = get32(in + 4);
    uint8_t *out = malloc(len + 1);
    long got = out ? inflate_raw(in + 8, n - 8, out, len) : -1;
    free(in);
    int ok = got == (long)len && libc_save(to, out, len);
    if (!ok) { libc_write("NHL94RUN: could not unpack "); libc_write(from); libc_write(got < 0 ? " (damaged, or not enough memory)\n" : "\n"); }
    free(out);
    return ok;
}

static void copy(const char *from, const char *to)        /* (a file that is not there: nothing) */
{
    ULONG n = 0;
    void *b = libc_load(from, &n);
    if (b) { libc_save(to, b, n); free(b); }
}

LONG amiga_main(const char *args, LONG arglen);
LONG amiga_main(const char *args, LONG arglen)
{
    SysBase = *(void **)4;
    DOSBase = (void *)CALL(SysBase, LVO_OpenLibrary, REG(A1, "dos.library"), REG(D0, 36));
    if (!DOSBase) return 20;
    if (arglen >= 4 && !memcmp(args, "SAVE", 4)) {        /* after the game: the save and the settings back on the disk */
        copy("RAM:NHL94.sav", "PROGDIR:NHL94.sav");
        copy("RAM:NHL94.prefs", "PROGDIR:NHL94.prefs");
        copy("RAM:NHL94VFY.log", "PROGDIR:NHL94VFY.log");   /* (and the log: what happened, on the disk) */
        return 0;
    }
    libc_write("NHL94RUN: unpacking the game into RAM: ...\n");
    if (!unpack("PROGDIR:NHL94VFY.z", "RAM:NHL94VFY")) return 20;
    copy("PROGDIR:NHL94.sav", "RAM:NHL94.sav");
    copy("PROGDIR:NHL94.prefs", "RAM:NHL94.prefs");
    libc_write("NHL94RUN: done\n");
    return 0;
}
