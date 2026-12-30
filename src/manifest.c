#include "bio.h"

static int ecmp(const void *a, const void *b);
static void unesc(char *s);

/* a path that comes from a repository must stay inside the folder and away from bio's and git's own data */
int safe_rel(const char *p) {
    if (!*p || p[0] == '/')
        return 0;
    for (const char *s = p;;) {
        const char *e = strchr(s, '/');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (!l || (l == 1 && s[0] == '.') || (l == 2 && s[0] == '.' && s[1] == '.'))
            return 0;
        if (l == 4 && (!strncasecmp(s, ".bio", 4) || !strncasecmp(s, ".git", 4)))
            return 0;
        if (l >= 9 && !strncmp(s, ".bio-tmp-", 9))
            return 0; /* bio's own temp files: a repository must never ship one */
        if (!e)
            break;
        s = e + 1;
    }
    return 1;
}
static int unsafe_seen;
void madd(Man *m, const char *path, int mode, const char *h) {
    if (!safe_rel(path)) {
        if (unsafe_seen++ < 5)
            fprintf(stderr, "bio: ignoring unsafe path '%s' (it points into .bio/.git or uses '..')\n", path);
        return;
    }
    if (!(mode == 100644 || mode == 100755 || mode == 120000 || mode == 160000) ||
        !(mode == 160000 ? is_sha1(h) : is_id(h))) {
        if (unsafe_seen++ < 5)
            fprintf(stderr, "bio: ignoring damaged entry '%s'\n", path);
        return;
    }
    if (m->n == m->c) {
        m->c = m->c ? m->c * 2 : 64;
        m->e = xr(m->e, m->c * sizeof(Ent));
    }
    m->e[m->n].path = xs(path);
    m->e[m->n].mode = mode;
    memcpy(m->e[m->n].h, h, strlen(h) + 1);
    m->n++;
}
static int ecmp(const void *a, const void *b) {
    return strcmp(((const Ent *)a)->path, ((const Ent *)b)->path);
}
void msort(Man *m) {
    if (m->n)
        qsort(m->e, m->n, sizeof(Ent), ecmp);
}
Ent *mfind(Man *m, const char *p) {
    int lo = 0, hi = m->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(p, m->e[mid].path);
        if (!c)
            return &m->e[mid];
        if (c < 0)
            hi = mid - 1;
        else
            lo = mid + 1;
    }
    return NULL;
}
void mser(Man *m, Buf *b) {
    for (int i = 0; i < m->n; i++) {
        bf(b, "%d %s ", m->e[i].mode, m->e[i].h);
        for (const char *p = m->e[i].path; *p; p++) {
            if (*p == '\n')
                bs(b, "\\n");
            else if (*p == '\\')
                bs(b, "\\\\");
            else
                bp(b, p, 1);
        }
        bs(b, "\n");
    }
}
static void unesc(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] == 'n') {
            *o++ = '\n';
            s++;
        } else if (s[0] == '\\' && s[1] == '\\') {
            *o++ = '\\';
            s++;
        } else
            *o++ = *s;
    }
    *o = 0;
}
void mparse(char *d, Man *m) {
    char *sv;
    for (char *l = strtok_r(d, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        char *sp = strchr(l, ' ');
        if (!sp)
            continue;
        char *h = sp + 1, *sp2 = strchr(h, ' ');
        if (!sp2)
            continue;
        *sp2 = 0;
        unesc(sp2 + 1);
        madd(m, sp2 + 1, atoi(l), h);
    }
    msort(m);
}
int mdiff(Man *a, Man *b, Chg **out) {
    Chg *r = NULL;
    int n = 0, i = 0, j = 0;
    while (i < a->n || j < b->n) {
        int c = i >= a->n ? 1 : j >= b->n ? -1 : strcmp(a->e[i].path, b->e[j].path);
        char t = 0;
        const char *p;
        if (c < 0) {
            t = 'D';
            p = a->e[i].path;
            i++;
        } else if (c > 0) {
            t = 'A';
            p = b->e[j].path;
            j++;
        } else {
            if (strcmp(a->e[i].h, b->e[j].h) || a->e[i].mode != b->e[j].mode)
                t = 'M';
            p = a->e[i].path;
            i++;
            j++;
        }
        if (t) {
            r = xr(r, (n + 1) * sizeof(Chg));
            r[n].c = t;
            r[n].p = (char *)p;
            n++;
        }
    }
    *out = r;
    return n;
}
