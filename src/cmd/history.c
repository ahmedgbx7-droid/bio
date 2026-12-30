#include "../bio.h"

static int use_color(void);
static FILE *pager_start(void);
static void pager_end(FILE *f);

/* -f / --force-save: take the override flag out of a command's arguments (push/pull only accept --force-save: -f there belongs to git) */
void take_force(char ***a, int *n, int allow_short) {
    char **o = *a;
    int k = 0;
    for (int i = 0; i < *n; i++) {
        if (!strcmp(o[i], "--force-save") || (allow_short && !strcmp(o[i], "-f"))) {
            opt_force = 1;
            continue;
        }
        o[k++] = o[i];
    }
    *n = k;
}
int cmd_save(char **a, int n) {
    int amend = 0;
    while (n && a[0][0] == '-' && a[0][1]) {
        if (!strcmp(a[0], "-f") || !strcmp(a[0], "--force"))
            opt_force = 1;
        else if (!strcmp(a[0], "-n") || !strcmp(a[0], "--no-verify"))
            opt_nohook = 1;
        else if (!strcmp(a[0], "--no-plugins"))
            opt_noplug = 1;
        else if (!strcmp(a[0], "--amend"))
            amend = 1;
        else if (!strcmp(a[0], "-m") && n > 1) {
            a++;
            n--;
            break;
        } else if (!strcmp(a[0], "--")) {
            a++;
            n--;
            break;
        } /* everything after -- is the message, even if it starts with - */
        else
            die("unknown option '%s' for save (a message that starts with - goes after --: bio save -- \"-fix\")",
                a[0]);
        a++;
        n--;
    }
    char *msg = join(a, n);
    explicit_save = 1;
    unlink(".bio/LAST_SAVE");
    if (amend) {
        char *hc = head_commit();
        if (!hc)
            die("nothing to amend");
        Cm old;
        rcm(hc, &old);
        if (!msg || !*msg)
            msg = xs(old.msg ? old.msg : "");
        /* rebuild tip with same parents, new tree from working copy */
        Man w = {0};
        scan_all(&w, 1);
        Buf tb = {0};
        mser(&w, &tb);
        char th[65];
        put(tb.d, tb.n, th);
        char *pars[16];
        int np = old.np;
        for (int i = 0; i < np; i++)
            pars[i] = old.par[i];
        char nh[65];
        mkcommit(th, pars, np, msg, nh);
        char *br = cur_branch();
        if (br)
            ref_set(br, nh);
        else
            set_head_commit(nh);
        char *s = fmt("%s\n", nh);
        wrs(".bio/LAST_SAVE", s);
        free(s);
        printf("amended %.8s -> %.8s\n", hc, nh);
        sync_export();
        return 0;
    }
    int saved = save_impl(msg, 0);
    explicit_save = 0;
    if (saved) {
        sync_export();
        run_hook("post-commit", NULL);
        char *id = readline(".bio/LAST_SAVE");
        if (!opt_noplug)
            plug_hooks(1, id ? id : "", msg);
    }
    return save_rc;
}
/* status/diff/log: bio's own words are versions and numbers. Any other -flag is an error, unless this is a git folder:
 * then the whole command goes to git (so `bio d --stat` or `bio log --oneline` just work). "--" ends the flags;
 * what follows is taken as plain words. Returns when there is nothing to forward; the "--" itself is removed. */
void flags_or_git(const char *cmd, const char *gitsub, char ***a, int *n) {
    char **o = *a;
    for (int i = 0; i < *n; i++) {
        if (!strcmp(o[i], "--")) {
            for (int j = i; j + 1 < *n; j++)
                o[j] = o[j + 1];
            (*n)--;
            return;
        }
        if (o[i][0] != '-' || !o[i][1])
            continue;
        if (!isdir(".git") || !have_git())
            die("unknown option '%s' for %s (see: bio help)", o[i], cmd);
        sync_export();
        if (chdir(origcwd))
            die("cannot go back to your folder");
        Buf b = {0};
        bf(&b, "git %s", gitsub);
        for (int k = 0; k < *n; k++) {
            char *q = shq(o[k]);
            bf(&b, " %s", q);
        }
        int rc = run("%s", b.d);
        if (chdir(root))
            die("cannot enter %s", root);
        sync_import();
        exit(rc);
    }
}
int cmd_status(char **a, int n) {
    int quiet = 0, porcelain = 0;
    for (int i = 0; i < n; i++) {
        if (!strcmp(a[i], "-q") || !strcmp(a[i], "--quiet"))
            quiet = 1;
        else if (!strcmp(a[i], "--porcelain"))
            porcelain = 1;
        else if (a[i][0] == '-')
            die("unknown option '%s' for status", a[i]);
    }
    char *b = cur_branch();
    Man h = {0}, w = {0};
    Chg *c;
    mload(head_commit(), &h);
    scan_all(&w, 0);
    int nc = mdiff(&h, &w, &c);
    if (porcelain) {
        for (int i = 0; i < nc; i++)
            printf("%c %s\n", c[i].c, c[i].p);
        return nc ? 1 : 0;
    }
    if (!quiet) {
        if (b)
            printf("branch: %s\n", b);
        else {
            char *hc = head_commit();
            printf("viewing old version %.8s (detached). Return with: bio sw <branch>\n", hc ? hc : "none");
        }
        if (exists(".bio/MERGE_HEAD"))
            puts("merge in progress: fix the conflicts, then run: bio save");
        if (!nc)
            puts(tr("everything saved"));
        for (int i = 0; i < nc; i++)
            printf("  %c  %s\n", c[i].c, c[i].p);
    }
    return nc ? 1 : 0;
}
char *tmpwrite(const char *d, size_t n) {
    const char *td = getenv("TMPDIR");
    if (!td || !*td)
        td = "/tmp"; /* Termux/Android has no /tmp */
    char *t = fmt("%s/bio_XXXXXX", td);
    int fd = mkstemp(t);
    if (fd < 0)
        die("cannot make temp file in %s (set TMPDIR)", td);
    if (n && write(fd, d, n) != (ssize_t)n)
        die("temp write failed");
    close(fd);
    return t;
}
void fmtdate(long ts, char *out, size_t n) {
    time_t t = ts;
    struct tm tm;
    if (!localtime_r(&t, &tm)) {
        snprintf(out, n, "%s", "(bad date)      ");
        return;
    } /* a damaged timestamp must not crash a listing */
    strftime(out, n, "%Y-%m-%d %H:%M", &tm);
}
/* the first w characters of s (UTF-8 code points, not bytes), padded with spaces to w characters. Never cuts a character in half;
 * a broken byte sequence is shown as '?'. Used to keep columns straight for names in any script (Arabic, Chinese, ...). */
void pad_cp(const char *s, int w, char *out, size_t on) {
    size_t o = 0;
    int cp = 0;
    while (*s && cp < w) {
        unsigned char c = (unsigned char)*s;
        int l = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0, ok = l > 0;
        for (int i = 1; ok && i < l; i++)
            if (((unsigned char)s[i] & 0xC0) != 0x80)
                ok = 0; /* also stops at the end of the string */
        if (!ok) {
            if (o + 2 > on)
                break;
            out[o++] = '?';
            s++;
            cp++;
            continue;
        }
        if (o + l + 1 > on)
            break;
        memcpy(out + o, s, l);
        o += l;
        s += l;
        cp++;
    }
    while (cp < w && o + 1 < on) {
        out[o++] = ' ';
        cp++;
    }
    out[o] = 0;
}
/* color + pager for tty output */
static int use_color(void) {
    return isatty(1) && !getenv("NO_COLOR");
}
static FILE *pager_start(void) {
    if (!isatty(1))
        return stdout;
    const char *p = getenv("BIO_PAGER");
    if (!p || !*p)
        p = "less -R";
    FILE *f = popen(p, "w");
    return f ? f : stdout;
}
static void pager_end(FILE *f) {
    if (f && f != stdout)
        pclose(f);
}
/* bio d            unsaved changes
 * bio d <a>        version a  ->  your files now
 * bio d <a> <b>    version a  ->  version b
 * bio d --stat / bio d <file> */
/* size of a stored version (stored whole, so the file size is the content size); -1 if it is not there */
long long obj_size(const char *id) {
    char op[200];
    obj_path(id, op);
    struct stat s;
    return stat(op, &s) == 0 ? (long long)s.st_size : -1;
}
int cmd_diff(char **av, int ac) {
    int want_stat = 0;
    char **args = av;
    int nac = ac;
    for (int i = 0; i < nac;) {
        if (!strcmp(args[i], "--stat")) {
            want_stat = 1;
            for (int j = i; j + 1 < nac; j++)
                args[j] = args[j + 1];
            nac--;
            continue;
        }
        i++;
    }
    Man h = {0}, w = {0};
    Chg *c;
    char t[65];
    int wv = 0;
    char *only[8];
    int nonly = 0; /* bio d [a] [b] <file>...: names that are not versions limit the diff to those files */
    while (nac > 0 && nonly < 8) {
        char tt[65];
        if (resolve(args[nac - 1], tt))
            break;
        only[nonly++] = rel_to_root(args[nac - 1]);
        nac--;
    }
    if (nac >= 1) {
        if (!resolve(args[0], t))
            die("cannot find '%s'", args[0]);
        mload(t, &h);
    } else
        mload(head_commit(), &h);
    if (nac >= 2) {
        if (!resolve(args[1], t))
            die("cannot find '%s'", args[1]);
        mload(t, &w);
        wv = 1;
    } else
        scan_all(&w, 0);
    int n = mdiff(&h, &w, &c);
    for (int k = 0; k < nonly; k++) {
        struct stat fs0;
        if (!mfind(&h, only[k]) && !mfind(&w, only[k]) && stat(only[k], &fs0))
            die("cannot find '%s' (not a version, not a file)", only[k]);
    }
    if (nonly) {
        int kept = 0;
        for (int i = 0; i < n; i++) {
            int keep = 0;
            for (int k = 0; k < nonly; k++) {
                size_t l = strlen(only[k]);
                if (!strcmp(c[i].p, only[k]) || (!strncmp(c[i].p, only[k], l) && c[i].p[l] == '/'))
                    keep = 1;
            }
            if (keep)
                c[kept++] = c[i];
        }
        n = kept;
    }
    if (!n) {
        puts(tr("no changes"));
        return 0;
    }
    if (want_stat) {
        for (int i = 0; i < n; i++)
            printf(" %c  %s\n", c[i].c, c[i].p);
        printf(" %d file%s changed\n", n, n == 1 ? "" : "s");
        return 0;
    }
    FILE *out = pager_start();
    int col = use_color();
    for (int i = 0; i < n; i++) {
        Ent *e = mfind(&h, c[i].p), *x = mfind(&w, c[i].p);
        if ((e && e->mode == 160000) || (x && x->mode == 160000)) {
            fprintf(out, "submodule %s changed\n", c[i].p);
            continue;
        }
        { /* big files are never loaded into memory or fed to diff: just say so */
            long long so = e ? obj_size(e->h) : 0, sn = 0;
            if (x) {
                if (wv)
                    sn = obj_size(x->h);
                else {
                    struct stat fs;
                    sn = stat(c[i].p, &fs) == 0 ? (long long)fs.st_size : 0;
                }
            }
            if (so > (long long)BIG_FILE || sn > (long long)BIG_FILE) {
                fprintf(out, "big file %s: %s (%lld -> %lld bytes)\n",
                        c[i].c == 'A'   ? "added"
                        : c[i].c == 'D' ? "deleted"
                                        : "changed",
                        c[i].p, so, sn);
                fflush(out);
                continue;
            }
        }
        char *la = fmt("a/%s", c[i].p), *lb = fmt("b/%s", c[i].p), *qa = shq(la), *qb = shq(lb);
        char *old = NULL, *nw = NULL;
        if (e) {
            size_t l;
            char *d = get(e->h, &l);
            old = tmpwrite(d, l);
        }
        char *q = NULL;
        if (wv) {
            if (x) {
                size_t l;
                char *d = get(x->h, &l);
                nw = tmpwrite(d, l);
            }
            q = nw ? shq(nw) : xs("/dev/null");
        } else
            q = shq(c[i].p);
        char *qo = old ? shq(old) : xs("/dev/null");
        char *diffcmd = NULL;
        if (c[i].c == 'A')
            diffcmd = fmt("diff -u --label /dev/null --label %s -- /dev/null %s", qb, q);
        else if (c[i].c == 'D')
            diffcmd = fmt("diff -u --label %s --label /dev/null -- %s /dev/null", qa, qo);
        else
            diffcmd = fmt("diff -u --label %s --label %s -- %s %s", qa, qb, qo, q);
        FILE *dp = popen(diffcmd, "r");
        if (dp) {
            char line[4096];
            while (fgets(line, sizeof line, dp)) {
                if (col) {
                    if (line[0] == '+')
                        fprintf(out, "\033[32m%s\033[0m", line);
                    else if (line[0] == '-')
                        fprintf(out, "\033[31m%s\033[0m", line);
                    else if (line[0] == '@')
                        fprintf(out, "\033[36m%s\033[0m", line);
                    else
                        fputs(line, out);
                } else
                    fputs(line, out);
            }
            pclose(dp);
        }
        free(diffcmd);
        if (old)
            unlink(old);
        if (nw)
            unlink(nw);
    }
    pager_end(out);
    return 0;
}
/* a path typed by the user (relative to the folder they are in) -> relative to the bio folder */
char *rel_to_root(const char *p) {
    if (p[0] == '/') {
        size_t rl = strlen(root);
        if (!strncmp(p, root, rl) && p[rl] == '/')
            return xs(p + rl + 1);
        return xs(p);
    }
    while (!strncmp(p, "./", 2))
        p += 2;
    size_t rl = strlen(root), ol = strlen(origcwd);
    if (ol > rl && !strncmp(origcwd, root, rl) && origcwd[rl] == '/')
        return fmt("%s/%s", origcwd + rl + 1, p);
    return xs(p);
}
int cmd_show(char **a, int n) {
    int patch = 0;
    for (int i = 0; i < n;) {
        if (!strcmp(a[i], "-p") || !strcmp(a[i], "--patch")) {
            patch = 1;
            for (int j = i; j + 1 < n; j++)
                a[j] = a[j + 1];
            n--;
        } else
            i++;
    }
    char t[65];
    if (n) {
        if (!resolve(a[0], t))
            die("cannot find '%s'", a[0]);
    } else {
        char *hc = head_commit();
        if (!hc)
            die("nothing saved yet");
        strcpy(t, hc);
    }
    Cm c;
    rcm(t, &c);
    char d[40];
    fmtdate(c.ts, d, sizeof d);
    char au[200];
    snprintf(au, sizeof au, "%s", c.author ? c.author : "");
    {
        char *gt = strrchr(au, '>');
        if (gt)
            gt[1] = 0;
    }
    printf("version %s\nby      %s\ndate    %s\n\n    %s\n\n", t, au, d, c.msg ? c.msg : "");
    Man cur = {0}, par = {0};
    Chg *ch;
    mload(t, &cur);
    if (c.np)
        mload(c.par[0], &par);
    int k = mdiff(&par, &cur, &ch);
    for (int i = 0; i < k; i++)
        printf("  %c  %s\n", ch[i].c, ch[i].p);
    printf("%d file%s changed\n", k, k == 1 ? "" : "s");
    if (patch && k) {
        char *av2[3] = {t, c.np ? c.par[0] : NULL, NULL};
        /* show patch of this version vs its first parent (or empty) */
        if (c.np) {
            char *args[2] = {c.par[0], t};
            cmd_diff(args, 2);
        } else {
            char *args[1] = {t};
            cmd_diff(args, 1);
        }
        (void)av2;
    }
    return 0;
}
/* keep everything that is not saved yet on the undo stack (so a command that overwrites files can be taken back) */
void backup_unsaved(void) {
    Man h = {0}, w = {0};
    Chg *c;
    char *hc = head_commit();
    mload(hc, &h);
    scan_all(&w, 1);
    if (mdiff(&h, &w, &c)) {
        Buf tb = {0};
        mser(&w, &tb);
        char bt[65], bk[65];
        put(tb.d, tb.n, bt);
        char *par[1] = {hc};
        mkcommit(bt, par, hc ? 1 : 0, "backup before restore", bk);
        undo_push(bk);
        printf("your unsaved work is backed up as %.8s (get a file back with: bio restore %.8s <file>)\n", bk,
               bk);
    }
}
int cmd_restore(char **a, int n) {
    if (n < 2)
        die("usage: bio restore <version> <file>...   (get files back from an older version)");
    char t[65];
    if (!resolve(a[0], t))
        die("cannot find '%s'", a[0]);
    Man m = {0};
    mload(t, &m);
    int bad = 0;
    backup_unsaved(); /* restore overwrites files: first keep everything that is not saved yet, like bio undo does */
    for (int i = 1; i < n; i++) {
        char *p = rel_to_root(a[i]);
        size_t l = strlen(p);
        while (l > 1 && p[l - 1] == '/')
            p[--l] = 0;
        int hit = 0;
        if (!safe_rel(p)) {
            fprintf(stderr, "bio: not touching '%s'\n", a[i]);
            bad = 1;
            continue;
        }
        for (int k = 0; k < m.n; k++)
            if (!strcmp(m.e[k].path, p) || (!strncmp(m.e[k].path, p, l) && m.e[k].path[l] == '/')) {
                write_ent(&m.e[k]);
                hit = 1;
                printf("restored %s\n", m.e[k].path);
            }
        if (!hit) {
            fprintf(stderr, "bio: '%s' is not in version %.8s\n", a[i], t);
            bad = 1;
        }
    }
    if (!bad)
        puts("(these are now unsaved changes: bio save keeps them, bio undo drops them)");
    return bad;
}
/* bio tidy: delete saved data that no branch, undo step or merge needs any more (and is older than 14 days) */
/* bio reflog [n|all]: every move of a branch or of HEAD, newest first */
int cmd_reflog(char **a, int n) {
    long lim = 30;
    if (n && !strcmp(a[0], "all"))
        lim = -1;
    else if (n && atol(a[0]) > 0)
        lim = atol(a[0]);
    char *d = rd(".bio/reflog", NULL);
    if (!d || !*d) {
        puts(tr("nothing logged yet"));
        return 0;
    }
    long cnt = 0;
    char **ls = NULL;
    size_t nl = 0;
    for (char *l = d; *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        if (*l) {
            ls = realloc(ls, (nl + 1) * sizeof *ls);
            if (!ls)
                die("out of memory");
            ls[nl++] = l;
        }
        if (!e)
            break;
        l = e + 1;
    }
    for (size_t i = nl; i-- > 0 && (lim < 0 || cnt < lim); cnt++) {
        char *l = xs(ls[i]), *f[5] = {0};
        int k = 0;
        char *sv;
        for (char *t = strtok_r(l, " ", &sv); t && k < 5; t = strtok_r(NULL, " ", &sv))
            f[k++] = t;
        if (k < 5) {
            free(l);
            continue;
        }
        time_t tt = (time_t)atol(f[0]);
        struct tm *tm = localtime(&tt);
        char ts[32] = "?";
        if (tm)
            strftime(ts, sizeof ts, "%Y-%m-%d %H:%M", tm);
        printf("%s  %-10s %-12s %.8s -> %.8s\n", ts, f[1], f[2], f[3], f[4]);
        free(l);
    }
    free(ls);
    return 0;
}
int cmd_tidy(char **a, int n) {
    int yes = n && (!strcmp(a[0], "-y") || !strcmp(a[0], "--yes"));
    {
        long st = clean_stale(yes);
        if (st)
            printf(yes ? "removed %ld stale temporary file%s\n"
                       : "%ld stale temporary file%s can be removed (bio tidy -y)\n",
                   st, st == 1 ? "" : "s");
    }
    Set roots = {0}, commits = {0}, keep = {0};
    load_refs();
    for (int i = 0; i < nrefs; i++)
        sadd(&roots, refs[i].h);
    char *hc = head_commit();
    if (hc)
        sadd(&roots, hc);
    static const char *one[] = {".bio/MERGE_HEAD", ".bio/LAST_SAVE", NULL};
    for (int i = 0; one[i]; i++) {
        char *r = readline(one[i]);
        if (r && is_id(r))
            sadd(&roots, r);
    }
    {
        char *rl = rd(".bio/reflog", NULL), *sv;
        time_t lim = time(NULL) - 90 * 86400; /* the reflog keeps old versions alive for 90 days */
        if (rl)
            for (char *l = strtok_r(rl, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
                char *f[5] = {0}, *sv2;
                int k = 0;
                for (char *t = strtok_r(l, " ", &sv2); t && k < 5; t = strtok_r(NULL, " ", &sv2))
                    f[k++] = t;
                if (k == 5 && (time_t)atol(f[0]) >= lim) {
                    if (is_id(f[3]))
                        sadd(&roots, f[3]);
                    if (is_id(f[4]))
                        sadd(&roots, f[4]);
                }
            }
    }
    {
        char *u = rd(".bio/UNDO", NULL), *sv;
        if (u)
            for (char *l = strtok_r(u, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv))
                if (is_id(l))
                    sadd(&roots, l);
    }
    for (int i = 0; i < roots.c; i++)
        if (roots.used[i]) {
            char p[200];
            obj_path(roots.k[i], p);
            if (exists(p))
                ancestors(roots.k[i], &commits);
        }
    for (int i = 0; i < commits.c; i++)
        if (commits.used[i]) {
            Cm c;
            rcm(commits.k[i], &c);
            sadd(&keep, commits.k[i]);
            if (!sadd(&keep, c.tree))
                continue; /* tree already visited: skip reloading its manifest */
            Man m = {0};
            mload_tree(c.tree, &m);
            for (int k = 0; k < m.n; k++)
                sadd(&keep, m.e[k].h);
            mfree(&m);
        }
    DIR *D = opendir(".bio/obj");
    if (!D)
        die("no objects folder");
    long drop = 0, young = 0, kept = 0;
    double bytes = 0;
    time_t now = time(NULL);
    struct dirent *e;
    while ((e = readdir(D))) {
        if (strlen(e->d_name) != 2 || e->d_name[0] == '.')
            continue;
        char *dp = fmt(".bio/obj/%s", e->d_name);
        DIR *E = opendir(dp);
        if (!E) {
            free(dp);
            continue;
        }
        struct dirent *f;
        while ((f = readdir(E))) {
            if (f->d_name[0] == '.')
                continue;
            char full[512]; /* two d_name parts */
            snprintf(full, sizeof full, "%s%s", e->d_name, f->d_name);
            if (strlen(full) != 64 || shas(&keep, full)) {
                kept++;
                continue;
            }
            char *fp = fmt("%s/%s", dp, f->d_name);
            struct stat st;
            if (stat(fp, &st) != 0) {
                free(fp);
                continue;
            }
            if (now - st.st_mtime < 14 * 86400) {
                young++;
                free(fp);
                continue;
            }
            drop++;
            bytes += (double)st.st_size;
            if (yes) {
                char *mp = fmt(".bio/map/b2g/%s", full), *g = readline(mp);
                if (g && strlen(g) == 40) {
                    char *gp = fmt(".bio/map/g2b/%s", g);
                    unlink(gp);
                    free(gp);
                }
                unlink(mp);
                free(mp);
                unlink(fp);
            }
            free(fp);
        }
        closedir(E);
        if (yes)
            rmdir(dp);
        free(dp);
    }
    closedir(D);
    if (yes)
        printf("removed %ld unused object%s, freed %.1f MB (%ld still needed, %ld too recent to remove)\n",
               drop, drop == 1 ? "" : "s", bytes / 1048576.0, kept, young);
    else
        printf("%ld unused object%s (%.1f MB) could be removed; %ld are needed, %ld are too recent.\n%s",
               drop, drop == 1 ? "" : "s", bytes / 1048576.0, kept, young,
               drop ? "Remove them with:  bio tidy -y\n" : "");
    return 0;
}
