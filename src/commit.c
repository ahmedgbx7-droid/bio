#include "bio.h"

static char *who_line(int committer);
static void tzstr(char out[16]);

void rcm(const char *h, Cm *c) {
    size_t n;
    char *d = get(h, &n);
    memset(c, 0, sizeof *c);
    char *p = d;
    while (*p && *p != '\n') {
        char *e = strchr(p, '\n');
        if (!e)
            e = p + strlen(p);
        size_t l = e - p;
        if (!strncmp(p, "tree ", 5) && l >= 69) {
            char t[65];
            memcpy(t, p + 5, 64);
            t[64] = 0;
            if (is_id(t))
                memcpy(c->tree, t, 65);
        } else if (!strncmp(p, "parent ", 7) && l >= 71 && c->np < 16) {
            char t[65];
            memcpy(t, p + 7, 64);
            t[64] = 0;
            if (is_id(t))
                memcpy(c->par[c->np++], t, 65);
        } else if (!strncmp(p, "author ", 7)) {
            c->author = xm(l);
            memcpy(c->author, p + 7, l - 7);
            c->author[l - 7] = 0;
        } else if (!strncmp(p, "committer ", 10)) {
            c->committer = xm(l);
            memcpy(c->committer, p + 10, l - 10);
            c->committer[l - 10] = 0;
        }
        p = *e ? e + 1 : e;
    }
    if (*p == '\n')
        p++;
    c->msg = xs(p);
    if (!c->author)
        c->author = xs("bio user <bio@localhost> 0 +0000");
    if (c->author) {
        char *t = xs(c->author), *s = strrchr(t, ' ');
        if (s) {
            *s = 0;
            s = strrchr(t, ' ');
            if (s)
                c->ts = atol(s + 1);
        }
        free(t);
    }
}
void mload_tree(const char *t, Man *m) {
    size_t n;
    char *d = get(t, &n);
    mparse(d, m);
}
void mload(const char *commit, Man *m) {
    if (!commit)
        return;
    Cm c;
    rcm(commit, &c);
    mload_tree(c.tree, m);
}
/* names and e-mails end up in commit headers: no line breaks, control characters or < > (they could forge extra header lines) */
char *clean_ident(const char *s) {
    char *r = xs(s), *o = r;
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p >= 32 && *p != '<' && *p != '>')
            *o++ = *p;
    *o = 0;
    return r;
}
char *ident(void) {
    static char *id;
    if (id)
        return id;
    const char *h = home_dir();
    char *p = fmt("%s/.bioconfig", h ? h : "."), *nm = NULL, *em = NULL;
    char *d = rd(p, NULL);
    if (d) {
        char *nl = strchr(d, '\n');
        if (nl) {
            *nl = 0;
            nm = d;
            em = nl + 1;
            char *e2 = strchr(em, '\n');
            if (e2)
                *e2 = 0;
        }
    }
    if ((!nm || !*nm) && have_git()) {
        char *x = cap(NULL, "git config user.name 2>/dev/null"),
             *y = cap(NULL, "git config user.email 2>/dev/null");
        trim(x);
        trim(y);
        if (*x && *y) {
            nm = x;
            em = y;
        }
    }
    if (!nm || !*nm) {
        nm = "bio user";
        em = "bio@localhost";
    }
    id = fmt("%s <%s>", clean_ident(nm), clean_ident(em));
    return id;
}
static char *who_line(int committer) {
    const char *n = getenv(committer ? "GIT_COMMITTER_NAME" : "GIT_AUTHOR_NAME"),
               *e = getenv(committer ? "GIT_COMMITTER_EMAIL" : "GIT_AUTHOR_EMAIL");
    if (n && e && *n && *e)
        return fmt("%s <%s>", clean_ident(n), clean_ident(e));
    return ident();
}
static void tzstr(char out[16]) {
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    long off = tm.tm_gmtoff / 60, a = off < 0 ? -off : off;
    snprintf(out, 16, "%c%02d%02d", off < 0 ? '-' : '+', (int)((a / 60) % 100), (int)(a % 60));
}
void mkcommit(const char *tree, char **par, int np, const char *msg, char out[65]) {
    Buf b = {0};
    bf(&b, "tree %s\n", tree);
    char tz[16];
    tzstr(tz);
    long now = (long)time(NULL);
    for (int i = 0; i < np; i++)
        bf(&b, "parent %s\n", par[i]);
    bf(&b, "author %s %ld %s\ncommitter %s %ld %s\n\n%s\n", who_line(0), now, tz, who_line(1), now, tz, msg);
    put(b.d, b.n, out);
}
