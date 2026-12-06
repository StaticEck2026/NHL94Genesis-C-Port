/* 64-bit multiply and divide without the 68020's 64-bit mulu.l / divu.l forms, which a 68060 does not have
 * (they trap there, vector 61: "Program failed (error #8000003D)" with no 68060.library). These take the
 * place of libgcc's __muldi3, __udivdi3, __umoddi3, __divdi3 and __moddi3, which use them. */
#include <stdint.h>

unsigned long long __muldi3(unsigned long long a, unsigned long long b);
unsigned long long __udivdi3(unsigned long long n, unsigned long long d);
unsigned long long __umoddi3(unsigned long long n, unsigned long long d);
long long __divdi3(long long n, long long d);
long long __moddi3(long long n, long long d);

static unsigned long long mul32(uint32_t a, uint32_t b)   /* 32 x 32 -> 64 by 16-bit halves (mulu.w) */
{
    uint32_t al = a & 0xFFFF, ah = a >> 16, bl = b & 0xFFFF, bh = b >> 16;
    uint32_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    uint32_t mid = lh + (ll >> 16), carry = 0;
    mid += hl;
    if (mid < hl) carry = 0x10000;
    return (unsigned long long)(hh + (mid >> 16) + carry) << 32 | (uint32_t)(mid << 16 | (ll & 0xFFFF));
}
unsigned long long __muldi3(unsigned long long a, unsigned long long b)
{
    uint32_t al = (uint32_t)a, ah = (uint32_t)(a >> 32), bl = (uint32_t)b, bh = (uint32_t)(b >> 32);
    unsigned long long r = mul32(al, bl);
    return r + ((unsigned long long)(al * bh + ah * bl) << 32);
}
static unsigned long long udivmod(unsigned long long n, unsigned long long d, unsigned long long *rem)
{
    uint32_t nh = (uint32_t)(n >> 32), dh = (uint32_t)(d >> 32), dl = (uint32_t)d;
    if (!nh && !dh) {                                     /* (both fit 32 bits: one divide) */
        uint32_t nl = (uint32_t)n;
        if (rem) *rem = dl ? nl % dl : 0;
        return dl ? nl / dl : 0;
    }
    unsigned long long q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = r << 1 | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1ull << i; }
    }
    if (rem) *rem = r;
    return q;
}
unsigned long long __udivdi3(unsigned long long n, unsigned long long d) { return udivmod(n, d, 0); }
unsigned long long __umoddi3(unsigned long long n, unsigned long long d) { unsigned long long r; udivmod(n, d, &r); return r; }
long long __divdi3(long long n, long long d)
{
    int neg = (n < 0) != (d < 0);
    unsigned long long q = udivmod(n < 0 ? 0ull - (unsigned long long)n : (unsigned long long)n, d < 0 ? 0ull - (unsigned long long)d : (unsigned long long)d, 0);
    return (long long)(neg ? 0ull - q : q);
}
long long __moddi3(long long n, long long d)
{
    unsigned long long r;
    udivmod(n < 0 ? 0ull - (unsigned long long)n : (unsigned long long)n, d < 0 ? 0ull - (unsigned long long)d : (unsigned long long)d, &r);
    return (long long)(n < 0 ? 0ull - r : r);
}
