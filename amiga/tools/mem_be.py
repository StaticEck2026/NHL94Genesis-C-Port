#!/usr/bin/env python3
"""D-4 for the Amiga build only, without changing src/: copy src/*.c and src/*.h to OUTDIR and rewrite
src/mem.h's work RAM accessors for a big-endian machine, where struct g already sits at the 68000's
offsets in the machine's own byte order (ram_host_ is the identity there, src/ram.c ram_map).

  ram_byte_  &g + offset, without the 128 KB ram_host_ table lookup
  r16, r32   one load each instead of two or four byte loads
  w16, w32   one store each
  m8         a 68000 address that may be the cartridge's or RAM's: the cartridge is tried first (one
             compare for most reads instead of two)
  m16, m32   one load when the whole value is in the cartridge or in RAM, else byte by byte as before

In src/middle.c, remap (tiles through a colour table, the largest part of a rink load on the 68020) is
made weak, so amiga/host/hot.c's replacement is linked instead; the original stays as the reference.

The game's code is the same; only how a RAM access is carried out differs. Gate A-LOGIC (every pass's
work RAM hash against the reference) checks the result on every build. Each rewrite must match
src/mem.h exactly, so a change upstream stops the build instead of being silently missed.
Usage: mem_be.py SRCDIR OUTDIR"""
import glob
import os
import shutil
import sys

REWRITES = [
    ("static inline uint8_t *ram_byte_(rp p, int32_t off) { return (uint8_t *)&g + ram_host_[(uint16_t)(p.o + off)]; }",
     "static inline uint8_t *ram_byte_(rp p, int32_t off) { return (uint8_t *)&g + (uint16_t)(p.o + off); }   /* (amiga/tools/mem_be.py: big-endian identity) */"),
    ("static inline uint16_t r16(rp p, int32_t off) { return (uint16_t)(r8(p, off) << 8 | r8(p, off + 1)); }",
     "static inline uint16_t r16(rp p, int32_t off) { uint16_t v; __builtin_memcpy(&v, ram_byte_(p, off), 2); return v; }"),
    ("static inline uint32_t r32(rp p, int32_t off) { return (uint32_t)r16(p, off) << 16 | r16(p, off + 2); }",
     "static inline uint32_t r32(rp p, int32_t off) { uint32_t v; __builtin_memcpy(&v, ram_byte_(p, off), 4); return v; }"),
    ("static inline void w16(rp p, int32_t off, uint16_t v) { w8(p, off, (uint8_t)(v >> 8)); w8(p, off + 1, (uint8_t)v); }",
     "static inline void w16(rp p, int32_t off, uint16_t v) { __builtin_memcpy(ram_byte_(p, off), &v, 2); }"),
    ("static inline void w32(rp p, int32_t off, uint32_t v) { w16(p, off, (uint16_t)(v >> 16)); w16(p, off + 2, (uint16_t)v); }",
     "static inline void w32(rp p, int32_t off, uint32_t v) { __builtin_memcpy(ram_byte_(p, off), &v, 4); }"),
    ("static inline uint8_t m8(uint32_t a) { return is_ram(a) ? r8(ram_at(a), 0) : rom_ptr(a & 0xFFFFFF)[0]; }",
     "static inline uint8_t m8(uint32_t a) { uint32_t x = a & 0xFFFFFF; return x < ROM_SIZE ? rom_ptr(x)[0] : is_ram(a) ? r8(ram_at(a), 0) : rom_ptr(x)[0]; }"),
    ("static inline uint16_t m16(uint32_t a) { return (uint16_t)(m8(a) << 8 | m8(a + 1)); }",
     "static inline uint16_t m16(uint32_t a)\n{\n"
     "    uint32_t x = a & 0xFFFFFF;\n    uint16_t v;\n"
     "    if (x < ROM_SIZE - 1) { __builtin_memcpy(&v, rom_ptr(x), 2); return v; }\n"
     "    if (x >= 0xE00000 && (uint16_t)x < 0xFFFF) { __builtin_memcpy(&v, (const uint8_t *)&g + (uint16_t)x, 2); return v; }\n"
     "    return (uint16_t)(m8(a) << 8 | m8(a + 1));\n}"),
    ("static inline uint32_t m32(uint32_t a) { return (uint32_t)m16(a) << 16 | m16(a + 2); }",
     "static inline uint32_t m32(uint32_t a)\n{\n"
     "    uint32_t x = a & 0xFFFFFF, v;\n"
     "    if (x < ROM_SIZE - 3) { __builtin_memcpy(&v, rom_ptr(x), 4); return v; }\n"
     "    if (x >= 0xE00000 && (uint16_t)x < 0xFFFD) { __builtin_memcpy(&v, (const uint8_t *)&g + (uint16_t)x, 4); return v; }\n"
     "    return (uint32_t)m16(a) << 16 | m16(a + 2);\n}"),
]

# the 128 KB ram_host_ table (src/ram.c) left out: on a big-endian machine it is the identity (the
# Chip RAM budget of a 2 MB A1200: work RAM is packed and unpacked by copying, ram_bytes checks bounds)
FILE_REWRITES = {
    'ram.c': [
        ("uint16_t ram_host_[RAM_SIZE];", "/* (amiga/tools/mem_be.py: no ram_host_ table on a big-endian machine, the identity) */"),
        ("    for (uint32_t a = 0; a < RAM_SIZE; a++) ram_host_[a] = (uint16_t)a;\n", ""),
        ("    for (uint32_t a = 0; a < RAM_SIZE; a++) out[a] = b[ram_host_[a]];", "    __builtin_memcpy(out, b, RAM_SIZE);"),
        ("    for (uint32_t a = 0; a < RAM_SIZE; a++) b[ram_host_[a]] = in[a];", "    __builtin_memcpy(b, in, RAM_SIZE);"),
    ],
    'rom.h': [
        # (the cartridge in segments, amiga/notes/chip_budget.md step 5: each 256-byte block where it is kept,
        # in the buffer of the segment it belongs to; a segment is cut only where one of the game's objects
        # starts (amiga/host/romseg.h), so a pointer the game walks stays in its segment's buffer)
        ("    if (addr < ROM_SIZE) return rom_cart + addr;",
         "    if (addr < ROM_SIZE) { const uint8_t *b = rom_blk[addr >> 8]; return (b ? b : rom_blk_in(addr >> 8)) + (addr & 255); }"),
        ("int rom_load(const char *path);",
         "int rom_load(const char *path);\n#define ROM_SEGMENTED 1\n"
         "extern const uint8_t *rom_blk[ROM_SIZE >> 8];      /* (amiga/tools/mem_be.py: each 256-byte block of the cartridge where it is kept, NULL if not) */\n"
         "extern uint8_t rom_blk_run[ROM_SIZE >> 8];         /* (the blocks after it in the same buffer, at most 255) */\n"
         "const uint8_t *rom_blk_in(uint32_t blk);         /* (a block not kept: its segment loaded, the platform's) */\n"
         "static inline uint32_t rom_contig(uint32_t addr) { return ((uint32_t)rom_blk_run[addr >> 8] + 1) * 256 - (addr & 255); }   /* (the bytes from addr in one buffer: addr's block kept) */"),
    ],
    'mem.h': [
        ("        if (p.o + i >= RAM_SIZE || ram_host_[p.o + i] != p.o + i) ram_bytes_fail_(p, n);",
         "        if (p.o + i >= RAM_SIZE) ram_bytes_fail_(p, n);   /* (big-endian: every byte is the machine's) */"),
    ],
}

# routines replaced for the 68020 (amiga/host/hot.c): made weak in the copy, src/ unchanged
WEAK = {
    'middle.c': ["void remap(uint32_t src, uint32_t table, uint16_t words, uint16_t vram)\n{"],
    'checksum.c': ["void ValidationRoutine(void)\n{"],
}


def main(src, out, rom_only=False):
    os.makedirs(out, exist_ok=True)
    for f in glob.glob(os.path.join(src, '*.c')) + glob.glob(os.path.join(src, '*.h')):
        dst = os.path.join(out, os.path.basename(f))
        data = open(f).read()
        if rom_only:                                      # (--rom-only: the host's segment check, amiga/tools/halcheck.sh)
            for old, new in FILE_REWRITES['rom.h'] if os.path.basename(f) == 'rom.h' else []:
                data = data.replace(old, new)
        elif os.path.basename(f) == 'mem.h':
            for old, new in REWRITES:
                if data.count(old) != 1:
                    sys.exit('mem_be.py: src/mem.h no longer has: ' + old[:70])
                data = data.replace(old, new)
        for old, new in [] if rom_only else FILE_REWRITES.get(os.path.basename(f), []):
            if data.count(old) != 1:
                sys.exit('mem_be.py: src/%s no longer has: %s' % (os.path.basename(f), old[:70]))
            data = data.replace(old, new)
        for sig in [] if rom_only else WEAK.get(os.path.basename(f), []):
            if data.count(sig) != 1:
                sys.exit('mem_be.py: src/%s no longer has: %s' % (os.path.basename(f), sig.split('\n')[0]))
            data = data.replace(sig, '__attribute__((weak)) ' + sig)
        if not os.path.exists(dst) or open(dst).read() != data:
            open(dst, 'w').write(data)


if __name__ == '__main__':
    args = [a for a in sys.argv[1:] if a != '--rom-only']
    if len(args) != 2:
        sys.exit(__doc__)
    main(args[0], args[1], '--rom-only' in sys.argv)
