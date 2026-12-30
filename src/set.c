#include "bio.h"

static unsigned hstr(const char *s);

static unsigned hstr(const char *s) {
    unsigned h = 5381;
    while (*s)
        h = h * 33 + (unsigned char)*s++;
    return h;
}
int sadd(Set *s, const char *k) {
    if (s->n * 2 >= s->c) {
        Set o = *s;
        s->c = s->c ? s->c * 2 : 256;
        s->n = 0;
        s->k = xm(s->c * 65);
        s->used = xm(s->c);
        memset(s->used, 0, s->c);
        for (int i = 0; i < o.c; i++)
            if (o.used[i])
                sadd(s, o.k[i]);
        free(o.k);
        free(o.used);
    }
    unsigned i = hstr(k) & (s->c - 1);
    while (s->used[i]) {
        if (!strcmp(s->k[i], k))
            return 0;
        i = (i + 1) & (s->c - 1);
    }
    s->used[i] = 1;
    snprintf(s->k[i], 65, "%s", k);
    s->n++;
    return 1;
}
int shas(Set *s, const char *k) {
    if (!s->c)
        return 0;
    unsigned i = hstr(k) & (s->c - 1);
    while (s->used[i]) {
        if (!strcmp(s->k[i], k))
            return 1;
        i = (i + 1) & (s->c - 1);
    }
    return 0;
}
