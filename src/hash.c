#include <ctype.h>
#include <string.h>
#include "hash.h"

/* ================= hashing ================= */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void s256blk(uint32_t *h, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, hh, t1, t2;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = h[0];
    b = h[1];
    c = h[2];
    d = h[3];
    e = h[4];
    f = h[5];
    g = h[6];
    hh = h[7];
    for (i = 0; i < 64; i++) {
        t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
}
void sha256(const void *d, size_t n, uint8_t o[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t *p = d;
    size_t i = 0;
    for (; i + 64 <= n; i += 64)
        s256blk(h, p + i);
    uint8_t t[128] = {0};
    size_t r = n - i;
    if (r)
        memcpy(t, p + i, r);
    t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++)
        t[tl - 1 - k] = bits >> (8 * k);
    s256blk(h, t);
    if (tl == 128)
        s256blk(h, t + 64);
    for (int k = 0; k < 8; k++) {
        o[4 * k] = h[k] >> 24;
        o[4 * k + 1] = h[k] >> 16;
        o[4 * k + 2] = h[k] >> 8;
        o[4 * k + 3] = h[k];
    }
}
static void s1blk(uint32_t *h, const uint8_t *p) {
    uint32_t w[80], a, b, c, d, e, f, k, t;
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (; i < 80; i++) {
        t = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
        w[i] = (t << 1) | (t >> 31);
    }
    a = h[0];
    b = h[1];
    c = h[2];
    d = h[3];
    e = h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }
        t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
        e = d;
        d = c;
        c = (b << 30) | (b >> 2);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}
void sha1(const void *d, size_t n, uint8_t o[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const uint8_t *p = d;
    size_t i = 0;
    for (; i + 64 <= n; i += 64)
        s1blk(h, p + i);
    uint8_t t[128] = {0};
    size_t r = n - i;
    if (r)
        memcpy(t, p + i, r);
    t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++)
        t[tl - 1 - k] = bits >> (8 * k);
    s1blk(h, t);
    if (tl == 128)
        s1blk(h, t + 64);
    for (int k = 0; k < 5; k++) {
        o[4 * k] = h[k] >> 24;
        o[4 * k + 1] = h[k] >> 16;
        o[4 * k + 2] = h[k] >> 8;
        o[4 * k + 3] = h[k];
    }
}
void s1_init(S1 *s) {
    static const uint32_t i0[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    memcpy(s->h, i0, sizeof i0);
    s->bl = 0;
    s->n = 0;
}
void s1_add(S1 *s, const void *d, size_t n) {
    const uint8_t *p = d;
    s->n += n;
    if (s->bl) {
        size_t t = 64 - s->bl;
        if (t > n)
            t = n;
        memcpy(s->b + s->bl, p, t);
        s->bl += t;
        p += t;
        n -= t;
        if (s->bl == 64) {
            s1blk(s->h, s->b);
            s->bl = 0;
        }
    }
    for (; n >= 64; p += 64, n -= 64)
        s1blk(s->h, p);
    if (n) {
        memcpy(s->b, p, n);
        s->bl = n;
    }
}
void s1_end(S1 *s, uint8_t o[20]) {
    uint8_t t[128] = {0};
    size_t r = s->bl;
    memcpy(t, s->b, r);
    t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128;
    uint64_t bits = s->n * 8;
    for (int k = 0; k < 8; k++)
        t[tl - 1 - k] = bits >> (8 * k);
    s1blk(s->h, t);
    if (tl == 128)
        s1blk(s->h, t + 64);
    for (int k = 0; k < 5; k++) {
        o[4 * k] = s->h[k] >> 24;
        o[4 * k + 1] = s->h[k] >> 16;
        o[4 * k + 2] = s->h[k] >> 8;
        o[4 * k + 3] = s->h[k];
    }
}
void tohex(const uint8_t *o, int n, char *out) {
    static const char *x = "0123456789abcdef";
    for (int i = 0; i < n; i++) {
        out[2 * i] = x[o[i] >> 4];
        out[2 * i + 1] = x[o[i] & 15];
    }
    out[2 * n] = 0;
}
int hexval(int c) {
    return isdigit(c)               ? c - '0'
           : (c >= 'a' && c <= 'f') ? c - 'a' + 10
           : (c >= 'A' && c <= 'F') ? c - 'A' + 10
                                    : -1;
}
void hex2raw(const char *h, uint8_t *o, int n) {
    for (int i = 0; i < n; i++)
        o[i] = hexval(h[2 * i]) * 16 + hexval(h[2 * i + 1]);
}
void hashhex(const void *d, size_t n, char h[65]) {
    uint8_t o[32];
    sha256(d, n, o);
    tohex(o, 32, h);
}
/* every id read from a file or from git is checked with these before it is used in a path, a buffer or a command */
int hex_len(const char *s, size_t want) {
    if (strlen(s) != want)
        return 0;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')))
            return 0;
    return 1;
}
int is_id(const char *s) {
    return s && hex_len(s, 64);
}
void s256_init(S256 *s) {
    static const uint32_t i0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, i0, sizeof i0);
    s->bl = 0;
    s->n = 0;
}
void s256_add(S256 *s, const void *d, size_t n) {
    const uint8_t *p = d;
    s->n += n;
    if (s->bl) {
        size_t t = 64 - s->bl;
        if (t > n)
            t = n;
        memcpy(s->b + s->bl, p, t);
        s->bl += t;
        p += t;
        n -= t;
        if (s->bl == 64) {
            s256blk(s->h, s->b);
            s->bl = 0;
        }
    }
    for (; n >= 64; p += 64, n -= 64)
        s256blk(s->h, p);
    if (n) {
        memcpy(s->b, p, n);
        s->bl = n;
    }
}
void s256_end(S256 *s, char hex[65]) {
    uint8_t t[128] = {0}, o[32];
    size_t r = s->bl;
    memcpy(t, s->b, r);
    t[r] = 0x80;
    size_t tl = r < 56 ? 64 : 128;
    uint64_t bits = s->n * 8;
    for (int k = 0; k < 8; k++)
        t[tl - 1 - k] = bits >> (8 * k);
    s256blk(s->h, t);
    if (tl == 128)
        s256blk(s->h, t + 64);
    for (int k = 0; k < 8; k++) {
        o[4 * k] = s->h[k] >> 24;
        o[4 * k + 1] = s->h[k] >> 16;
        o[4 * k + 2] = s->h[k] >> 8;
        o[4 * k + 3] = s->h[k];
    }
    tohex(o, 32, hex);
}
