#include "../bio.h"

static void lock_release(void);
static void lock_signal(int sg);
static void lock_reap(long deadpid);
static char *auto_msg(Chg *c, int n);

/* ================= commands ================= */
/* one bio command at a time per folder.
 * Preferred: flock() on .bio/LOCK. The system drops the lock when the process dies, so there is never a stale lock to clean up.
 * Fallback (no flock, or a file system that refuses it): .bio/LOCK holds the pid of the running command. */
static char lockpath[PATH_MAX + 16];
static int lock_mine;
/* 1: flock held, 2: pid file held */
static void lock_release(void) {
    if (lock_mine == 2)
        unlink(lockpath);
    lock_mine = 0;
}
static void lock_signal(int sg) {
    if (lock_mine == 2)
        unlink(lockpath);
    _exit(128 + sg);
}
#ifdef BIO_HAVE_FLOCK
/* 1 = taken, 0 = still busy after about 10 s, -1 = flock cannot be used here */
static int lock_try_flock(void) {
    int fd = open(lockpath, O_CREAT | O_RDWR, 0644);
    if (fd < 0)
        return -1;
    int fl = fcntl(fd, F_GETFD);
    if (fl >= 0)
        fcntl(fd, F_SETFD, fl | FD_CLOEXEC); /* hooks and plugins must not keep the lock alive */
    for (int tries = 0; tries < 100; tries++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            char b[32];
            int l = snprintf(b, sizeof b, "%ld\n",
                             (long)getpid()); /* only informational: the lock is the flock */
            if (ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, b, l) < 0) {
            }
            lock_mine = 1;
            return 1; /* fd stays open until the process ends */
        }
        if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
            close(fd);
            return -1;
        }
        usleep(100000);
    }
    close(fd);
    return 0;
}
#endif
/* remove a lock whose owner is gone. Two commands that both see the same dead owner must not both delete and re-create:
 * only the one holding the short-lived .reap guard may unlink, and only if the file still names that same dead pid. */
static void lock_reap(long deadpid) {
    char *g = fmt("%s.reap", lockpath);
    struct stat st;
    int fd = open(g, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        if (!stat(g, &st) && time(NULL) - st.st_mtime > 5)
            unlink(g);
        free(g);
        return;
    } /* busy, or left by a crash: retry */
    close(fd);
    char *o = readline(lockpath);
    if (o && atol(o) == deadpid && kill((pid_t)deadpid, 0) != 0 && errno == ESRCH)
        unlink(lockpath);
    unlink(g);
    free(g);
}
void lock_take(void) {
    if (getenv("BIO_LOCKED"))
        return; /* a git hook or plugin started by bio itself */
    snprintf(lockpath, sizeof lockpath, "%s/.bio/LOCK", root);
    int got = 0;
#ifdef BIO_HAVE_FLOCK
    int f = lock_try_flock();
    if (f == 0)
        die("another bio command is running in this folder (wait for it to finish)");
    got = f > 0;
#endif
    for (int tries = 0; !got && tries < 100; tries++) {
        int fd = open(lockpath, O_CREAT | O_EXCL | O_WRONLY, 0644);
        if (fd >= 0) {
            char b[32];
            int l = snprintf(b, sizeof b, "%ld\n", (long)getpid());
            if (write(fd, b, l) < 0) {
            }
            close(fd);
            lock_mine = 2;
            got = 1;
            break;
        }
        char *o = readline(lockpath);
        long pid = o ? atol(o) : 0;
        if (pid > 0 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) {
            lock_reap(pid);
            continue;
        } /* the owner is gone */
        if (!o && !exists(lockpath))
            continue;
        usleep(100000);
    }
    if (!got)
        die("another bio command is running in this folder (if not, delete .bio/LOCK)");
    atexit(lock_release);
    setenv("BIO_LOCKED", "1", 1);
    signal(SIGINT, lock_signal);
    signal(SIGTERM, lock_signal);
    signal(SIGHUP, lock_signal);
}
void require_repo(void) {
    char d[PATH_MAX];
    if (!getcwd(d, sizeof d))
        die("cannot read current folder");
    for (;;) {
        char *p = fmt("%s/.bio", d);
        int ok = isdir(p);
        free(p);
        if (ok) {
            struct stat bst;
            char *bp2 = fmt("%s/.bio", d);
            if (stat(bp2, &bst) == 0 && bst.st_uid != geteuid())
                die("refusing to use %s: it belongs to another user", bp2);
            free(bp2);
            strcpy(root, d);
            if (chdir(root))
                die("cannot enter %s", root);
            return;
        }
        char *s = strrchr(d, '/');
        if (!s || (s == d && d[1] == 0))
            break;
        if (s == d)
            d[1] = 0;
        else
            *s = 0;
    }
    die("not a bio folder here. Start one with:  bio make");
}
void make_dirs(void) {
    mkdir(".bio", 0700);
    mkdir(".bio/obj", 0777);
    mkdir(".bio/refs", 0777);
    mkdir(".bio/map", 0777);
    mkdir(".bio/map/b2g", 0777);
    mkdir(".bio/map/g2b", 0777);
    wrs(".bio/HEAD", "ref: main\n");
}
int cmd_make(void) {
    if (isdir(".bio")) {
        puts(tr("already a bio folder"));
        return 0;
    }
    make_dirs();
    if (!getcwd(root, sizeof root))
        die("cannot read current folder");
    load_ignore();
    sync_import();
    if (head_commit()) {
        printf("bio folder created (history imported from git)\n");
    } else
        puts("bio folder created. Next:  bio save \"first version\"");
    return 0;
}
static char *auto_msg(Chg *c, int n) {
    Buf b = {0};
    bs(&b, "update ");
    if (n <= 3) {
        for (int i = 0; i < n; i++) {
            if (i)
                bs(&b, ", ");
            const char *s = strrchr(c[i].p, '/');
            bs(&b, s ? s + 1 : c[i].p);
        }
    } else
        bf(&b, "%d files", n);
    return b.d;
}
int save_impl(const char *msg, int quiet) {
    Man w = {0}, h = {0};
    scan_all(&w, 1);
    char *hc = head_commit();
    mload(hc, &h);
    char *mh = readline(".bio/MERGE_HEAD"), *gm = NULL;
    if (!mh && isdir(".git") && have_git() && exists(".git/MERGE_HEAD")) {
        char *sha = readline(".git/MERGE_HEAD"), b[65];
        if (sha && import_rev(sha) && map_get("g2b", sha, b))
            gm = xs(b);
        unlink(".git/MERGE_HEAD");
        unlink(".git/MERGE_MSG");
        unlink(".git/MERGE_MODE");
    }
    Chg *c;
    int nc = mdiff(&h, &w, &c);
    if (!nc && !mh && !gm) {
        if (!quiet)
            puts(tr("nothing to save: everything is already saved"));
        return 0;
    }
    char *m = (msg && *msg) ? xs(msg) : mh ? xs("finish merge") : gm ? xs("merge") : auto_msg(c, nc);
    if (explicit_save || guard_mode) {
        if (!lfs_ok(c, nc)) {
            save_rc = 1;
            save_blocked = 1;
            return 0;
        }
        if (!opt_force && !secrets_ok(&w, c, nc)) {
            save_rc = 1;
            save_blocked = 1;
            return 0;
        }
        /* B7: refuse unresolved conflict markers while a merge is in progress */
        if (!opt_force && (mh || gm)) {
            int bad = 0;
            Buf rep = {0};
            for (int i = 0; i < nc; i++) {
                if (c[i].c == 'D')
                    continue;
                Ent *e = mfind(&w, c[i].p);
                if (!e || e->mode == 160000 || e->mode == 120000)
                    continue;
                size_t ln;
                char *d = get(e->h, &ln);
                if (d && !memchr(d, 0, ln < 4096 ? ln : 4096) &&
                    (strstr(d, "<<<<<<<") || strstr(d, ">>>>>>>") || strstr(d, "======="))) {
                    bf(&rep, "  %s\n", c[i].p);
                    bad++;
                }
                free(d);
            }
            if (bad) {
                fprintf(stderr, "bio: not saved - unresolved conflict markers in %d file%s:\n%s", bad,
                        bad == 1 ? "" : "s", rep.d);
                fprintf(stderr, "Fix them, or force with: bio save -f\n");
                free(rep.d);
                save_rc = 1;
                save_blocked = 1;
                return 0;
            }
            free(rep.d);
        }
        if (!opt_noplug && !plug_hooks(0, NULL, m)) {
            save_rc = 1;
            save_blocked = 1;
            return 0;
        }
    }
    if (explicit_save) {
        if (!opt_nohook && isdir(".git") && have_git()) {
            run("git add -A >/dev/null 2>&1");
            int hrc = run_hook("pre-commit", NULL);
            if (hrc) {
                run("git reset -q >/dev/null 2>&1");
                fprintf(stderr, "bio: not saved - the pre-commit hook failed (skip it with: bio save -n)\n");
                save_rc = 1;
                return 0;
            }
            char *mf = fmt("%s\n", m);
            wrs(".git/COMMIT_EDITMSG", mf);
            hrc = run_hook("commit-msg", ".git/COMMIT_EDITMSG");
            if (hrc) {
                run("git reset -q >/dev/null 2>&1");
                fprintf(stderr, "bio: not saved - the commit-msg hook rejected the message\n");
                save_rc = 1;
                return 0;
            }
            char *nm = readline(".git/COMMIT_EDITMSG");
            if (nm && *nm)
                m = nm;
        }
        /* hooks (formatters, plugins) may have changed files: look again, so the commit holds what is on disk now */
        {
            Man w2 = {0};
            scan_all(&w2, 1);
            Chg *c2;
            int d = mdiff(&w, &w2, &c2);
            if (d) {
                w = w2;
                nc = mdiff(&h, &w, &c);
                if (!opt_force && !secrets_ok(&w, c2, d)) {
                    save_rc = 1;
                    save_blocked = 1;
                    return 0;
                }
                if (!nc && !mh && !gm) {
                    if (!quiet)
                        puts(tr("nothing to save: everything is already saved"));
                    return 0;
                }
            }
        }
    }
    Buf tb = {0};
    mser(&w, &tb);
    char t[65];
    put(tb.d, tb.n, t);
    char *par[2];
    int np = 0;
    if (hc)
        par[np++] = hc;
    if (mh)
        par[np++] = mh;
    if (gm)
        par[np++] = gm;
    char out[65];
    mkcommit(t, par, np, m, out);
    if (explicit_save) {
        char *s2 = fmt("%s\n", out);
        wrs(".bio/LAST_SAVE", s2);
    }
    char *br = cur_branch();
    advance(out);
    unlink(".bio/MERGE_HEAD");
    if (!quiet) {
        printf("saved %.8s on %s: %s (%d file%s changed)\n", out, br ? br : "(detached)", m, nc,
               nc == 1 ? "" : "s");
        if (!br)
            puts("note: you are not on a branch. Keep this with:  bio br <name>");
    }
    return 1;
}
/* the automatic save before push, pull, sw, merge and back: same secrets/LFS/plugin checks as bio save.
 * If the check refuses, the command stops here and nothing is pushed, switched or merged. */
void autosave(const char *msg) {
    guard_mode = 1;
    save_blocked = 0;
    int r = save_impl(msg, 1);
    guard_mode = 0;
    if (save_blocked)
        die("stopped: your unsaved changes were not checked clean. Fix them, or override with -f (push/pull: --force-save)");
    if (r)
        puts("(unsaved changes were saved first)");
}
