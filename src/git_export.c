#include "bio.h"

static void gwrite_obj(const char *type, const void *d, size_t n, char hex[41]);
static void gwrite_file(const char *type, const char *src, size_t n, char hex[41]);
static void bgit(const char *bio, char out[41]);
static void tree_build(Ent *e, int n, size_t plen, char out[41]);
static void export_one(const char *h, char out[41]);
static void export_commit(const char *h, char out[41]);

/* ================= git bridge: export ================= */
static void gwrite_obj(const char *type, const void *d, size_t n, char hex[41]) {
    Buf b = {0};
    bf(&b, "%s %zu", type, n);
    bp(&b, "", 1);
    bp(&b, d, n);
    uint8_t o[20];
    sha1(b.d, b.n, o);
    tohex(o, 20, hex);
    char *p = fmt(".git/objects/%.2s/%s", hex, hex + 2);
    if (!exists(p)) {
        Buf z = {0};
        bp(&z, "\x78\x01", 2);
        size_t off = 0;
        do {
            size_t l = b.n - off;
            if (l > 65535)
                l = 65535;
            uint8_t h[5] = {(uint8_t)(off + l == b.n), l & 255, l >> 8, (~l) & 255, ((~l) >> 8) & 255};
            bp(&z, h, 5);
            bp(&z, b.d + off, l);
            off += l;
        } while (off < b.n);
        uint32_t A = 1, B = 0;
        for (size_t i = 0; i < b.n; i++) {
            A = (A + (uint8_t)b.d[i]) % 65521;
            B = (B + A) % 65521;
        }
        uint8_t ad[4] = {B >> 8, B, A >> 8, A};
        bp(&z, ad, 4);
        wr(p, z.d, z.n, 0444);
        free(z.d);
    }
    free(p);
    free(b.d);
}
/* like gwrite_obj, but the content is read from a file in chunks (for big blobs) */
static void gwrite_file(const char *type, const char *src, size_t n, char hex[41]) {
    char hd[64];
    int hl = snprintf(hd, sizeof hd, "%s %zu", type, n) + 1; /* the header ends with a NUL */
    static char buf[65535];
    size_t total = (size_t)hl + n, k;
    S1 sh;
    s1_init(&sh);
    s1_add(&sh, hd, hl);
    FILE *f = fopen(src, "rb");
    if (!f)
        die("cannot read %s", src);
    while ((k = fread(buf, 1, sizeof buf, f)) > 0)
        s1_add(&sh, buf, k);
    fclose(f);
    uint8_t o[20];
    s1_end(&sh, o);
    tohex(o, 20, hex);
    char *p = fmt(".git/objects/%.2s/%s", hex, hex + 2);
    if (!exists(p)) {
        char *tmp = fmt("%s.tmp-%ld", p, (long)getpid());
        mkpar(p);
        FILE *z = fopen(tmp, "wb");
        f = fopen(src, "rb");
        if (!z || !f)
            die("cannot write %s", p);
        const uint8_t zh[2] = {0x78, 0x01};
        fwrite(zh, 1, 2, z);
        uint32_t A = 1, B = 0;
        size_t off = 0;
        while (off < total) {
            size_t l = total - off;
            if (l > 65535)
                l = 65535;
            size_t got = 0;
            if (off < (size_t)hl) {
                size_t t = hl - off;
                if (t > l)
                    t = l;
                memcpy(buf, hd + off, t);
                got = t;
            }
            if (got < l && fread(buf + got, 1, l - got, f) != l - got) {
                fclose(f);
                fclose(z);
                unlink(tmp);
                die("read failed for %s", src);
            }
            uint8_t bh[5] = {(uint8_t)(off + l == total), l & 255, l >> 8, (~l) & 255, ((~l) >> 8) & 255};
            if (fwrite(bh, 1, 5, z) != 5 || fwrite(buf, 1, l, z) != l) {
                fclose(f);
                fclose(z);
                unlink(tmp);
                die("write failed for %s (disk full?)", p);
            }
            for (size_t i = 0; i < l; i++) {
                A = (A + (uint8_t)buf[i]) % 65521;
                B = (B + A) % 65521;
            }
            off += l;
        }
        uint8_t ad[4] = {B >> 8, B, A >> 8, A};
        fwrite(ad, 1, 4, z);
        fclose(f);
        if (fflush(z) != 0 || fsync(fileno(z)) != 0 || fclose(z) != 0) {
            unlink(tmp);
            die("write failed for %s", p);
        }
        chmod(tmp, 0444);
        if (rename(tmp, p) != 0) {
            unlink(tmp);
            die("cannot write %s", p);
        }
        free(tmp);
    }
    free(p);
}
static void bgit(const char *bio, char out[41]) {
    if (map_get("b2g", bio, out))
        return;
    char op[200];
    struct stat os;
    obj_path(bio, op);
    if (stat(op, &os) == 0 && os.st_size > (off_t)BIG_FILE) {
        gwrite_file("blob", op, (size_t)os.st_size, out);
        map_pair(bio, out);
        return;
    }
    size_t n;
    char *d = get(bio, &n);
    gwrite_obj("blob", d, n, out);
    map_pair(bio, out);
    free(d);
}
static void tree_build(Ent *e, int n, size_t plen, char out[41]) {
    Buf t = {0};
    int i = 0;
    while (i < n) {
        const char *name = e[i].path + plen, *sl = strchr(name, '/');
        uint8_t raw[20];
        char g[41];
        if (!sl) {
            if (e[i].mode == 160000)
                snprintf(g, 41, "%.40s", e[i].h);
            else
                bgit(e[i].h, g);
            hex2raw(g, raw, 20);
            bf(&t, "%d %s", e[i].mode, name);
            bp(&t, "", 1);
            bp(&t, raw, 20);
            i++;
        } else {
            size_t nl = sl - name;
            int j = i;
            while (j < n && !strncmp(e[j].path + plen, name, nl) && e[j].path[plen + nl] == '/')
                j++;
            tree_build(e + i, j - i, plen + nl + 1, g);
            hex2raw(g, raw, 20);
            bf(&t, "40000 %.*s", (int)nl, name);
            bp(&t, "", 1);
            bp(&t, raw, 20);
            i = j;
        }
    }
    gwrite_obj("tree", t.d ? t.d : "", t.n, out);
    free(t.d);
}
static void export_one(const char *h, char out[41]) { /* all parents are already exported */
    Cm c;
    rcm(h, &c);
    char pg[16][41];
    for (int i = 0; i < c.np; i++)
        if (!map_get("b2g", c.par[i], pg[i]))
            die("internal error: parent %.8s was not exported", c.par[i]);
    Man m = {0};
    mload_tree(c.tree, &m);
    char t[41];
    tree_build(m.e, m.n, 0, t);
    Buf b = {0};
    bf(&b, "tree %s\n", t);
    for (int i = 0; i < c.np; i++)
        bf(&b, "parent %s\n", pg[i]);
    bf(&b, "author %s\ncommitter %s\n\n%s", c.author, c.committer ? c.committer : c.author, c.msg);
    gwrite_obj("commit", b.d, b.n, out);
    map_pair(h, out);
}
/* walks the history with an explicit stack: a long history must not overflow the call stack */
static void export_commit(const char *h, char out[41]) {
    if (map_get("b2g", h, out))
        return;
    char (*st)[65] = xm(65);
    int n = 0, cap = 1;
    snprintf(st[n++], 65, "%s", h);
    while (n) {
        char g[41];
        if (map_get("b2g", st[n - 1], g)) {
            n--;
            continue;
        }
        Cm c;
        rcm(st[n - 1], &c);
        int pending = 0;
        for (int i = 0; i < c.np; i++)
            if (!map_get("b2g", c.par[i], g)) {
                if (n == cap) {
                    cap *= 2;
                    st = xr(st, (size_t)cap * 65);
                }
                snprintf(st[n++], 65, "%s", c.par[i]);
                pending = 1;
            }
        if (!pending) {
            char o2[41];
            export_one(st[n - 1], o2);
            n--;
        }
    }
    free(st);
    if (!map_get("b2g", h, out))
        die("internal error: %.8s was not exported", h);
}
void sync_import(void) {
    if (!isdir(".git") || !have_git() || exists(".bio/nosync"))
        return;
    /* fingerprint of all heads + HEAD: skip the whole sync when nothing moved in git */
    char *refs = cap(NULL, "git for-each-ref --format='%%(objectname) %%(refname)' refs/heads 2>/dev/null");
    char *gh = readline(".git/HEAD");
    Buf fp = {0};
    if (refs)
        bs(&fp, refs);
    bs(&fp, "\n");
    if (gh)
        bs(&fp, gh);
    char *old = rd(".bio/syncstate", NULL);
    if (old && fp.d && !strcmp(old, fp.d)) {
        free(refs);
        free(gh);
        free(old);
        free(fp.d);
        return;
    }
    free(old);
    const char *prev = rl_action;
    rl_action = "sync";
    sync_import_do();
    rl_action = prev;
    if (fp.d)
        wrs(".bio/syncstate", fp.d);
    else
        unlink(".bio/syncstate");
    free(refs);
    free(gh);
    free(fp.d);
}
void sync_export(void) {
    if (exists(".bio/nosync"))
        return;
    if (!isdir(".git")) {
        if (!(have_git() && run("git init -q") == 0)) {
            mkdir(".git", 0777);
            mkdir(".git/objects", 0777);
            mkdir(".git/refs", 0777);
            mkdir(".git/refs/heads", 0777);
            mkdir(".git/refs/tags", 0777);
            wrs(".git/config", "[core]\n\trepositoryformatversion = 0\n\tfilemode = true\n\tbare = false\n");
        }
    }
    /* git must never write into bio's own folder (a repository could ship .bio/secrets-allow ...): keep it out of git's checkouts */
    if (have_git() && !exists(".git/info/sparse-checkout")) {
        mkpar(".git/info/sparse-checkout");
        wrs(".git/info/sparse-checkout", "/*\n!/.bio/\n");
        run("git config core.sparseCheckout true");
    }
    {
        char *ex = rd(".git/info/exclude", NULL);
        Buf eb = {0};
        int ch = 0;
        if (ex)
            bs(&eb, ex);
        static const char *want[] = {".bio/", ".bio-tmp-*", NULL};
        for (int i = 0; want[i]; i++)
            if (!ex || !strstr(ex, want[i])) {
                if (eb.n && eb.d[eb.n - 1] != '\n')
                    bs(&eb, "\n");
                bs(&eb, want[i]);
                bs(&eb, "\n");
                ch = 1;
            }
        if (ch)
            wr(".git/info/exclude", eb.d, eb.n, 0644);
    }
    load_refs();
    int changed = 0;
    char *dvg = rd(".bio/diverged", NULL);
    for (int i = 0; i < nrefs; i++) {
        int skip = 0;
        for (int k = 0; k < nskips; k++)
            if (!strcmp(skips[k], refs[i].name))
                skip = 1;
        if (!skip && dvg) {
            size_t nl = strlen(refs[i].name);
            for (char *l = dvg; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
                if (!strncmp(l, refs[i].name, nl) && l[nl] == ' ')
                    skip = 1;
        } /* a branch that diverged stays untouched across commands */
        if (skip)
            continue;
        char g[41];
        export_commit(refs[i].h, g);
        char *p = fmt(".git/refs/heads/%s", refs[i].name), *old = readline(p);
        if (!old || strcmp(old, g)) {
            char *s = fmt("%s\n", g);
            wrs(p, s);
            changed = 1;
        }
        synced_set(refs[i].name, refs[i].h, g);
    }
    char *hr = head_raw(), *want = NULL;
    if (hr && !strncmp(hr, "ref: ", 5))
        want = fmt("ref: refs/heads/%s", hr + 5);
    else if (hr) {
        char g[41];
        export_commit(hr, g);
        want = xs(g);
    }
    if (want) {
        char *gh = readline(".git/HEAD");
        if (!gh || strcmp(gh, want)) {
            char *s = fmt("%s\n", want);
            wrs(".git/HEAD", s);
            changed = 1;
        }
        char *s = fmt("%s\n", want);
        wrs(".bio/gitHEAD", s);
    }
    if ((changed || !exists(".git/index")) && have_git() && head_commit())
        run("git reset -q >/dev/null 2>&1");
}
