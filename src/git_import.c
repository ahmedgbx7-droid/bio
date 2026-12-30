#include "bio.h"

static void import_blobs_batch(char **shas, int nsha);
static void mdel(Man *m, const char *path);
static void import_one(const char *c);
static int synced_get(const char *name, char rb[65], char rg[41]);
static void div_rewrite(const char *name, const char *line);
static void diverge(const char *name, const char *cur, const char *theirs);

/* ================= git bridge: import ================= */
/* import several blobs with one git cat-file --batch process */
static void import_blobs_batch(char **shas, int nsha) {
    if (nsha <= 0)
        return;
    const char *td = getenv("TMPDIR");
    if (!td || !*td)
        td = "/tmp";
    char *list = fmt("%s/bio-batch-%ld", td, (long)getpid());
    FILE *lf = fopen(list, "w");
    if (!lf) {
        free(list);
        return;
    }
    int need = 0;
    for (int i = 0; i < nsha; i++) {
        char t[65];
        if (is_sha1(shas[i]) && !g2b_get(shas[i], t)) {
            fprintf(lf, "%s\n", shas[i]);
            need++;
        }
    }
    fclose(lf);
    if (!need) {
        unlink(list);
        free(list);
        return;
    }
    char *cmd = fmt("git cat-file --batch < %s", list);
    FILE *p = popen(cmd, "r");
    free(cmd);
    if (!p) {
        unlink(list);
        free(list);
        return;
    }
    for (;;) {
        char hdr[256];
        if (!fgets(hdr, sizeof hdr, p))
            break;
        char sha[41] = "", type[16] = "";
        long long sz = 0;
        if (sscanf(hdr, "%40s %15s %lld", sha, type, &sz) < 3)
            continue;
        if (strcmp(type, "blob") || sz < 0)
            continue;
        if (sz > (long long)BIG_FILE) {
            char tmp[64];
            snprintf(tmp, sizeof tmp, ".bio/obj/.imp-%ld", (long)getpid());
            FILE *tf = fopen(tmp, "wb");
            char buf[65536];
            long long left = sz;
            while (left > 0) {
                size_t r = fread(buf, 1, left > (long long)sizeof buf ? sizeof buf : (size_t)left, p);
                if (!r)
                    break;
                if (tf)
                    fwrite(buf, 1, r, tf);
                left -= (long long)r;
            }
            (void)fgetc(p);
            if (tf) {
                fclose(tf);
                char out[65];
                if (put_stream(tmp, 1, out))
                    g2b_set(sha, out);
                unlink(tmp);
            }
        } else {
            char *d = xm((size_t)sz + 1);
            size_t got = 0;
            while (got < (size_t)sz) {
                size_t r = fread(d + got, 1, (size_t)sz - got, p);
                if (!r)
                    break;
                got += r;
            }
            (void)fgetc(p);
            char out[65];
            put(d, got, out);
            g2b_set(sha, out);
            free(d);
        }
    }
    pclose(p);
    unlink(list);
    free(list);
}
int import_blob(const char *g, char out[65]) {
    if (!is_sha1(g))
        return 0;
    if (g2b_get(g, out))
        return 1;
    char *one[1] = {(char *)g};
    import_blobs_batch(one, 1);
    return g2b_get(g, out);
}
void mfree(Man *m) {
    for (int i = 0; i < m->n; i++)
        free(m->e[i].path);
    free(m->e);
    m->e = NULL;
    m->n = m->c = 0;
}
static void mdel(Man *m, const char *path) {
    Ent *e = mfind(m, path);
    if (!e)
        return;
    free(e->path);
    int i = (int)(e - m->e);
    memmove(m->e + i, m->e + i + 1, (m->n - i - 1) * sizeof(Ent));
    m->n--;
}
static void import_one(const char *c) {
    size_t n;
    char *t = cap(&n, "git cat-file commit %s", c);
    char tree[41] = "", *author = NULL, *committer = NULL, par[16][41];
    int np = 0;
    char *p = t;
    while (*p && *p != '\n') {
        char *e = strchr(p, '\n');
        if (!e)
            e = p + strlen(p);
        size_t l = e - p;
        if (!strncmp(p, "tree ", 5) && l >= 45) {
            memcpy(tree, p + 5, 40);
            tree[40] = 0;
        } else if (!strncmp(p, "parent ", 7) && l >= 47 && np < 16) {
            memcpy(par[np], p + 7, 40);
            par[np][40] = 0;
            if (is_sha1(par[np]))
                np++;
        } else if (!strncmp(p, "author ", 7) && !author) {
            author = xm(l);
            memcpy(author, p + 7, l - 7);
            author[l - 7] = 0;
        } else if (!strncmp(p, "committer ", 10) && !committer) {
            committer = xm(l);
            memcpy(committer, p + 10, l - 10);
            committer[l - 10] = 0;
        }
        p = *e ? e + 1 : e;
    }
    if (*p == '\n')
        p++;
    Man m = {0};
    char pbio[65];
    int used_diff = 0;
    if (np >= 1 && g2b_get(par[0], pbio)) {
        /* reuse parent manifest and apply only the diff */
        mload(pbio, &m);
        size_t dn;
        char *diff = cap(&dn, "git diff-tree -r -z --no-commit-id %s %s 2>/dev/null", par[0], c);
        if (cap_rc == 0 && diff) {
            used_diff = 1;
            char *q = diff;
            while (q < diff + dn && *q) {
                /* :oldmode newmode oldsha newsha status\0path\0 */
                if (*q != ':') {
                    char *z = memchr(q, 0, diff + dn - q);
                    if (!z)
                        break;
                    q = z + 1;
                    continue;
                }
                char *sp1 = strchr(q + 1, ' ');
                if (!sp1)
                    break;
                char *sp2 = strchr(sp1 + 1, ' ');
                if (!sp2)
                    break;
                char *sp3 = strchr(sp2 + 1, ' ');
                if (!sp3)
                    break;
                char *sp4 = strchr(sp3 + 1, ' ');
                if (!sp4)
                    break;
                char *z1 = memchr(sp4 + 1, 0, diff + dn - (sp4 + 1));
                if (!z1)
                    break;
                char status = sp4[1];
                char *path = z1 + 1;
                char *z2 = memchr(path, 0, diff + dn - path);
                if (!z2)
                    break;
                char newmode[16], newsha[41];
                size_t ml = sp2 - (sp1 + 1);
                if (ml > 15)
                    ml = 15;
                memcpy(newmode, sp1 + 1, ml);
                newmode[ml] = 0;
                size_t sl = sp4 - (sp3 + 1);
                if (sl > 40)
                    sl = 40;
                memcpy(newsha, sp3 + 1, sl);
                newsha[sl] = 0;
                if (status == 'D')
                    mdel(&m, path);
                else if (status == 'A' || status == 'M' || status == 'T') {
                    int mode = atoi(newmode);
                    if (mode == 160000) {
                        mdel(&m, path);
                        madd(&m, path, 160000, newsha);
                    } else if (is_sha1(newsha)) {
                        char bh[65];
                        if (import_blob(newsha, bh)) {
                            mdel(&m, path);
                            madd(&m, path, mode == 100755 ? 100755 : mode == 120000 ? 120000 : 100644, bh);
                        }
                    }
                }
                q = z2 + 1;
            }
            free(diff);
        } else
            free(diff);
    }
    if (!used_diff) {
        mfree(&m);
        size_t ln;
        char *l = cap(&ln, "git ls-tree -r -z %s", c);
        char *q = l;
        while (q < l + ln) {
            char *s1 = strchr(q, ' ');
            if (!s1)
                break;
            *s1 = 0;
            char *type = s1 + 1, *s2 = strchr(type, ' ');
            if (!s2)
                break;
            *s2 = 0;
            char *sha = s2 + 1, *tab = strchr(sha, '\t');
            if (!tab)
                break;
            *tab = 0;
            char *path = tab + 1;
            char *next = path + strlen(path) + 1;
            if (!strcmp(type, "blob")) {
                char bh[65];
                if (import_blob(sha, bh))
                    madd(&m, path,
                         !strcmp(q, "100755")   ? 100755
                         : !strcmp(q, "120000") ? 120000
                                                : 100644,
                         bh);
            } else if (!strcmp(type, "commit"))
                madd(&m, path, 160000, sha);
            q = next;
        }
        free(l);
    }
    msort(&m);
    Buf tb = {0};
    mser(&m, &tb);
    char th[65];
    put(tb.d, tb.n, th);
    Buf cb = {0};
    bf(&cb, "tree %s\n", th);
    for (int i = 0; i < np; i++) {
        char bp2[65];
        if (g2b_get(par[i], bp2))
            bf(&cb, "parent %s\n", bp2);
    }
    bf(&cb, "author %s\n", author ? author : "bio user <bio@localhost> 0 +0000");
    if (committer)
        bf(&cb, "committer %s\n", committer);
    bf(&cb, "\n%s", p);
    char ch[65];
    put(cb.d, cb.n, ch);
    g2b_set(c, ch);
    free(t);
    free(author);
    free(committer);
    mfree(&m);
    free(tb.d);
    free(cb.d);
}
int is_sha1(const char *s) {
    if (strlen(s) != 40)
        return 0;
    for (int i = 0; i < 40; i++)
        if (hexval(s[i]) < 0)
            return 0;
    return 1;
}
int import_rev(const char *sha) {
    char b[65];
    if (!is_sha1(sha))
        return 0;
    if (g2b_get(sha, b))
        return 1;
    GMap *prev = g2b_mem;
    g2b_mem = xm(sizeof(GMap));
    memset(g2b_mem, 0, sizeof(GMap));
    char *l = cap(NULL, "git rev-list --reverse --topo-order %s 2>/dev/null", sha);
    if (cap_rc != 0) {
        gmap_free(g2b_mem);
        g2b_mem = prev;
        return 0;
    }
    char *sv;
    for (char *s = strtok_r(l, "\n", &sv); s; s = strtok_r(NULL, "\n", &sv))
        if (is_sha1(s) && !g2b_get(s, b))
            import_one(s);
    free(l);
    int ok = g2b_get(sha, b);
    gmap_free(g2b_mem);
    g2b_mem = prev;
    return ok;
}
char *skips[64];
int nskips;
/* ---- sync memory: .bio/synced/<branch> holds the last (bio id, git id) pair the two sides agreed on.
 * With it bio can tell who moved: only git (reset, amend, rebase: follow git, even backwards), only bio (export),
 * or both (a real divergence, reported once; settle it with: bio sync --prefer-bio | --prefer-git). ---- */
static int synced_get(const char *name, char rb[65], char rg[41]) {
    char *p = fmt(".bio/synced/%s", name), *l = readline(p);
    free(p);
    if (!l || strlen(l) != 105 || l[64] != ' ')
        return 0;
    char b[65], g[41];
    memcpy(b, l, 64);
    b[64] = 0;
    memcpy(g, l + 65, 40);
    g[40] = 0;
    if (!is_id(b) || !is_sha1(g))
        return 0;
    strcpy(rb, b);
    strcpy(rg, g);
    return 1;
}
void synced_set(const char *name, const char *b, const char *g) {
    char ob[65], og[41];
    if (synced_get(name, ob, og) && !strcmp(ob, b) && !strcmp(og, g))
        return;
    char *p = fmt(".bio/synced/%s", name), *s2 = fmt("%s %s\n", b, g);
    wrs(p, s2);
    free(p);
    free(s2);
}
/* .bio/diverged: one line per branch that changed on both sides: "<branch> <bio id> <id git has>" */
static void div_rewrite(const char *name,
                        const char *line) { /* drop the old line for name, add line (if any) */
    char *old = rd(".bio/diverged", NULL);
    Buf b = {0};
    size_t nl = strlen(name);
    if (old)
        for (char *l = old; *l;) {
            char *e = strchr(l, '\n');
            size_t len = e ? (size_t)(e - l) : strlen(l);
            if (!(len > nl && !strncmp(l, name, nl) && l[nl] == ' ')) {
                bp(&b, l, len);
                bs(&b, "\n");
            }
            l += len + (e ? 1 : 0);
        }
    if (line) {
        bs(&b, line);
        bs(&b, "\n");
    }
    if (b.n)
        wr(".bio/diverged", b.d, b.n, 0644);
    else
        unlink(".bio/diverged");
}
void div_clear(const char *name) {
    if (exists(".bio/diverged"))
        div_rewrite(name, NULL);
}
static void diverge(const char *name, const char *cur, const char *theirs) {
    char *line = fmt("%s %s %s", name, cur, theirs), *old = rd(".bio/diverged", NULL);
    int seen = old && strstr(old, line);
    if (!seen) {
        fprintf(
            stderr,
            "bio: branch '%s' changed in bio AND in git since they last agreed. Both are left as they are.\n"
            "     Keep bio's version:  bio sync --prefer-bio     Keep git's version:  bio sync --prefer-git\n",
            name);
        div_rewrite(name, line);
    }
    free(line);
    if (nskips < 64)
        skips[nskips++] = xs(name);
}
void sync_import_do(void) {
    if (!isdir(".git") || !have_git() || exists(".bio/nosync"))
        return;
    char *o = cap(NULL, "git for-each-ref --format='%%(objectname) %%(refname)' refs/heads 2>/dev/null");
    char *sv;
    for (char *l = strtok_r(o, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        if (strlen(l) < 52 || strncmp(l + 41, "refs/heads/", 11))
            continue;
        l[40] = 0;
        const char *sha = l, *name = l + 52;
        char bt[65];
        if (!is_sha1(sha) || !valid_name(name))
            continue;
        if (!import_rev(sha) || !map_get("g2b", sha, bt))
            continue;
        char *cur = ref_get(name), rb[65], rg[41];
        if (!cur && ref_conflict(name))
            continue; /* a git branch whose name clashes with a bio branch (a vs a/b) is left alone */
        int rec = synced_get(name, rb, rg);
        if (!cur) {
            ref_set(name, bt);
            synced_set(name, bt, sha);
        } else if (!strcmp(cur, bt)) {
            synced_set(name, bt, sha);
            div_clear(name);
        } else {
            int gmoved = rec && strcmp(rg, sha), bmoved = rec && strcmp(rb, cur);
            if (rec && gmoved && !bmoved) {
                ref_set(name, bt);
                synced_set(name, bt, sha);
                div_clear(name);
            }                                    /* only git moved: follow it, even backwards or rewritten */
            else if (rec && !gmoved && bmoved) { /* only bio moved: export will update git */
            } else if (is_anc(bt, cur)) {        /* bio is ahead; export will update git */
            } else if (is_anc(cur, bt)) {
                ref_set(name, bt);
                synced_set(name, bt, sha);
                div_clear(name);
            } else
                diverge(name, cur, bt);
        }
    }
    char *gh = readline(".git/HEAD"), *rec = readline(".bio/gitHEAD");
    if (gh && (!rec || strcmp(gh, rec))) {
        if (!strncmp(gh, "ref: refs/heads/", 16)) {
            char *r = ref_get(gh + 16);
            if (r)
                set_head_branch(gh + 16);
        } else if (is_sha1(gh)) {
            char b[65];
            if (import_rev(gh) && map_get("g2b", gh, b))
                set_head_commit(b);
        }
        char *s = fmt("%s\n", gh);
        wrs(".bio/gitHEAD", s);
    }
}
