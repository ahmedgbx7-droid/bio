#include "bio.h"

static int gm_rec(const char *p, const char *s);
static void add_pat(const char *line, const char *base);
static void add_pat_file(const char *path, const char *base);
static int ignored(const char *rel, int isdir);
static int has_tracked_under(const char *rel);
static int cecmp(const void *a, const void *b);
static void cache_load(void);
static const char *cache_get(const char *rel, const struct stat *st);
static void cache_note(const char *rel, const struct stat *st, const char *h, int was_hit);
static void cache_save(void);
static void scan_fail(const char *path, int err);
static void scan(Man *m, const char *dir, int store);

static Pat *pats;
static int npat, cpat;
static Man *trk;
/* glob with * ? [..] \x and ** (zero or more directories) */
static long gm_budget;
static int gm_rec(const char *p, const char *s) {
    if (--gm_budget < 0)
        return 0; /* a hostile pattern (many *) cannot make bio spin */
    while (*p) {
        if (p[0] == '*' && p[1] == '*') {
            if (p[2] == '/') {
                const char *q = p + 3;
                if (gm_rec(q, s))
                    return 1;
                for (const char *t = s; *t; t++)
                    if (*t == '/' && gm_rec(q, t + 1))
                        return 1;
                return 0;
            }
            if (!p[2])
                return *s != 0;
            p += 2;
            for (;;) {
                if (gm_rec(p, s))
                    return 1;
                if (!*s)
                    return 0;
                s++;
            }
        }
        if (*p == '*') {
            p++;
            for (;;) {
                if (gm_rec(p, s))
                    return 1;
                if (!*s || *s == '/')
                    return 0;
                s++;
            }
        }
        if (*p == '?') {
            if (!*s || *s == '/')
                return 0;
            p++;
            s++;
            continue;
        }
        if (*p == '[') {
            const char *q = p + 1;
            int neg = 0, ok = 0;
            if (*q == '!' || *q == '^') {
                neg = 1;
                q++;
            }
            const char *first = q;
            if (!*s || *s == '/')
                return 0;
            while (*q && (*q != ']' || q == first)) {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    if ((unsigned char)*s >= (unsigned char)q[0] && (unsigned char)*s <= (unsigned char)q[2])
                        ok = 1;
                    q += 3;
                } else {
                    if (*s == *q)
                        ok = 1;
                    q++;
                }
            }
            if (*q != ']')
                return 0;
            if (ok == neg)
                return 0;
            p = q + 1;
            s++;
            continue;
        }
        if (*p == '\\' && p[1])
            p++;
        if (*p != *s)
            return 0;
        p++;
        s++;
    }
    return !*s;
}
int gm(const char *p, const char *s) {
    gm_budget = 200000;
    return gm_rec(p, s);
}
static void add_pat(const char *line, const char *base) {
    char *l = xs(line);
    size_t n = strlen(l);
    while (n && (l[n - 1] == '\r' || (l[n - 1] == ' ' && (n < 2 || l[n - 2] != '\\'))))
        l[--n] = 0;
    if (!n || l[0] == '#') {
        free(l);
        return;
    }
    Pat p;
    memset(&p, 0, sizeof p);
    char *q = l;
    if (q[0] == '!') {
        p.neg = 1;
        q++;
    } else if (q[0] == '\\' && (q[1] == '!' || q[1] == '#'))
        q++;
    size_t m = strlen(q);
    if (m && q[m - 1] == '/') {
        p.dironly = 1;
        q[--m] = 0;
    }
    if (!m) {
        free(l);
        return;
    }
    if (strchr(q, '/')) {
        p.anchored = 1;
        if (q[0] == '/')
            q++;
    }
    p.pat = xs(q);
    p.base = xs(base);
    free(l);
    if (npat == cpat) {
        cpat = cpat ? cpat * 2 : 64;
        pats = xr(pats, cpat * sizeof(Pat));
    }
    pats[npat++] = p;
}
static void add_pat_file(const char *path, const char *base) {
    char *d = rd(path, NULL);
    if (!d)
        return;
    char *l = d;
    while (*l) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        add_pat(l, base);
        if (!e)
            break;
        l = e + 1;
    }
    free(d);
}
/* lowest priority first: .git/info/exclude and .biignore; each folder's .gitignore is added while scanning */
void load_ignore(void) {
    npat = 0;
    add_pat_file(".git/info/exclude", "");
    add_pat_file(".biignore", "");
    /* D3: also honour git's global and core.excludesFile */
    const char *h = home_dir();
    if (h) {
        char *gi = fmt("%s/.config/git/ignore", h);
        add_pat_file(gi, "");
        free(gi);
        char *gi2 = fmt("%s/.gitignore_global", h);
        add_pat_file(gi2, "");
        free(gi2);
    }
    if (have_git()) {
        char *ef = cap(NULL, "git config --get core.excludesFile 2>/dev/null");
        if (ef && *ef) {
            char *nl = strchr(ef, '\n');
            if (nl)
                *nl = 0;
            if (*ef == '~' && ef[1] == '/' && h) {
                char *exp = fmt("%s/%s", h, ef + 2);
                add_pat_file(exp, "");
                free(exp);
            } else
                add_pat_file(ef, "");
        }
        free(ef);
    }
}
static int ignored(const char *rel, int isdir) {
    int res = 0;
    for (int i = 0; i < npat; i++) {
        Pat *p = &pats[i];
        if (p->dironly && !isdir)
            continue;
        const char *s = rel;
        size_t bl = strlen(p->base);
        if (bl) {
            if (strncmp(rel, p->base, bl) || rel[bl] != '/')
                continue;
            s = rel + bl + 1;
        }
        int m;
        if (p->anchored)
            m = gm(p->pat, s);
        else {
            const char *b2 = strrchr(s, '/');
            m = gm(p->pat, b2 ? b2 + 1 : s);
        }
        if (m)
            res = !p->neg;
    }
    return res;
}
static int has_tracked_under(const char *rel) {
    if (!trk || !trk->n)
        return 0;
    char *pre = fmt("%s/", rel);
    size_t l = strlen(pre);
    int lo = 0, hi = trk->n - 1, res = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (strcmp(trk->e[mid].path, pre) < 0)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    if (lo < trk->n && !strncmp(trk->e[lo].path, pre, l))
        res = 1;
    free(pre);
    return res;
}
static CE *cc_old, *cc_new;
static int ncc_old, ncc_new, ccap_new, cc_changed, cc_ok;
#ifdef __APPLE__
#define ST_MT(st) ((st).st_mtimespec)
#else
#define ST_MT(st) ((st).st_mtim)
#endif
static int cecmp(const void *a, const void *b) {
    return strcmp(((const CE *)a)->p, ((const CE *)b)->p);
}
static void cache_load(void) {
    cc_ok = !getenv("BIO_NOCACHE");
    ncc_old = ncc_new = 0;
    cc_changed = 0;
    if (!cc_ok)
        return;
    size_t n;
    char *d = rd(".bio/cache", &n);
    if (!d) {
        cc_changed = 1;
        return;
    }
    int cap2 = 0;
    for (char *l = d; *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        CE c;
        char hh[70];
        int off = 0;
        if (sscanf(l, "%lld %lld %ld %64s %n", &c.sz, &c.ms, &c.ns, hh, &off) == 4 && strlen(hh) == 64 &&
            l[off]) {
            if (ncc_old == cap2) {
                cap2 = cap2 ? cap2 * 2 : 256;
                cc_old = xr(cc_old, cap2 * sizeof(CE));
            }
            c.p = xs(l + off);
            strcpy(c.h, hh);
            cc_old[ncc_old++] = c;
        }
        if (!e)
            break;
        l = e + 1;
    }
    free(d);
    if (ncc_old)
        qsort(cc_old, ncc_old, sizeof(CE), cecmp);
}
static const char *cache_get(const char *rel, const struct stat *st) {
    if (!cc_ok || !ncc_old)
        return NULL;
    CE k;
    k.p = (char *)rel;
    CE *c = bsearch(&k, cc_old, ncc_old, sizeof(CE), cecmp);
    if (c && c->sz == (long long)st->st_size && c->ms == (long long)ST_MT(*st).tv_sec &&
        c->ns == (long)ST_MT(*st).tv_nsec)
        return c->h;
    return NULL;
}
static void cache_note(const char *rel, const struct stat *st, const char *h, int was_hit) {
    if (!cc_ok || strchr(rel, '\n'))
        return;
    if (!was_hit) {
        cc_changed = 1;
        if (ST_MT(*st).tv_sec >= time(NULL) - 2)
            return;
    } /* too fresh to trust: it could change again within the same clock tick */
    if (ncc_new == ccap_new) {
        ccap_new = ccap_new ? ccap_new * 2 : 256;
        cc_new = xr(cc_new, ccap_new * sizeof(CE));
    }
    CE c = {xs(rel), (long long)st->st_size, (long long)ST_MT(*st).tv_sec, (long)ST_MT(*st).tv_nsec, {0}};
    strcpy(c.h, h);
    cc_new[ncc_new++] = c;
}
static void cache_save(void) {
    if (!cc_ok)
        return;
    if (ncc_new != ncc_old)
        cc_changed = 1;
    if (cc_changed) {
        Buf b = {0};
        for (int i = 0; i < ncc_new; i++)
            bf(&b, "%lld %lld %ld %s %s\n", cc_new[i].sz, cc_new[i].ms, cc_new[i].ns, cc_new[i].h,
               cc_new[i].p);
        wr(".bio/cache", b.d ? b.d : "", b.n, 0644);
    }
    for (int i = 0; i < ncc_new; i++)
        free(cc_new[i].p);
    for (int i = 0; i < ncc_old; i++)
        free(cc_old[i].p);
    free(cc_new);
    free(cc_old);
    cc_new = cc_old = NULL;
    ncc_new = ncc_old = ccap_new = 0;
}
/* anything scan() cannot read is collected here; the save is aborted (an unreadable file must never be recorded as deleted) */
static Buf scan_bad;
static void scan_fail(const char *path, int err) {
    if (err == ENOENT)
        return;
    bf(&scan_bad, "  %s  (%s)\n", path, strerror(err));
}
static void scan(Man *m, const char *dir, int store) {
    DIR *D = opendir(dir[0] ? dir : ".");
    if (!D) {
        scan_fail(dir[0] ? dir : ".", errno);
        return;
    }
    int mark = npat;
    {
        char *gi = dir[0] ? fmt("%s/.gitignore", dir) : xs(".gitignore");
        add_pat_file(gi, dir);
        free(gi);
    }
    struct dirent *e;
    while ((e = readdir(D))) {
        const char *nm = e->d_name;
        if (!strcmp(nm, ".") || !strcmp(nm, "..") || !strcmp(nm, ".bio") || !strcmp(nm, ".git") ||
            !strncmp(nm, ".bio-tmp-", 9))
            continue;
        char *rel = dir[0] ? fmt("%s/%s", dir, nm) : xs(nm);
        struct stat st;
        if (lstat(rel, &st)) {
            scan_fail(rel, errno);
            free(rel);
            continue;
        }
        int isd = S_ISDIR(st.st_mode);
        int tracked =
            trk && (isd ? (has_tracked_under(rel) || mfind(trk, rel) != NULL) : mfind(trk, rel) != NULL);
        if (!tracked && ignored(rel, isd)) {
            free(rel);
            continue;
        }
        char h[65];
        if (isd) {
            char *gp = fmt("%s/.git", rel);
            int sub = exists(gp);
            free(gp);
            if (sub) { /* nested repository = submodule: remember only which commit it is at */
                if (have_git()) {
                    char *q = shq(rel), *o = cap(NULL, "git -C %s rev-parse HEAD 2>/dev/null", q);
                    trim(o);
                    if (is_sha1(o))
                        madd(m, rel, 160000, o);
                    free(o);
                    free(q);
                }
            } else
                scan(m, rel, store);
        } else if (S_ISLNK(st.st_mode)) {
            char t[PATH_MAX];
            ssize_t n = readlink(rel, t, sizeof t - 1);
            if (n >= 0) {
                if (store)
                    put(t, n, h);
                else
                    hashhex(t, n, h);
                madd(m, rel, 120000, h);
            } else
                scan_fail(rel, errno);
        } else if (S_ISREG(st.st_mode)) {
            int mode = (st.st_mode & 0100) ? 100755 : 100644;
            const char *ch = cache_get(rel, &st);
            char op[200];
            if (ch && (!store || (obj_path(ch, op), exists(op)))) {
                strcpy(h, ch);
                madd(m, rel, mode, h);
                cache_note(rel, &st, h, 1);
            } else if (st.st_size > (off_t)BIG_FILE) {
                if (put_stream(rel, store, h)) {
                    madd(m, rel, mode, h);
                    cache_note(rel, &st, h, 0);
                } else
                    scan_fail(rel, errno ? errno : EIO);
            } else {
                size_t n;
                char *d = rd(rel, &n);
                if (d) {
                    if (store)
                        put(d, n, h);
                    else
                        hashhex(d, n, h);
                    madd(m, rel, mode, h);
                    cache_note(rel, &st, h, 0);
                    free(d);
                } else
                    scan_fail(rel, errno ? errno : EIO);
            }
        }
        free(rel);
    }
    closedir(D);
    npat = mark;
}
void scan_all(Man *m, int store) {
    Man hm = {0};
    mload(head_commit(), &hm);
    trk = &hm;
    cache_load();
    scan_bad.n = 0;
    scan(m, "", store);
    cache_save();
    trk = NULL;
    if (scan_bad.n) {
        fprintf(
            stderr,
            "bio: stopped - these files or folders cannot be read, so they would have been recorded as deleted:\n%.*s"
            "Fix the permissions, or add them to .gitignore, then try again.\n",
            (int)scan_bad.n, scan_bad.d);
        exit(1);
    }
    msort(m);
    int add = 0; /* submodule folders that are not checked out keep their saved commit */
    for (int i = 0; i < hm.n; i++)
        if (hm.e[i].mode == 160000 && !mfind(m, hm.e[i].path)) {
            char *gp = fmt("%s/.git", hm.e[i].path);
            int has = exists(gp);
            free(gp);
            if (!has) {
                madd(m, hm.e[i].path, 160000, hm.e[i].h);
                add = 1;
            }
        }
    if (add)
        msort(m);
}
/* never write through a symbolic link: a repository could use one to put files outside the folder */
void no_link_parents(const char *path) {
    char *p = xs(path);
    for (char *q = p; (q = strchr(q, '/')); q++) {
        *q = 0;
        struct stat st;
        if (lstat(p, &st) == 0 && S_ISLNK(st.st_mode))
            die("refusing to write through the link '%s'", p);
        *q = '/';
    }
    free(p);
}
void write_ent(const Ent *e) {
    if (!safe_rel(e->path))
        die("refusing to write unsafe path '%s'", e->path);
    no_link_parents(e->path);
    if (e->mode != 160000 && e->mode != 120000) {
        char op[200];
        struct stat os;
        obj_path(e->h, op);
        if (stat(op, &os) == 0 && os.st_size > (off_t)BIG_FILE) {
            copy_atomic(op, e->path, wt_mode(e->mode));
            return;
        }
    }
    if (e->mode == 160000) {
        mkpar(e->path);
        if (!isdir(e->path))
            mkdir(e->path, 0777);
        return;
    } /* submodules are managed by git */
    size_t n;
    char *d = get(e->h, &n);
    if (e->mode == 120000) {
        mkpar(e->path);
        unlink(e->path);
        char *t = xm(n + 1);
        memcpy(t, d, n);
        t[n] = 0;
        if (symlink(t, e->path))
            die("cannot link %s", e->path);
        free(t);
    } else
        wr(e->path, d, n, wt_mode(e->mode));
    free(d);
}
/* make the folder look exactly like the snapshot */
void restore_tree(Man *t) {
    Man w = {0};
    scan_all(&w, 0);
    for (int i = 0; i < w.n; i++)
        if (!mfind(t, w.e[i].path) && w.e[i].mode != 160000) {
            unlink(w.e[i].path);
            rmpar(w.e[i].path);
        }
    for (int i = 0; i < t->n; i++) {
        if (t->e[i].mode == 160000) {
            write_ent(&t->e[i]);
            continue;
        }
        Ent *x = mfind(&w, t->e[i].path);
        if (x && !strcmp(x->h, t->e[i].h) && x->mode == t->e[i].mode)
            continue;
        write_ent(&t->e[i]);
    }
}
int is_dirty(void) {
    Man h = {0}, w = {0};
    Chg *c;
    mload(head_commit(), &h);
    scan_all(&w, 0);
    return mdiff(&h, &w, &c);
}
