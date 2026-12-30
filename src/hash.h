/* SHA-1, SHA-256 and hex helpers */
#ifndef BIO_HASH_H
#define BIO_HASH_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t h[5];
    uint8_t b[64];
    size_t bl;
    uint64_t n;
} S1;
typedef struct {
    uint32_t h[8];
    uint8_t b[64];
    size_t bl;
    uint64_t n;
} S256;

void sha256(const void *d, size_t n, uint8_t o[32]);
void sha1(const void *d, size_t n, uint8_t o[20]);
void s1_init(S1 *s);
void s1_add(S1 *s, const void *d, size_t n);
void s1_end(S1 *s, uint8_t o[20]);
void tohex(const uint8_t *o, int n, char *out);
int hexval(int c);
void hex2raw(const char *h, uint8_t *o, int n);
void hashhex(const void *d, size_t n, char h[65]);
int hex_len(const char *s, size_t want);
int is_id(const char *s);
void s256_init(S256 *s);
void s256_add(S256 *s, const void *d, size_t n);
void s256_end(S256 *s, char hex[65]);

#endif
