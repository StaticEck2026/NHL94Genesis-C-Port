#!/usr/bin/env bash
# The one-disk build: a PRIVATE bootable ADF with the game and its asset pack, made from your own
# cartridge dump (never published, never committed; *.adf under build/ is ignored). On it: NHL94RUN
# (the launcher), NHL94VFY.z and nhl94.pak.z (the program and the pack's INFO and DATA, deflated:
# "NHLZ", the length unpacked, a raw deflate stream), the boot script disk/s/Startup-OneDisk, ReadMe
# and Credits.txt. At boot they are unpacked into RAM: and the game runs from there; the tiles and FM
# patches the full pack carries ready are made as the game goes, as with a dump.
# Usage: mkonedisk.sh DUMP BUILD_DIR VERSION OUT.adf  (run from amiga/)
set -euo pipefail
cd "$(dirname "$0")/.."
DUMP=$1 B=$2 VERSION=$3 OUT=$4
tmp=$(mktemp -d)
trap 'rm -r "$tmp"' EXIT
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Ihost -o "$tmp/mkpack" tools/mkpack.c host/pack.c host/fmpatch.c
"$tmp/mkpack" -d "$DUMP" "$tmp/nhl94.pak"
python3 -I - "$B/NHL94VFY" "$tmp/NHL94VFY.z" "$tmp/nhl94.pak" "$tmp/nhl94.pak.z" <<'PY'
import struct, sys, zlib
for src, dst in ((sys.argv[1], sys.argv[2]), (sys.argv[3], sys.argv[4])):
    d = open(src, 'rb').read()
    c = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    open(dst, 'wb').write(b'NHLZ' + struct.pack('>I', len(d)) + c.compress(d) + c.flush())
PY
rm -f "$OUT"
xdftool "$OUT" create + format NHL94AGA ffs + boot install \
    + write "$B/NHL94RUN" NHL94RUN + write "$tmp/NHL94VFY.z" NHL94VFY.z + write "$tmp/nhl94.pak.z" nhl94.pak.z \
    + makedir s + write disk/s/Startup-OneDisk s/Startup-Sequence \
    + write disk/ReadMe ReadMe + write disk/Credits.txt Credits.txt
xdftool "$OUT" info | tail -3
sha256sum "$OUT"
