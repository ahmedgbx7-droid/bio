#include "bio.h"

static void map_set(const char *dir, const char *k, const char *v);
static unsigned gmap_h(const char *s);
static int gmap_get(GMap *m, const char *g, char *out);
static void gmap_set(GMap *m, const char *g, const char *b);

/* ================= object store ================= */
/* out must hold 200 bytes. A malformed id never reaches the path: it becomes a name that does not exist. */
void obj_path(const char *h, char *out) {
    if (!is_id(h)) {
        snprintf(out, 200, ".bio/obj/invalid-id");
        return;
    }
    snprintf(out, 200, ".bio/obj/%.2s/%s", h, h + 2);
}
void put(const void *d, size_t n, char h[65]) {
    hashhex(d, n, h);
    char p[200];
    obj_path(h, p);
    if (!exists(p))
        wr(p, d, n, 0444);
}
char *get(const char *h, size_t *n) {
    char p[200];
    size_t tn;
    if (!n)
        n = &tn;
    obj_path(h, p);
    char *d = rd(p, n);
    if (!d)
        die("missing object %.64s (damaged repository?)", h);
    char got[65];
    hashhex(d, *n, got);
    if (strcmp(got, h))
        die("object %.64s is damaged (check with: bio verify)", h);
    return d;
}
/* hash a file without loading it; with store=1 it is also saved as an object in the same pass. returns 0 when it cannot be read */
int put_stream(const char *path, int store, char h[65]) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    S256 s;
    s256_init(&s);
    char tmp[64] = "";
    FILE *o = NULL;
    if (store) {
        snprintf(tmp, sizeof tmp, ".bio/obj/.tmp-%ld", (long)getpid());
        o = fopen(tmp, "wb");
        if (!o) {
            fclose(f);
            die("cannot write %s", tmp);
        }
    }
    static char sbuf[65536];
    size_t n;
    while ((n = fread(sbuf, 1, sizeof sbuf, f)) > 0) {
        s256_add(&s, sbuf, n);
        if (o && fwrite(sbuf, 1, n, o) != n) {
            fclose(o);
            fclose(f);
            unlink(tmp);
            die("write failed (disk full?)");
        }
    }
    int bad = ferror(f);
    fclose(f);
    s256_end(&s, h);
    if (o) {
        if (fflush(o) != 0 || fsync(fileno(o)) != 0)
            bad = 1;
        fclose(o);
        if (bad) {
            unlink(tmp);
            return 0;
        }
        char p[200];
        obj_path(h, p);
        if (exists(p))
            unlink(tmp);
        else {
            mkpar(p);
            chmod(tmp, 0444);
            if (rename(tmp, p) != 0) {
                unlink(tmp);
                die("cannot write %s", p);
            }
        }
    }
    return !bad;
}
/* the id maps hold bio ids (64 hex) and git ids (40 hex): b2g maps 64 -> 40, g2b maps 40 -> 64; anything else is ignored */
int map_get(const char *dir, const char *k, char *out) {
    int b2g = !strcmp(dir, "b2g");
    if (!hex_len(k, b2g ? 64 : 40))
        return 0;
    char *p = fmt(".bio/map/%s/%s", dir, k);
    char *r = readline(p);
    free(p);
    if (!r)
        return 0;
    if (!hex_len(r, b2g ? 40 : 64)) {
        free(r);
        return 0;
    }
    memcpy(out, r, strlen(r) + 1);
    free(r);
    return 1;
}
static void map_set(const char *dir, const char *k, const char *v) {
    int b2g = !strcmp(dir, "b2g");
    if (!hex_len(k, b2g ? 64 : 40) || !hex_len(v, b2g ? 40 : 64))
        return;
    char *p = fmt(".bio/map/%s/%s", dir, k);
    char *s = fmt("%s\n", v);
    wrs(p, s);
    free(p);
    free(s);
}
void map_pair(const char *bio, const char *gitsha) {
    map_set("b2g", bio, gitsha);
    map_set("g2b", gitsha, bio);
}
GMap *g2b_mem;
static unsigned gmap_h(const char *s) {
    unsigned h = 5381;
    while (*s)
        h = h * 33 + (unsigned char)*s++;
    return h;
}
static int gmap_get(GMap *m, const char *g, char *out) {
    if (!m || !m->c)
        return 0;
    unsigned i = gmap_h(g) & (m->c - 1);
    while (m->used[i]) {
        if (!strcmp(m->g[i], g)) {
            memcpy(out, m->b[i], 65);
            return 1;
        }
        i = (i + 1) & (m->c - 1);
    }
    return 0;
}
static void gmap_set(GMap *m, const char *g, const char *b) {
    if (!m)
        return;
    if (m->n * 2 >= m->c) {
        GMap o = *m;
        m->c = m->c ? m->c * 2 : 256;
        m->n = 0;
        m->g = xm(m->c * 41);
        m->b = xm(m->c * 65);
        m->used = xm(m->c);
        memset(m->used, 0, m->c);
        for (int i = 0; i < o.c; i++)
            if (o.used[i])
                gmap_set(m, o.g[i], o.b[i]);
        free(o.g);
        free(o.b);
        free(o.used);
    }
    unsigned i = gmap_h(g) & (m->c - 1);
    while (m->used[i]) {
        if (!strcmp(m->g[i], g)) {
            memcpy(m->b[i], b, 65);
            return;
        }
        i = (i + 1) & (m->c - 1);
    }
    m->used[i] = 1;
    snprintf(m->g[i], 41, "%s", g);
    snprintf(m->b[i], 65, "%s", b);
    m->n++;
}
void gmap_free(GMap *m) {
    if (!m)
        return;
    free(m->g);
    free(m->b);
    free(m->used);
    free(m);
}
int g2b_get(const char *g, char *out) {
    if (g2b_mem && gmap_get(g2b_mem, g, out))
        return 1;
    return map_get("g2b", g, out);
}
void g2b_set(const char *g, const char *b) {
    if (g2b_mem)
        gmap_set(g2b_mem, g, b);
    map_set("g2b", g, b);
    map_set("b2g", b, g);
}
