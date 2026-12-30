#include "bio.h"

/* ================= history graph ================= */
void ancestors(const char *start, Set *s) {
    char **st = xm(sizeof(char *));
    int n = 0, cap2 = 1;
    st[n++] = xs(start);
    while (n) {
        char *h = st[--n];
        if (sadd(s, h)) {
            Cm c;
            rcm(h, &c);
            for (int i = 0; i < c.np; i++) {
                if (n == cap2) {
                    cap2 *= 2;
                    st = xr(st, cap2 * sizeof(char *));
                }
                st[n++] = xs(c.par[i]);
            }
        }
        free(h);
    }
    free(st);
}
int is_anc(const char *a, const char *b) {
    Set s = {0};
    ancestors(b, &s);
    return shas(&s, a);
}
/* closest common ancestor by commit timestamp; on criss-cross pick the newest common one (stable: lexicographically largest id on ties) */
char *merge_base(const char *a, const char *b) {
    Set sa = {0}, sb = {0};
    ancestors(a, &sa);
    ancestors(b, &sb);
    char *best = NULL;
    long best_ts = -1;
    for (int i = 0; i < sa.c; i++)
        if (sa.used[i] && shas(&sb, sa.k[i])) {
            Cm c;
            rcm(sa.k[i], &c);
            if (c.ts > best_ts || (c.ts == best_ts && best && strcmp(sa.k[i], best) > 0)) {
                best_ts = c.ts;
                free(best);
                best = xs(sa.k[i]);
            } else if (!best)
                best = xs(sa.k[i]);
        }
    return best;
}
