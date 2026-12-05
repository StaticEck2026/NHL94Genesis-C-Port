/* A raw deflate stream (RFC 1951) decoded: the one-disk build's packed files (amiga/tools/mkonedisk.sh:
 * zlib's deflate without its header, wbits -15). Portable C: the Amiga launcher (NHL94RUN) and the
 * host's check of it against zlib. -> the bytes written, or -1 if the stream is bad or out is short */
#pragma once
#include <stddef.h>
#include <stdint.h>

long inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap);
