/* RFC 1951's decoder: see inflate.h. Stored, fixed and dynamic blocks; a Huffman code of up to FB bits
 * found at once in a table (the stream's next FB bits), a longer one by canonical counts a bit at a time. */
#include "inflate.h"

struct bits { const uint8_t *in; size_t len, pos; uint32_t buf; int n; int bad; };

static void fill(struct bits *b)                          /* (as many whole bytes as fit, while there are any) */
{
    while (b->n <= 24 && b->pos < b->len) { b->buf |= (uint32_t)b->in[b->pos++] << b->n; b->n += 8; }
}

static int need(struct bits *b, int n)                    /* n bits (up to 16), the first in the low bit */
{
    if (b->n < n) {
        fill(b);
        if (b->n < n) { b->bad = 1; return 0; }
    }
    int v = (int)(b->buf & ((1u << n) - 1));
    b->buf >>= n;
    b->n -= n;
    return v;
}

#define FB 10                                             /* (bits looked up at once) */
struct huff { short count[16]; short sym[288]; uint16_t fast[1 << FB]; };   /* codes of each length; the symbols in code order; the table: symbol | length << 12, 0 longer */

static int build(struct huff *h, const unsigned char *lens, int n)
{
    short off[16];
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[lens[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int i = 1; i < 16; i++) { left <<= 1; left -= h->count[i]; if (left < 0) return -1; }   /* (over-subscribed) */
    off[1] = 0;
    for (int i = 1; i < 15; i++) off[i + 1] = (short)(off[i] + h->count[i]);
    for (int i = 0; i < n; i++) if (lens[i]) h->sym[off[lens[i]]++] = (short)i;
    /* the table: each code (canonical: by length, then symbol) bit-reversed (the stream gives a code's
     * first bit first, into the low bit), every entry whose low bits are it */
    for (int i = 0; i < (1 << FB); i++) h->fast[i] = 0;
    int code = 0;
    for (int len = 1, k = 0; len <= FB; len++) {
        for (int c = 0; c < h->count[len]; c++, k++, code++) {
            int r = 0;
            for (int i = 0; i < len; i++) r |= ((code >> i) & 1) << (len - 1 - i);
            for (int i = r; i < (1 << FB); i += 1 << len) h->fast[i] = (uint16_t)(h->sym[k] | len << 12);
        }
        code <<= 1;
    }
    return 0;
}

static int decode(struct bits *b, const struct huff *h)
{
    if (b->n < FB) fill(b);
    unsigned e = h->fast[b->buf & ((1u << FB) - 1)];
    if (e && (int)(e >> 12) <= b->n) { b->buf >>= e >> 12; b->n -= (int)(e >> 12); return (int)(e & 0xFFF); }
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= need(b, 1);
        int count = h->count[len];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
        if (b->bad) return -1;
    }
    b->bad = 1;
    return -1;
}

static const short len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
static const short len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
static const unsigned short dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537,
                                              2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
static const short dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };

static int codes(struct bits *b, const struct huff *lit, const struct huff *dist, uint8_t *out, size_t cap, size_t *o)
{
    for (;;) {
        int s = decode(b, lit);
        if (s < 0 || b->bad) return -1;
        if (s < 256) { if (*o >= cap) return -1; out[(*o)++] = (uint8_t)s; continue; }
        if (s == 256) return 0;
        s -= 257;
        if (s >= 29) return -1;
        int len = len_base[s] + need(b, len_extra[s]);
        int d = decode(b, dist);
        if (d < 0 || d >= 30 || b->bad) return -1;
        size_t dd = (size_t)dist_base[d] + (size_t)need(b, dist_extra[d]);
        if (b->bad || dd > *o || *o + (size_t)len > cap) return -1;
        for (int i = 0; i < len; i++, (*o)++) out[*o] = out[*o - dd];
    }
}

long inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    struct bits b = { in, in_len, 0, 0, 0, 0 };
    static struct huff lit, dist;
    size_t o = 0;
    int last;
    do {
        last = need(&b, 1);
        int type = need(&b, 2);
        if (b.bad) return -1;
        if (type == 0) {                                  /* stored: to a byte, then its length and the bytes */
            b.pos -= (size_t)(b.n / 8); b.buf = 0; b.n = 0;   /* (the bytes read ahead given back; the rest of this one dropped) */
            if (b.pos + 4 > b.len) return -1;
            unsigned n = (unsigned)b.in[b.pos] | (unsigned)b.in[b.pos + 1] << 8, nn = (unsigned)b.in[b.pos + 2] | (unsigned)b.in[b.pos + 3] << 8;
            b.pos += 4;
            if ((n ^ 0xFFFF) != nn || b.pos + n > b.len || o + n > out_cap) return -1;
            for (unsigned i = 0; i < n; i++) out[o++] = b.in[b.pos++];
        } else if (type == 1) {                           /* fixed codes */
            static int made;
            static struct huff flit, fdist;
            if (!made) {
                unsigned char l[288];
                for (int i = 0; i < 144; i++) l[i] = 8;
                for (int i = 144; i < 256; i++) l[i] = 9;
                for (int i = 256; i < 280; i++) l[i] = 7;
                for (int i = 280; i < 288; i++) l[i] = 8;
                build(&flit, l, 288);
                for (int i = 0; i < 30; i++) l[i] = 5;
                build(&fdist, l, 30);
                made = 1;
            }
            if (codes(&b, &flit, &fdist, out, out_cap, &o)) return -1;
        } else if (type == 2) {                           /* dynamic codes */
            static const unsigned char order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            int nlen = need(&b, 5) + 257, ndist = need(&b, 5) + 1, ncode = need(&b, 4) + 4;
            if (b.bad || nlen > 286 || ndist > 30) return -1;
            unsigned char l[320];
            for (int i = 0; i < 19; i++) l[i] = 0;
            for (int i = 0; i < ncode; i++) l[order[i]] = (unsigned char)need(&b, 3);
            struct huff cl;
            if (build(&cl, l, 19)) return -1;
            for (int i = 0; i < nlen + ndist;) {
                int s = decode(&b, &cl);
                if (s < 0 || b.bad) return -1;
                if (s < 16) { l[i++] = (unsigned char)s; continue; }
                int rep, v = 0;
                if (s == 16) { if (!i) return -1; v = l[i - 1]; rep = 3 + need(&b, 2); }
                else if (s == 17) rep = 3 + need(&b, 3);
                else rep = 11 + need(&b, 7);
                if (i + rep > nlen + ndist) return -1;
                while (rep--) l[i++] = (unsigned char)v;
            }
            if (!l[256]) return -1;
            if (build(&lit, l, nlen) || build(&dist, l + nlen, ndist)) return -1;
            if (codes(&b, &lit, &dist, out, out_cap, &o)) return -1;
        } else return -1;
    } while (!last);
    return (long)o;
}
