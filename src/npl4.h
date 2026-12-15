/* Bounded LZ4 block decoder + Adler-32 for NVL1 frames.
 * Algorithm adapted from CPyMO NDS npl4-reader (AGPL-3.0-or-later / independent NPL4 reader). */
#ifndef NPL4_H
#define NPL4_H

#include <cstdint>
#include <cstring>

static inline uint32_t npl_crc(const uint8_t *p, unsigned n)
{
    uint32_t a = 1, b = 0;
    while (n)
    {
        unsigned k = n > 4096 ? 4096 : n;
        n -= k;
        while (k >= 8)
        {
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            a += *p++; b += a;
            k -= 8;
        }
        while (k--)
        {
            a += *p++;
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return (b << 16) | a;
}

static inline bool npl_length(const uint8_t *src, unsigned size, unsigned *pos, unsigned *n, unsigned limit)
{
    if (*n != 15)
        return true;
    for (;;)
    {
        if (*pos >= size)
            return false;
        unsigned b = src[(*pos)++];
        *n += b;
        if (*n > limit)
            return false;
        if (b != 255)
            return true;
    }
}

static inline bool npl_decode(const uint8_t *src, unsigned size, uint8_t *dst, unsigned expected)
{
    unsigned ip = 0, op = 0;
    while (ip < size)
    {
        unsigned token = src[ip++];
        unsigned lit = token >> 4;
        if (!npl_length(src, size, &ip, &lit, expected) || lit > size - ip || lit > expected - op)
            return false;
        memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip == size)
            return op == expected;
        if (size - ip < 2)
            return false;
        unsigned offset = src[ip] | (src[ip + 1] << 8);
        ip += 2;
        if (!offset || offset > op)
            return false;
        unsigned match = token & 15;
        if (!npl_length(src, size, &ip, &match, expected) || match + 4 > expected - op)
            return false;
        match += 4;
        unsigned copied = match < offset ? match : offset;
        memcpy(dst + op, dst + op - offset, copied);
        while (copied < match)
        {
            unsigned n = match - copied;
            if (n > copied)
                n = copied;
            memcpy(dst + op + copied, dst + op, n);
            copied += n;
        }
        op += match;
    }
    return op == expected;
}

#endif // NPL4_H
