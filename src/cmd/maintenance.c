#include "../bio.h"

static int pid_alive(long pid);
static void stale_walk(const char *dir, int rm);
static int repair_blob_from_git(const char *bio_id);
static void to_commit(const char *h);
static char *undo_peek(void);
static void undo_drop(void);
static int sameent(Ent *a, Ent *b);
static int pcmp(const void *a, const void *b);

/* ---- stale temp files: .bio-tmp-* next to files, .bio/obj/.tmp-PID and .imp-PID. Removed once they are over an hour old
 * (and, for the PID ones, the process is gone). Run by tidy and verify. ---- */
static int pid_alive(long pid) {
    return pid > 0 && (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}
static long stale_n;
static void stale_walk(const char *dir, int rm) {
    DIR *D = opendir(dir[0] ? dir : ".");
    if (!D)
        return;
    struct dirent *e;
    time_t now = time(NULL);
    while ((e = readdir(D))) {
        const char *nm = e->d_name;
        if (!strcmp(nm, ".") || !strcmp(nm, "..") || !strcmp(nm, ".git"))
            continue;
        char *p = dir[0] ? fmt("%s/%s", dir, nm) : xs(nm);
        struct stat st;
        if (lstat(p, &st)) {
            free(p);
            continue;
        }
        if (S_ISDIR(st.st_mode))
            stale_walk(p, rm);
        else if (now - st.st_mtime > 3600) {
            int stale = 0;
            if (!strncmp(nm, ".bio-tmp-", 9))
                stale = 1;
            else if (!strncmp(dir, ".bio/obj", 8) && (!strncmp(nm, ".tmp-", 5) || !strncmp(nm, ".imp-", 5)))
                stale = !pid_alive(atol(nm + 5));
            if (stale) {
                stale_n++;
                if (rm)
                    unlink(p);
            }
        }
        free(p);
    }
    closedir(D);
}
long clean_stale(int rm) {
    stale_n = 0;
    stale_walk("", rm);
    return stale_n;
}
static int repair_blob_from_git(const char *bio_id) {
    char g[41];
    if (!map_get("b2g", bio_id, g))
        return 0;
    char out[65];
    if (!import_blob(g, out))
        return 0;
    return !strcmp(out, bio_id);
}
int cmd_verify(char **a, int n) {
    int repair = 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(a[i], "--repair"))
            repair = 1;
    {
        long st = clean_stale(1);
        if (st)
            printf("removed %ld stale temporary file%s\n", st, st == 1 ? "" : "s");
    }
    DIR *D = opendir(".bio/obj");
    if (!D)
        die("no objects folder");
    long ok = 0, bad = 0;
    struct dirent *e;
    while ((e = readdir(D))) {
        if (strlen(e->d_name) != 2 || e->d_name[0] == '.')
            continue;
        char *dp = fmt(".bio/obj/%s", e->d_name);
        DIR *E = opendir(dp);
        if (E) {
            struct dirent *f;
            while ((f = readdir(E))) {
                if (f->d_name[0] == '.')
                    continue;
                char *fp = fmt("%s/%s", dp, f->d_name);
                char h[65];
                if (put_stream(fp, 0, h)) {
                    char want[512]; /* two d_name parts */
                    snprintf(want, sizeof want, "%s%s", e->d_name, f->d_name);
                    if (strcmp(h, want)) {
                        printf("damaged: %s\n", want);
                        bad++;
                    } else
                        ok++;
                } else {
                    printf("unreadable: %s\n", fp);
                    bad++;
                }
                free(fp);
            }
            closedir(E);
        }
        free(dp);
    }
    closedir(D);
    /* walk every reachable commit: tree, parents, blobs must exist */
    Set roots = {0}, commits = {0};
    load_refs();
    for (int i = 0; i < nrefs; i++) {
        char p[200];
        obj_path(refs[i].h, p);
        if (!exists(p)) {
            printf("branch '%s' points to a missing version\n", refs[i].name);
            bad++;
            if (repair) {
                char gg[41];
                if (map_get("b2g", refs[i].h, gg))
                    import_rev(gg);
            }
        } else
            sadd(&roots, refs[i].h);
    }
    char *hc = head_commit();
    if (hc)
        sadd(&roots, hc);
    for (int i = 0; i < roots.c; i++)
        if (roots.used[i])
            ancestors(roots.k[i], &commits);
    for (int i = 0; i < commits.c; i++)
        if (commits.used[i]) {
            char p[200];
            obj_path(commits.k[i], p);
            if (!exists(p)) {
                printf("missing commit %.8s\n", commits.k[i]);
                bad++;
                continue;
            }
            Cm c;
            rcm(commits.k[i], &c);
            obj_path(c.tree, p);
            if (!exists(p)) {
                printf("missing tree %.8s (commit %.8s)\n", c.tree, commits.k[i]);
                bad++;
            }
            for (int j = 0; j < c.np; j++) {
                obj_path(c.par[j], p);
                if (!exists(p)) {
                    printf("missing parent %.8s\n", c.par[j]);
                    bad++;
                }
            }
            Man m = {0};
            mload_tree(c.tree, &m);
            for (int k = 0; k < m.n; k++) {
                if (m.e[k].mode == 160000)
                    continue;
                obj_path(m.e[k].h, p);
                if (!exists(p)) {
                    printf("missing blob %.8s (%s)\n", m.e[k].h, m.e[k].path);
                    bad++;
                    if (repair && repair_blob_from_git(m.e[k].h)) {
                        printf("  repaired %.8s from git\n", m.e[k].h);
                        bad--;
                        ok++;
                    }
                }
            }
            mfree(&m);
        }
    printf("%ld object%s checked, %ld problem%s\n", ok + bad, ok + bad == 1 ? "" : "s", bad,
           bad == 1 ? "" : "s");
    return bad ? 1 : 0;
}
int cmd_log(char **a, int n) {
    int lim = 15, all = 0, graph = 0;
    const char *needle = NULL;
    for (int i = 0; i < n; i++) {
        if (!strcmp(a[i], "all") || !strcmp(a[i], "--all")) {
            all = 1;
            lim = 1 << 30;
        } else if (!strcmp(a[i], "--graph"))
            graph = 1;
        else if ((!strcmp(a[i], "-S") || !strcmp(a[i], "--grep") || !strcmp(a[i], "--author") ||
                  !strcmp(a[i], "--file")) &&
                 i + 1 < n) {
            needle = a[++i];
        } else if (atoi(a[i]) > 0)
            lim = atoi(a[i]);
    }
    load_refs();
    char *cb = cur_branch();
    Set seen = {0};
    char **q = NULL;
    int qn = 0, qc = 0;
    if (all) {
        for (int i = 0; i < nrefs; i++) {
            q = xr(q, (++qc) * sizeof(char *));
            q[qn++] = xs(refs[i].h);
        }
    } else {
        char *h = head_commit();
        if (!h) {
            puts(tr("nothing saved yet"));
            return 0;
        }
        q = xm(sizeof(char *));
        q[qn++] = xs(h);
        qc = 1;
    }
    int shown = 0;
    while (qn && shown < lim) {
        char *h = q[--qn];
        if (!sadd(&seen, h)) {
            free(h);
            continue;
        }
        Cm c;
        rcm(h, &c);
        char *first = xs(c.msg);
        char *nl = strchr(first, '\n');
        if (nl)
            *nl = 0;
        int match = 1;
        if (needle) {
            match = 0;
            if (c.msg && strstr(c.msg, needle))
                match = 1;
            if (c.author && strstr(c.author, needle))
                match = 1;
            if (!match) {
                Man m = {0};
                mload_tree(c.tree, &m);
                for (int k = 0; k < m.n; k++)
                    if (strstr(m.e[k].path, needle)) {
                        match = 1;
                        break;
                    }
                mfree(&m);
            }
        }
        if (match) {
            char d[32];
            fmtdate(c.ts, d, sizeof d);
            char nm[256] = "", col[64];
            if (c.author) {
                snprintf(nm, sizeof nm, "%s", c.author);
                char *lt = strstr(nm, " <");
                if (lt)
                    *lt = 0;
            }
            pad_cp(nm, 12, col, sizeof col);
            Buf dec = {0};
            for (int i = 0; i < nrefs; i++)
                if (!strcmp(refs[i].h, h)) {
                    bs(&dec, dec.n ? ", " : " (");
                    bs(&dec, refs[i].name);
                    if (cb && !strcmp(cb, refs[i].name))
                        bs(&dec, " *");
                }
            if (dec.n)
                bs(&dec, ")");
            if (graph)
                printf("* ");
            printf("%.8s  %s  %s  %s%s\n", h, d, col, first, dec.d ? dec.d : "");
            if (graph && c.np > 1)
                for (int i = 1; i < c.np; i++)
                    printf("|\\  parent %.8s\n", c.par[i]);
            shown++;
            free(dec.d);
        }
        free(first);
        for (int i = 0; i < c.np; i++) {
            if (qn == qc) {
                qc = qc ? qc * 2 : 16;
                q = xr(q, qc * sizeof(char *));
            }
            q[qn++] = xs(c.par[i]);
        }
        free(h);
    }
    free(q);
    return 0;
}
int cmd_branch(char **a, int n) {
    if (!n) {
        load_refs();
        char *cb = cur_branch();
        for (int i = 0; i < nrefs; i++)
            printf("%c %s\n", cb && !strcmp(cb, refs[i].name) ? '*' : ' ', refs[i].name);
        if (!nrefs)
            puts(tr("no branches yet (save something first)"));
        return 0;
    }
    if ((!strcmp(a[0], "-d") || !strcmp(a[0], "-D")) && n > 1) {
        int force = a[0][1] == 'D';
        char *cb = cur_branch();
        if (cb && !strcmp(cb, a[1]))
            die("cannot delete the branch you are on");
        char *tip = ref_get(a[1]);
        if (!tip)
            die("no branch '%s'", a[1]);
        if (!force) {
            char *hc = head_commit();
            if (!hc || !is_anc(tip, hc))
                die("branch '%s' has work that is not merged into the current branch. Merge it first, or delete it anyway with:  bio br -D %s",
                    a[1], a[1]);
        }
        char *p = fmt(".bio/refs/%s", a[1]);
        unlink(p);
        free(p);
        if (isdir(".git") &&
            have_git()) { /* update-ref also removes it from packed-refs, so it cannot come back */
            char *q = shq(a[1]);
            run("git update-ref -d refs/heads/%s >/dev/null 2>&1", q);
            free(q);
        }
        p = fmt(".git/refs/heads/%s", a[1]);
        unlink(p);
        free(p);
        p = fmt(".bio/synced/%s", a[1]);
        unlink(p);
        free(p);
        div_clear(a[1]);
        reflog_add(a[1], tip, NULL);
        printf("deleted branch %s (it was at %.8s)\n", a[1], tip);
        return 0;
    }
    if ((!strcmp(a[0], "-m") || !strcmp(a[0], "--move") || !strcmp(a[0], "-M")) && n >= 3) {
        const char *old = a[1], *nw = a[2];
        if (!valid_name(nw))
            die("bad branch name");
        char *tip = ref_get(old);
        if (!tip)
            die("no branch '%s'", old);
        if (ref_get(nw))
            die("branch '%s' already exists", nw);
        ref_conflict_die(nw);
        ref_set(nw, tip);
        char *p = fmt(".bio/refs/%s", old);
        unlink(p);
        free(p);
        char *cb = cur_branch();
        if (cb && !strcmp(cb, old))
            set_head_branch(nw);
        if (isdir(".git") && have_git()) {
            char *qo = shq(old), *qn = shq(nw);
            run("git branch -m %s %s >/dev/null 2>&1", qo, qn);
            free(qo);
            free(qn);
        }
        p = fmt(".bio/synced/%s", old);
        char *s = readline(p);
        unlink(p);
        free(p);
        if (s) {
            p = fmt(".bio/synced/%s", nw);
            wrs(p, s);
            free(p);
            free(s);
        }
        div_clear(old);
        printf("renamed branch %s -> %s\n", old, nw);
        return 0;
    }
    if (!valid_name(a[0]))
        die("bad branch name");
    if (ref_get(a[0]))
        die("branch '%s' already exists", a[0]);
    ref_conflict_die(a[0]);
    char *h = head_commit();
    if (n >= 2) {
        char t[65];
        if (!resolve(a[1], t))
            die("cannot find start '%s'", a[1]);
        h = xs(t);
    }
    if (!h)
        die("save something first (bio save)");
    ref_set(a[0], h);
    printf("created branch %s (switch with: bio sw %s)\n", a[0], a[0]);
    return 0;
}
static void to_commit(const char *h) {
    Man m = {0};
    mload(h, &m);
    restore_tree(&m);
}
int cmd_switch(char **a, int n) {
    take_force(&a, &n, 1);
    int create = 0;
    if (n && (!strcmp(a[0], "-c") || !strcmp(a[0], "-b"))) {
        create = 1;
        a++;
        n--;
    }
    if (!n)
        die("usage: bio sw [-c] <branch|id>");
    const char *name = a[0];
    char *cb = cur_branch();
    if (create) {
        if (!valid_name(name))
            die("bad branch name");
        if (ref_get(name))
            die("branch '%s' already exists", name);
        ref_conflict_die(name);
        char *h = head_commit();
        if (!h)
            die("save something first (bio save)");
        ref_set(name, h);
        set_head_branch(name);
        printf("on new branch %s\n", name);
        return 0;
    }
    char t[65];
    if (!resolve(name, t) && have_git() && isdir(".git") && valid_name(name)) {
        /* branch that exists only on a server: make a local copy, like git does */
        char *q = shq(name);
        char *o =
            cap(NULL, "git for-each-ref --format='%%(objectname)' \"refs/remotes/*/\"%s 2>/dev/null", q);
        char *nl = strchr(o, '\n');
        if (nl)
            *nl = 0;
        char b[65];
        if (is_sha1(o) && import_rev(o) && map_get("g2b", o, b)) {
            ref_set(name, b);
            printf("created local branch %s from the server\n", name);
        }
    }
    if (!resolve(name, t))
        die("no branch or version called '%s'", name);
    if (cb && !strcmp(cb, name)) {
        puts(tr("already there"));
        return 0;
    }
    autosave("autosave before switching");
    to_commit(t);
    char *r = ref_get(name);
    if (r) {
        set_head_branch(name);
        printf("on %s\n", name);
    } else {
        set_head_commit(t);
        printf("viewing %.8s (detached)\n", t);
    }
    return 0;
}
/* bio back            one version older
 * bio back ~N | -n N  N versions older
 * bio back <id|name>  that version (an id made only of digits, like 1234, is an id, not a count)
 * bio back N          (old habit) N versions older, but only when N is not the start of a real version id */
int cmd_back(char **a, int n) {
    take_force(&a, &n, 1);
    char *h = head_commit();
    if (!h)
        die("nothing saved yet");
    char t[65];
    strcpy(t, h);
    int cnt = 0;
    const char *num = NULL;
    if (!n)
        cnt = 1;
    else if (!strcmp(a[0], "-n")) {
        if (n < 2)
            die("bio back -n needs a number");
        num = a[1];
    } else if (a[0][0] == '~' && a[0][1])
        num = a[0] + 1;
    if (num) {
        char *e;
        long k = strtol(num, &e, 10);
        if (*e || k < 1 || k > 1000000)
            die("'%s' is not a number of versions", num);
        cnt = (int)k;
    } else if (n) {
        int digits = a[0][0] != 0;
        for (const char *p = a[0]; *p; p++)
            if (*p < '0' || *p > '9')
                digits = 0;
        if (resolve(a[0], t))
            cnt = 0;
        else if (digits && strlen(a[0]) <= 4 && atoi(a[0]) > 0)
            cnt = atoi(a[0]);
        else
            die("cannot find '%s'", a[0]);
    }
    while (cnt-- > 0) {
        Cm c;
        rcm(t, &c);
        if (!c.np)
            die("no older version");
        strcpy(t, c.par[0]);
    }
    autosave("autosave before going back");
    to_commit(t);
    set_head_commit(t);
    printf("now viewing %.8s. Return with: bio sw <branch>\n", t);
    return 0;
}
/* .bio/UNDO is a stack: one version id per line, newest last (keeps the last 20) */
void undo_push(const char *id) {
    char *old = rd(".bio/UNDO", NULL);
    Buf b = {0};
    int k = 0, keep = 19;
    if (old) {
        int lines = 0;
        for (char *p = old; *p; p++)
            if (*p == '\n')
                lines++;
        int skip = lines > keep ? lines - keep : 0;
        for (char *l = old; *l;) {
            char *e = strchr(l, '\n');
            if (!e)
                break;
            if (k++ >= skip)
                bp(&b, l, e - l + 1);
            l = e + 1;
        }
    }
    bs(&b, id);
    bs(&b, "\n");
    wr(".bio/UNDO", b.d, b.n, 0644);
}
static char *undo_peek(void) {
    char *d = rd(".bio/UNDO", NULL);
    if (!d)
        return NULL;
    trim(d);
    if (!*d)
        return NULL;
    char *l = strrchr(d, '\n');
    return l ? l + 1 : d;
}
static void undo_drop(void) {
    size_t n;
    char *d = rd(".bio/UNDO", &n);
    if (!d)
        return;
    while (n && d[n - 1] == '\n')
        d[--n] = 0;
    char *l = strrchr(d, '\n');
    if (l) {
        l[1] = 0;
        wr(".bio/UNDO", d, strlen(d), 0644);
    } else
        unlink(".bio/UNDO");
}
int cmd_undo(char **a, int n) {
    Man h = {0}, w = {0};
    Chg *c;
    char *hc = head_commit();
    mload(hc, &h);
    scan_all(&w, 1);
    int nc = mdiff(&h, &w, &c);
    if (!nc && !exists(".bio/MERGE_HEAD")) {
        puts(tr("nothing to undo"));
        return 0;
    }
    Buf tb = {0};
    mser(&w, &tb);
    char t[65], out[65];
    put(tb.d, tb.n, t);
    char *par[1] = {hc};
    mkcommit(t, par, hc ? 1 : 0, "undo backup", out);
    undo_push(out);
    if (!n) {
        restore_tree(&h);
        unlink(".bio/MERGE_HEAD");
    } else
        for (int i = 0; i < n; i++) {
            char *p = rel_to_root(a[i]);
            size_t l = strlen(p);
            while (l > 1 && p[l - 1] == '/')
                p[--l] = 0;
            int hit = 0;
            if (!safe_rel(p)) {
                fprintf(stderr, "bio: not touching '%s'\n", a[i]);
                continue;
            }
            for (int k = 0; k < h.n; k++)
                if (!strcmp(h.e[k].path, p) || (!strncmp(h.e[k].path, p, l) && h.e[k].path[l] == '/')) {
                    write_ent(&h.e[k]);
                    hit = 1;
                }
            if (!hit) {
                no_link_parents(p);
                unlink(p);
                rmpar(p);
            }
        }
    puts(tr("undone. Changed your mind?  bio redo"));
    return 0;
}
int cmd_redo(void) {
    char *u = undo_peek();
    if (!u)
        die("nothing to redo");
    if (is_dirty())
        die("you have unsaved changes: save them or undo first");
    to_commit(u);
    undo_drop();
    puts(tr("restored what undo threw away"));
    return 0;
}
static int sameent(Ent *a, Ent *b) {
    if (!a || !b)
        return !a && !b;
    return !strcmp(a->h, b->h) && a->mode == b->mode;
}
static int pcmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
/* Built-in 3-way line merge, used when git is not installed. */
typedef struct {
    const char *p;
    size_t n; /* includes the '\n', so a missing final newline counts as a change */
    int id;
} Line;

static Line *split_lines(const char *data, size_t len, int *count) {
    Line *l = NULL;
    int n = 0, cap_n = 0;
    for (size_t i = 0; i < len;) {
        const char *e = memchr(data + i, '\n', len - i);
        size_t sz = e ? (size_t)(e - (data + i)) + 1 : len - i;
        if (n == cap_n) {
            cap_n = cap_n ? cap_n * 2 : 64;
            l = xr(l, cap_n * sizeof(Line));
        }
        l[n].p = data + i;
        l[n++].n = sz;
        i += sz;
    }
    *count = n;
    return l;
}

static int line_cmp(const void *x, const void *y) {
    const Line *a = *(Line *const *)x, *b = *(Line *const *)y;
    if (a->n != b->n)
        return a->n < b->n ? -1 : 1;
    return memcmp(a->p, b->p, a->n);
}

static int line_eq(const Line *a, const Line *b) {
    return a->n == b->n && !memcmp(a->p, b->p, a->n);
}

/* Give equal lines equal ids, so the LCS below compares integers. */
static int number_lines(Line *const *v, int n) {
    int id = 0;
    for (int i = 0; i < n; i++) {
        if (i && !line_eq(v[i - 1], v[i]))
            id++;
        v[i]->id = id;
    }
    return n ? id + 1 : 0;
}

/* Scratch space shared by every LCS row: where each id occurs in b. */
typedef struct {
    int *head, *next, *count;
    uint64_t **mask; /* ready-made bit masks for ids that are frequent in b */
} Occ;

/* row[j] = length of the LCS of a[0..na) and b[0..j); rev reads both backwards.
 * Bit-parallel (Hyyro): 64 lines of b per operation, same values as the
 * classic table. */
static void lcs_row(const Line *a, int na, const Line *b, int nb, int rev, int *row, Occ *oc) {
    int words = (nb + 63) / 64;
    uint64_t *v = xm(words * sizeof(*v)), *m = xm(words * sizeof(*m));
    memset(v, 0xff, words * sizeof(*v));
    memset(m, 0, words * sizeof(*m));
    for (int j = 0; j < nb; j++) {
        int id = b[rev ? nb - 1 - j : j].id;
        oc->next[j] = oc->head[id];
        oc->head[id] = j;
        oc->count[id]++;
    }
    for (int i = 0; i < na; i++) {
        int id = a[rev ? na - 1 - i : i].id, h = oc->head[id];
        if (h < 0)
            continue;
        /* Setting one bit per occurrence is cheap for rare lines; a line that
         * repeats a lot ("}" or blank) gets its mask built once and reused. */
        int frequent = oc->count[id] > words;
        uint64_t *use = frequent ? oc->mask[id] : m;
        if (!use) {
            use = oc->mask[id] = xm(words * sizeof(*use));
            memset(use, 0, words * sizeof(*use));
            for (int j = h; j >= 0; j = oc->next[j])
                use[j / 64] |= (uint64_t)1 << (j % 64);
        } else if (!frequent) {
            for (int j = h; j >= 0; j = oc->next[j])
                m[j / 64] |= (uint64_t)1 << (j % 64);
        }
        uint64_t carry = 0;
        for (int w = 0; w < words; w++) {
            uint64_t u = v[w] & use[w], sum = v[w] + u, c = sum < u;
            sum += carry;
            c |= sum < carry;
            v[w] = sum | (v[w] & ~u);
            carry = c;
        }
        if (!frequent)
            for (int j = h; j >= 0; j = oc->next[j])
                m[j / 64] = 0;
    }
    row[0] = 0;
    for (int j = 0; j < nb; j++) {
        row[j + 1] = row[j] + !((v[j / 64] >> (j % 64)) & 1);
        int id = b[j].id;
        oc->head[id] = -1;
        oc->count[id] = 0;
        free(oc->mask[id]);
        oc->mask[id] = NULL;
    }
    free(v);
    free(m);
}

/* Set map[i] to the line of b matched with a[i] along a longest common
 * subsequence (Hirschberg: linear memory). Unmatched entries are left alone. */
static void lcs_map(const Line *a, int na, const Line *b, int nb, int ai, int bi, int *map, Occ *oc) {
    while (na && nb && a->id == b->id) {
        map[ai++] = bi++;
        a++, b++, na--, nb--;
    }
    while (na && nb && a[na - 1].id == b[nb - 1].id) {
        map[ai + na - 1] = bi + nb - 1;
        na--, nb--;
    }
    if (!na || !nb)
        return;
    if (na == 1) {
        for (int j = 0; j < nb; j++)
            if (a->id == b[j].id) {
                map[ai] = bi + j;
                break;
            }
        return;
    }
    int mid = na / 2, cut = 0;
    int *f = xm((nb + 1) * sizeof(int)), *r = xm((nb + 1) * sizeof(int));
    lcs_row(a, mid, b, nb, 0, f, oc);
    lcs_row(a + mid, na - mid, b, nb, 1, r, oc);
    for (int j = 1; j <= nb; j++)
        if (f[j] + r[nb - j] > f[cut] + r[nb - cut])
            cut = j;
    free(f);
    free(r);
    lcs_map(a, mid, b, cut, ai, bi, map, oc);
    lcs_map(a + mid, na - mid, b + cut, nb - cut, ai + mid, bi + cut, map, oc);
}

static int same_span(const Line *a, int na, const Line *b, int nb) {
    if (na != nb)
        return 0;
    for (int i = 0; i < na; i++)
        if (!line_eq(&a[i], &b[i]))
            return 0;
    return 1;
}

static void put_span(Buf *m, const Line *l, int n) {
    for (int i = 0; i < n; i++)
        bf(m, "%.*s", (int)l[i].n, l[i].p);
}

/* A conflict marker must start on its own line. */
static void end_line(Buf *m) {
    if (m->n && m->d[m->n - 1] != '\n')
        bs(m, "\n");
}

/* diff3: walk the base; between lines both sides kept, take whichever side
 * changed. Returns 1 if any conflict markers were written. */
static int merge_lines(Buf *m, Line *bl, int nb, Line *ol, int no, Line *tl, int nt) {
    int *mo = xm((nb + 1) * sizeof(int)), *mt = xm((nb + 1) * sizeof(int));
    for (int i = 0; i < nb; i++)
        mo[i] = mt[i] = -1;
    int all = nb + no + nt, k0 = 0;
    Line **v = xm((all + 1) * sizeof(*v));
    for (int i = 0; i < nb; i++)
        v[k0++] = &bl[i];
    for (int i = 0; i < no; i++)
        v[k0++] = &ol[i];
    for (int i = 0; i < nt; i++)
        v[k0++] = &tl[i];
    qsort(v, all, sizeof(*v), line_cmp);
    int ids = number_lines(v, all);
    free(v);
    Occ oc = {xm((ids + 1) * sizeof(int)), xm(((no > nt ? no : nt) + 1) * sizeof(int)),
              xm((ids + 1) * sizeof(int)), xm((ids + 1) * sizeof(uint64_t *))};
    memset(oc.head, -1, (ids + 1) * sizeof(int));
    memset(oc.count, 0, (ids + 1) * sizeof(int));
    memset(oc.mask, 0, (ids + 1) * sizeof(uint64_t *));
    lcs_map(bl, nb, ol, no, 0, 0, mo, &oc);
    lcs_map(bl, nb, tl, nt, 0, 0, mt, &oc);
    free(oc.head);
    free(oc.next);
    free(oc.count);
    free(oc.mask);
    int i = 0, o = 0, t = 0, had = 0;
    while (i < nb || o < no || t < nt) {
        int k = i;
        while (k < nb && (mo[k] < 0 || mt[k] < 0))
            k++;
        int eo = k < nb ? mo[k] : no, et = k < nb ? mt[k] : nt;
        if (k == i && eo == o && et == t) { /* unchanged on both sides */
            put_span(m, &bl[i], 1);
            i++, o++, t++;
            continue;
        }
        if (same_span(&ol[o], eo - o, &bl[i], k - i))
            put_span(m, &tl[t], et - t);
        else if (same_span(&tl[t], et - t, &bl[i], k - i) || same_span(&ol[o], eo - o, &tl[t], et - t))
            put_span(m, &ol[o], eo - o);
        else {
            end_line(m);
            bs(m, "<<<<<<< yours\n");
            put_span(m, &ol[o], eo - o);
            end_line(m);
            bs(m, "=======\n");
            put_span(m, &tl[t], et - t);
            end_line(m);
            bs(m, ">>>>>>> theirs\n");
            had = 1;
        }
        i = k, o = eo, t = et;
    }
    free(mo);
    free(mt);
    return had;
}

/* Merge a text file changed on both sides. Returns 1 if it is left in conflict. */
static int merge_text(const char *p, const Ent *eo, const char *od, size_t lo, const char *td, size_t lt,
                      const char *bd, size_t lb) {
    if (have_git()) {
        char *fo = tmpwrite(od, lo), *ft = tmpwrite(td, lt), *fb = tmpwrite(bd, lb);
        size_t ml;
        char *mg = cap(&ml, "git merge-file -p -L yours -L base -L theirs %s %s %s 2>/dev/null", fo, fb, ft);
        int merged = cap_rc >= 0 && cap_rc < 128, conflicted = 0;
        if (merged) {
            no_link_parents(p);
            wr(p, mg, ml, wt_mode(eo->mode));
            conflicted = cap_rc > 0;
        }
        unlink(fo);
        unlink(ft);
        unlink(fb);
        if (merged)
            return conflicted;
    }
    Buf m = {0};
    int no, nt, nb;
    Line *ol = split_lines(od, lo, &no), *tl = split_lines(td, lt, &nt), *bl = split_lines(bd, lb, &nb);
    int had = merge_lines(&m, bl, nb, ol, no, tl, nt);
    free(bl);
    free(ol);
    free(tl);
    no_link_parents(p);
    wr(p, m.d, m.n, wt_mode(eo->mode));
    free(m.d);
    return had;
}

/* Apply "their" change to one path. eo/et/eb are ours, theirs and the base entry
 * (NULL if absent). Returns 1 and describes the problem in list on conflict. */
static int merge_path(const char *p, Ent *eo, Ent *et, Ent *eb, Buf *list) {
    if (sameent(eo, et))
        return 0;
    if (sameent(eo, eb)) { /* only they changed it */
        if (et)
            write_ent(et);
        else {
            no_link_parents(p);
            unlink(p);
            rmpar(p);
        }
        return 0;
    }
    if (sameent(et, eb)) /* only we changed it */
        return 0;
    if ((eo && eo->mode == 160000) || (et && et->mode == 160000)) {
        bf(list, "  %s (submodule; kept yours)\n", p);
        return 1;
    }
    if (!eo && et) {
        write_ent(et);
        bf(list, "  %s (deleted here, changed there; kept their version)\n", p);
        return 1;
    }
    if (eo && !et) {
        bf(list, "  %s (changed here, deleted there; kept yours)\n", p);
        return 1;
    }
    if (obj_size(eo->h) > (long long)BIG_FILE || obj_size(et->h) > (long long)BIG_FILE ||
        (eb && obj_size(eb->h) > (long long)BIG_FILE)) {
        bf(list, "  %s (big file changed on both sides; kept yours)\n", p);
        return 1;
    }
    size_t lo, lt, lb = 0;
    char *od = get(eo->h, &lo), *td = get(et->h, &lt), *bd = eb ? get(eb->h, &lb) : xs("");
    if (memchr(od, 0, lo) || memchr(td, 0, lt)) {
        bf(list, "  %s (binary; kept yours)\n", p);
        return 1;
    }
    if (!merge_text(p, eo, od, lo, td, lt, bd, lb))
        return 0;
    bf(list, "  %s\n", p);
    return 1;
}

/* Merge every path of commits oh (ours) and th (theirs) into the working tree.
 * Returns the number of conflicts. */
static int merge_files(const char *oh, const char *th, const char *base, Buf *list) {
    Man o = {0}, t = {0}, b = {0};
    mload(oh, &o);
    mload(th, &t);
    if (base)
        mload(base, &b);
    int tot = o.n + t.n + b.n, np = 0;
    char **names = xm((tot + 1) * sizeof(char *));
    for (int i = 0; i < o.n; i++)
        names[np++] = o.e[i].path;
    for (int i = 0; i < t.n; i++)
        names[np++] = t.e[i].path;
    for (int i = 0; i < b.n; i++)
        names[np++] = b.e[i].path;
    qsort(names, np, sizeof(char *), pcmp);
    int conflicts = 0;
    for (int i = 0; i < np; i++) {
        if (i && !strcmp(names[i], names[i - 1]))
            continue;
        const char *p = names[i];
        conflicts += merge_path(p, mfind(&o, p), mfind(&t, p), mfind(&b, p), list);
    }
    return conflicts;
}

/* Record a clean merge as a commit with two parents. */
static void commit_merge(char *oh, char *th, const char *branch) {
    Man w = {0};
    scan_all(&w, 1);
    Buf tb = {0};
    mser(&w, &tb);
    char tt[65], out[65];
    put(tb.d, tb.n, tt);
    char *par[2] = {oh, th};
    char *msg = fmt("merge %s", branch);
    mkcommit(tt, par, 2, msg, out);
    advance(out);
    printf("merged %s (%.8s)\n", branch, out);
}

int cmd_merge(char **a, int n) {
    take_force(&a, &n, 1);
    if (!n)
        die("usage: bio merge <branch>");
    char th[65];
    if (!resolve(a[0], th))
        die("no branch '%s'", a[0]);
    if (exists(".bio/MERGE_HEAD"))
        die("finish the current merge first (bio save) or cancel it (bio undo)");
    if (!head_commit())
        die("nothing saved yet");
    autosave("autosave before merge");
    char *oh = head_commit();
    if (!strcmp(oh, th)) {
        puts(tr("already up to date"));
        return 0;
    }
    char *base = merge_base(oh, th);
    if (base && !strcmp(base, th)) {
        puts(tr("already up to date"));
        return 0;
    }
    if (base && !strcmp(base, oh)) {
        to_commit(th);
        advance(th);
        printf("fast-forwarded to %.8s\n", th);
        return 0;
    }
    Buf list = {0};
    int conflicts = merge_files(oh, th, base, &list);
    if (conflicts) {
        char *s = fmt("%s\n", th);
        wrs(".bio/MERGE_HEAD", s);
        printf("merge needs your help in %d file%s:\n%s", conflicts, conflicts == 1 ? "" : "s", list.d);
        puts("fix them, then run: bio save     (or give up: bio undo)");
        return 1;
    }
    commit_merge(oh, th, a[0]);
    return 0;
}
int cmd_who(char **a, int n) {
    if (n < 2) {
        printf("you are: %s\n(set with: bio who <name> <email>)\n", ident());
        return 0;
    }
    const char *h = home_dir();
    char *name = clean_ident(join(a, n - 1)), *email = clean_ident(a[n - 1]),
         *p = fmt("%s/.bioconfig", h ? h : ".");
    char *s = fmt("%s\n%s\n", name, email);
    wrs(p, s);
    printf("ok: %s <%s>\n", name, email);
    return 0;
}
