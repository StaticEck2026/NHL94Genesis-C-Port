#!/usr/bin/env bash
# The one-disk build: a PRIVATE bootable ADF with the game and its asset pack, made from your own
# cartridge dump (never published, never committed; *.adf under build/ is ignored). On it: NHL94RUN
# (the launcher), NHL94VFY.z (the program deflated: "NHLZ", the length unpacked, a raw deflate stream),
# nhl94.seg (the cartridge in the segments of host/romseg_gen.h, each deflated on its own, read from
# this disk as the game needs them: amiga/notes/chip_budget.md step 5b), the boot script
# disk/s/Startup-OneDisk, ReadMe and Credits.txt. At boot the program is unpacked into RAM: and runs
# from there; the tiles and FM patches the full pack carries ready are made as the game goes.
# Usage: mkonedisk.sh DUMP BUILD_DIR VERSION OUT.adf  (run from amiga/)
set -euo pipefail
cd "$(dirname "$0")/.."
DUMP=$1 B=$2 VERSION=$3 OUT=$4
tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT
python3 -I - "$B/NHL94VFY" "$tmp/NHL94VFY.z" "$DUMP" host/romseg_gen.h "$tmp/nhl94.seg" <<'PY'
import re, struct, sys, zlib
def deflate(d):
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    return c.compress(d) + c.flush()
d = open(sys.argv[1], 'rb').read()
open(sys.argv[2], 'wb').write(b'NHLZ' + struct.pack('>I', len(d)) + deflate(d))
rom = open(sys.argv[3], 'rb').read()
if len(rom) != 0x100000 or zlib.crc32(rom) != 0x9438F5DD:
    sys.exit('mkonedisk: not the 1 MB US/Europe NHL 94 cartridge (CRC32 9438F5DD)')
cuts = [int(x, 16) for x in re.findall(r'0x([0-9A-F]{5,6})', open(sys.argv[4]).read().split('{', 1)[1])]
streams = []
for a, b in zip(cuts, cuts[1:]):                          # (each segment's blocks, and 4 bytes more: verify.c's seg_len)
    lo, hi = a & ~255, (b + 255) & ~255
    streams.append(deflate(rom[lo:hi + (4 if hi < len(rom) else 0)]))
n = len(streams)
head = b'NHL94SEG' + struct.pack('>III', 1, 0x9438F5DD, n) + b''.join(struct.pack('>I', c) for c in cuts)
at = len(head) + 8 * n
index = b''
for st in streams:
    index += struct.pack('>II', at, len(st))
    at += len(st)
open(sys.argv[5], 'wb').write(head + index + b''.join(streams))
print('mkonedisk: nhl94.seg, %d segments, %d KB' % (n, at >> 10))
PY
rm -f "$OUT"
xdftool "$OUT" create + format NHL94AGA ffs + boot install \
    + write "$B/NHL94RUN" NHL94RUN + write "$tmp/NHL94VFY.z" NHL94VFY.z + write "$tmp/nhl94.seg" nhl94.seg \
    + makedir s + write disk/s/Startup-OneDisk s/Startup-Sequence \
    + write disk/ReadMe ReadMe + write disk/Credits.txt Credits.txt
xdftool "$OUT" info | tail -3
sha256sum "$OUT"
