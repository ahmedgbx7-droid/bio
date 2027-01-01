#include "../bio.h"

static char *first_remote(void);
static int ends(const char *s, const char *e);

/* ---- remotes ---- */
static char *first_remote(void) {
    char *r = cap(NULL, "git remote 2>/dev/null");
    char *nl = strchr(r, '\n');
    if (nl)
        *nl = 0;
    return *r ? r : NULL;
}
int cmd_link(char **a, int n) {
    if (!n)
        die("usage: bio link <server-url>");
    if (a[0][0] == '-')
        die("bad address '%s'", a[0]);
    if (!have_git())
        die("git is needed to talk to servers");
    sync_export();
    char *u = shq(a[0]);
    if (run("git remote get-url origin >/dev/null 2>&1") == 0)
        run("git remote set-url origin %s", u);
    else
        run("git remote add origin %s", u);
    printf("linked to %s\nNow: bio push\n", a[0]);
    return 0;
}
int cmd_push(char **a, int n) {
    take_force(&a, &n, 0);
    if (!have_git())
        die("git is needed to talk to servers");
    autosave("autosave before push");
    sync_export();
    char *rem = first_remote();
    if (!rem)
        die("no server linked yet. Use:  bio link <url>");
    char *br = cur_branch();
    if (!br)
        die("you are not on a branch");
    Buf cmd = {0};
    if (n) {
        bs(&cmd, "git push");
        for (int i = 0; i < n; i++) {
            char *q = shq(a[i]);
            bf(&cmd, " %s", q);
        }
    } else if (run("git rev-parse --abbrev-ref --symbolic-full-name @{u} >/dev/null 2>&1") == 0)
        bs(&cmd, "git push");
    else {
        char *r = shq(rem), *b = shq(br);
        bf(&cmd, "git push -u %s %s", r, b);
    }
    return run("%s", cmd.d);
}
int cmd_pull(char **a, int n) {
    take_force(&a, &n, 0);
    if (!have_git())
        die("git is needed to talk to servers");
    autosave("autosave before pull");
    sync_export();
    Buf cmd = {0};
    bs(&cmd, "git pull --no-rebase --no-edit");
    for (int i = 0; i < n; i++) {
        char *q = shq(a[i]);
        bf(&cmd, " %s", q);
    }
    int rc = run("%s", cmd.d);
    sync_import();
    if (rc)
        puts("if git reported conflicts: fix the files, then run  bio save");
    return rc;
}
/* ---- clone ---- */
static int ends(const char *s, const char *e) {
    size_t a = strlen(s), b = strlen(e);
    return a >= b && !strcasecmp(s + a - b, e);
}
int cmd_clone(char **a, int n) {
    if (!n)
        die("usage: bio clone <git url | .zip/.tar.gz url | video url | folder> [name]");
    const char *url = a[0];
    char *dest;
    if (url[0] == '-')
        die("bad address '%s'", url);
    if (n > 1 && a[1][0] == '-')
        die("bad folder name '%s'", a[1]);
    if (n > 1)
        dest = xs(a[1]);
    else {
        char *u = xs(url);
        size_t l = strlen(u);
        while (l > 1 && u[l - 1] == '/')
            u[--l] = 0;
        char *s = strrchr(u, '/');
        if (!s)
            s = strrchr(u, ':');
        char *b = s ? s + 1 : u;
        b = xs(b);
        char *q = strchr(b, '?');
        if (q)
            *q = 0;
        const char *sx[] = {".git", ".zip", ".tar.gz", ".tgz"};
        for (int i = 0; i < 4; i++)
            if (ends(b, sx[i]))
                b[strlen(b) - strlen(sx[i])] = 0;
        dest = *b ? b : xs("bio-clone");
    }
    if (exists(dest))
        die("'%s' already exists", dest);
    int video = strstr(url, "youtube.com") || strstr(url, "youtu.be") || strstr(url, "vimeo.com") ||
                strstr(url, "tiktok.com") || strstr(url, "twitter.com") || strstr(url, "x.com/") ||
                ends(url, ".mp4") || ends(url, ".mkv") || ends(url, ".webm") || ends(url, ".mov");
    int web = !strncmp(url, "http://", 7) || !strncmp(url, "https://", 8);
    char *uq = shq(url), *dq = shq(dest);
    int rc = 0, gitclone = 0, archive = 0, folder = 0;
    if (video) {
        const char *tool = run("command -v yt-dlp >/dev/null 2>&1") == 0       ? "yt-dlp"
                           : run("command -v youtube-dl >/dev/null 2>&1") == 0 ? "youtube-dl"
                                                                               : NULL;
        if (!tool)
            die("video download needs yt-dlp:  pip install yt-dlp");
        mkdir(dest, 0777);
        char *tpl = fmt("%s/%%(title)s.%%(ext)s", dest), *tq = shq(tpl);
        rc = run("%s -o %s -- %s", tool, tq, uq);
    } else if (ends(url, ".zip") || ends(url, ".tar.gz") || ends(url, ".tgz")) {
        char *tmp = tmpwrite("", 0), *tq = shq(tmp);
        int zip = ends(url, ".zip");
        archive = 1;
        if (web)
            rc = run(
                "curl -fL --proto '=http,https' --proto-redir '=http,https' --progress-bar -o %s -- %s || wget -O %s -- %s",
                tq, uq, tq, uq);
        else
            rc = run("cp -- %s %s", uq, tq);
        /* an archive is untrusted: refuse links and paths that leave the folder (a .git/.bio it carries is dropped below: a .git/config can run programs) */
        if (!rc) {
            int bad_path = zip ? run("unzip -Z1 %s | grep -Eq '(^/|(^|/)\\.\\.(/|$))'", tq) == 0
                               : run("tar tzf %s | grep -Eq '(^/|(^|/)\\.\\.(/|$))'", tq) == 0;
            if (bad_path) {
                unlink(tmp);
                die("the archive has paths that leave its folder; not extracting it");
            }
            int has_link = zip ? run("unzip -Z %s | grep -q '^l'", tq) == 0
                               : run("tar tvzf %s | grep -q '^[lh]'", tq) == 0;
            if (has_link) {
                unlink(tmp);
                die("the archive contains links; extract it by hand if you trust it");
            }
        }
        if (!rc) {
            mkdir(dest, 0777);
            rc = zip ? run("unzip -q -o %s -d %s", tq, dq)
                     : run("tar xzf %s -C %s --no-same-owner --no-same-permissions", tq, dq);
        }
        unlink(tmp);
    } else if (isdir(url) && !isdir(fmt("%s/.git", url)) &&
               !(exists(fmt("%s/HEAD", url)) && isdir(fmt("%s/objects", url)))) {
        rc = run("cp -a -- %s %s", uq, dq);
        folder = 1;
    } else {
        if (!have_git())
            die("git is needed to clone git repositories");
        rc = run("GIT_ALLOW_PROTOCOL=file:git:http:https:ssh git clone -- %s %s", uq, dq);
        gitclone = 1;
    }
    if (rc)
        die("download failed");
    if (chdir(dest))
        die("cannot enter %s", dest);
    /* a git repository can ship a ".bio" folder (secrets-allow, nosync ...): that is never ours, so it goes before bio makes its own */
    if ((gitclone || archive) && exists(".bio")) {
        fprintf(stderr, "bio: the download contains a .bio folder; ignoring it\n");
        run("rm -rf .bio");
    }
    if (archive && exists(".git")) {
        fprintf(stderr,
                "bio: the archive contains a .git folder; ignoring it (use git clone to get the history)\n");
        run("rm -rf .git");
    }
    if (folder) {
        struct stat ls;
        if (lstat(".bio", &ls) == 0 && S_ISLNK(ls.st_mode))
            run("rm -f .bio");
        if (isdir(".bio"))
            run("rm -rf .bio/secrets-allow .bio/nosync .bio/LOCK .bio/cache .bio/gitHEAD");
    }
    if (!isdir(".bio")) {
        make_dirs();
    }
    if (!getcwd(root, sizeof root))
        die("cannot read folder");
    load_ignore();
    sync_import();
    if (!head_commit())
        save_impl(fmt("first snapshot of %s", url), 1);
    sync_export();
    char *h = head_commit();
    printf("cloned into %s (%.8s)\n", dest, h ? h : "-");
    return 0;
}
int cmd_sync(char **a, int n) {
    if (n && !strcmp(a[0], "off")) {
        wrs(".bio/nosync", "1\n");
        puts(tr("git mirror off"));
        return 0;
    }
    if (n && !strcmp(a[0], "on")) {
        unlink(".bio/nosync");
        sync_import();
        sync_export();
        puts(tr("git mirror on"));
        return 0;
    }
    int pb = n && !strcmp(a[0], "--prefer-bio"), pg = n && !strcmp(a[0], "--prefer-git");
    if (n && !pb && !pg)
        die("usage: bio sync [on|off|--prefer-bio [branch]|--prefer-git [branch]]");
    sync_import();
    if (pb || pg) {
        char *d = rd(".bio/diverged", NULL);
        int done = 0;
        for (char *l = d ? xs(d) : NULL, *sv = NULL, *ln = l ? strtok_r(l, "\n", &sv) : NULL; ln;
             ln = strtok_r(NULL, "\n", &sv)) {
            char *sp = strchr(ln, ' ');
            if (!sp)
                continue;
            *sp = 0;
            const char *name = ln, *rest = sp + 1;
            if (n > 1 && strcmp(a[1], name))
                continue;
            const char *theirs = strrchr(rest, ' ');
            theirs = theirs ? theirs + 1 : rest;
            if (!valid_name(name))
                continue;
            if (pg && is_id(theirs)) {
                ref_set(name, theirs);
                char *q = shq(name), *o = cap(NULL, "git rev-parse -q --verify refs/heads/%s 2>/dev/null", q);
                trim(o);
                if (is_sha1(o))
                    synced_set(name, theirs, o);
                free(o);
                free(q);
            }
            div_clear(name);
            done++;
            printf("%s: kept %s's version\n", name, pb ? "bio" : "git");
        }
        if (!done)
            puts(tr("nothing to settle"));
        nskips = 0;
    }
    sync_export();
    puts(exists(".bio/nosync") ? "git mirror is off (bio sync on)" : "bio and .git are in sync");
    return 0;
}
int cmd_archive(char **a, int n) {
    if (!n)
        die("usage: bio archive <id> [out.zip|out.tar.gz]");
    char t[65];
    if (!resolve(a[0], t))
        die("cannot find '%s'", a[0]);
    const char *out = n > 1 ? a[1] : "archive.tar.gz";
    Man m = {0};
    mload(t, &m);
    const char *td = getenv("TMPDIR");
    if (!td || !*td)
        td = "/tmp";
    char *dir = fmt("%s/bio-arch-%ld", td, (long)getpid());
    run("mkdir -p %s", dir);
    for (int i = 0; i < m.n; i++) {
        if (m.e[i].mode == 160000)
            continue;
        char *dest = fmt("%s/%s", dir, m.e[i].path);
        mkpar(dest);
        size_t ln;
        char *d = get(m.e[i].h, &ln);
        if (m.e[i].mode == 120000) {
            if (symlink(d, dest) != 0)
                die("cannot create link %s", dest);
        } else
            wr(dest, d, ln, wt_mode(m.e[i].mode));
        free(d);
        free(dest);
    }
    int rc;
    if (strstr(out, ".zip"))
        rc = run("cd %s && zip -qr %s .", dir, out[0] == '/' ? out : fmt("%s/%s", origcwd, out));
    else
        rc = run("cd %s && tar czf %s .", dir, out[0] == '/' ? out : fmt("%s/%s", origcwd, out));
    run("rm -rf %s", dir);
    if (rc)
        die("archive failed");
    printf("wrote %s from %.8s (%d files)\n", out, t, m.n);
    mfree(&m);
    return 0;
}
/* bio checkpoints                 list (1 = newest)
 * bio checkpoints <n>             the files in checkpoint n
 * bio checkpoints <n> <file>...   get files back from checkpoint n (your unsaved work is backed up first) */
int cmd_checkpoints(char **a, int n) {
    DIR *D = opendir(".bio/checkpoints");
    if (!D) {
        puts(tr("no checkpoints"));
        return 0;
    }
    struct dirent *e;
    char **names = NULL;
    int nn = 0;
    while ((e = readdir(D)))
        if (e->d_name[0] != '.' && strlen(e->d_name) > 65 && strchr(e->d_name, '-')) {
            names = xr(names, (nn + 1) * sizeof(char *));
            names[nn++] = xs(e->d_name);
        }
    closedir(D);
    if (!nn) {
        puts(tr("no checkpoints"));
        return 0;
    }
    qsort(names, nn, sizeof(char *),
          (int (*)(const void *, const void *))strcmp); /* oldest first: names start with the time */
    if (!n) {
        for (int i = nn - 1; i >= 0; i--) {
            time_t t = (time_t)atol(names[i]);
            char ds[32];
            fmtdate(t, ds, sizeof ds);
            printf("%d  %s  %.8s\n", nn - i, ds, strchr(names[i], '-') + 1);
        }
        return 0;
    }
    int k = atoi(a[0]);
    if (k < 1 || k > nn)
        die("no checkpoint %s (see: bio checkpoints)", a[0]);
    const char *th = strchr(names[nn - k], '-') + 1;
    Man m = {0};
    mload_tree(th, &m);
    if (n == 1) {
        for (int i = 0; i < m.n; i++)
            puts(m.e[i].path);
        return 0;
    }
    backup_unsaved();
    int bad = 0;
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
        for (int j = 0; j < m.n; j++)
            if (!strcmp(m.e[j].path, p) || (!strncmp(m.e[j].path, p, l) && m.e[j].path[l] == '/')) {
                write_ent(&m.e[j]);
                hit = 1;
                printf("restored %s\n", m.e[j].path);
            }
        if (!hit) {
            fprintf(stderr, "bio: '%s' is not in checkpoint %d\n", a[i], k);
            bad = 1;
        }
    }
    return bad ? 1 : 0;
}
int cmd_watch(char **a, int n) {
    int sec = 300;
    if (n) {
        sec = atoi(a[0]);
        if (sec <= 0 || a[0][strspn(a[0], "0123456789")])
            die("usage: bio watch [seconds]");
    }
    mkdir(".bio/checkpoints", 0700);
    printf("watching every %d s (Ctrl-C to stop). checkpoints in .bio/checkpoints/\n", sec);
    for (;;) {
        sleep((unsigned)sec);
        Man w = {0};
        scan_all(&w, 1);
        if (!w.n)
            continue;
        Buf tb = {0};
        mser(&w, &tb);
        char th[65];
        put(tb.d, tb.n, th);
        static char lastth[65];
        if (!lastth[0]) { /* newest checkpoint already on disk */
            DIR *LD = opendir(".bio/checkpoints");
            long best = 0;
            if (LD) {
                struct dirent *le;
                while ((le = readdir(LD))) {
                    long ts = atol(le->d_name);
                    char *dash = strchr(le->d_name, '-');
                    if (ts > best && dash && strlen(dash + 1) == 64) {
                        best = ts;
                        strcpy(lastth, dash + 1);
                    }
                }
                closedir(LD);
            }
        }
        if (!strcmp(lastth, th)) {
            mfree(&w);
            free(tb.d);
            continue;
        } /* nothing changed since the last checkpoint */
        strcpy(lastth, th);
        time_t now = time(NULL);
        char *name = fmt("%ld-%s", (long)now, th);
        char *p = fmt(".bio/checkpoints/%s", name);
        char *s = fmt("%s\n", th);
        wrs(p, s);
        free(s);
        free(p);
        printf("checkpoint %s (%d files)\n", name, w.n);
        free(name);
        mfree(&w);
        free(tb.d);
        /* expire checkpoints older than 14 days (same window as tidy) */
        DIR *D = opendir(".bio/checkpoints");
        if (D) {
            struct dirent *e;
            while ((e = readdir(D))) {
                if (e->d_name[0] == '.')
                    continue;
                long ts = atol(e->d_name);
                if (ts > 0 && now - ts > 14 * 86400) {
                    char *fp = fmt(".bio/checkpoints/%s", e->d_name);
                    unlink(fp);
                    free(fp);
                }
            }
            closedir(D);
        }
    }
    return 0;
}
int cmd_ignore(char **a, int n) {
    if (!n)
        die("usage: bio ignore <pattern>...");
    FILE *f = fopen(".biignore", "a");
    if (!f)
        die("cannot write .biignore");
    for (int i = 0; i < n; i++) {
        fprintf(f, "%s\n", a[i]);
        printf("ignored %s\n", a[i]);
    }
    fclose(f);
    return 0;
}
/* One --exclude per pattern line: BSD grep (macOS) has no --exclude-from. */
static void add_excludes(Buf *b, const char *file) {
    char *data = rd(file, NULL), *save;
    if (!data)
        return;
    for (char *l = strtok_r(data, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        if (*l == '#' || *l == '!')
            continue;
        char *q = shq(l);
        bf(b, " --exclude=%s", q);
    }
    free(data);
}
int cmd_grep(char **a, int n) {
    const char *usage = "usage: bio grep [-I] [-v <id>] [--] <text>";
    const char *ver = NULL;
    while (n && a[0][0] == '-' &&
           a[0][1]) { /* options: -I (binary files are always skipped, accepted for clarity), -v <id>, -- */
        if (!strcmp(a[0], "--")) {
            a++;
            n--;
            break;
        }
        if (!strcmp(a[0], "-I")) {
            a++;
            n--;
        } else if (!strcmp(a[0], "-v") && n >= 2) {
            ver = a[1];
            a += 2;
            n -= 2;
        } else
            die("unknown option '%s'. %s", a[0], usage);
    }
    if (!n)
        die("%s", usage);
    if (ver) {
        char t[65];
        if (!resolve(ver, t))
            die("cannot find '%s'", ver);
        Man m = {0};
        mload(t, &m);
        int hits = 0;
        for (int i = 0; i < m.n; i++) {
            if (m.e[i].mode == 160000 || m.e[i].mode == 120000)
                continue;
            size_t len;
            char *d = get(m.e[i].h, &len);
            if (memchr(d, 0, len < 8192 ? len : 8192)) {
                free(d);
                continue;
            } /* skip binary-ish */
            if (strstr(d, a[0])) {
                printf("%s\n", m.e[i].path);
                hits++;
            }
            free(d);
        }
        return hits ? 0 : 1;
    }
    if (chdir(origcwd))
        die("cannot go back to your folder");
    Buf b = {0};
    bs(&b, "grep -rnI --exclude-dir=.bio --exclude-dir=.git");
    /* respect .biignore / .gitignore roughly */
    add_excludes(&b, ".biignore");
    add_excludes(&b, ".gitignore");
    bs(&b, " --"); /* after every option: what follows is the text and paths */
    for (int i = 0; i < n; i++) {
        char *q = shq(a[i]);
        bf(&b, " %s", q);
    }
    if (n == 1)
        bs(&b, " .");
    return run("%s", b.d);
}
void help(void) {
    puts(
        "bio " VERSION " - simple version control that also speaks git\n\n"
        "START\n"
        "  bio make                 start a bio folder here\n"
        "  bio clone <url> [name]   download a git repo, .zip/.tar.gz, video link or folder\n"
        "  bio who <name> <email>   say who you are\n\n"
        "EVERYDAY\n"
        "  bio save [message]       save everything (everything is tracked automatically; --amend rewrites the last one)\n"
        "  bio s [-q|--porcelain]   what changed? (exit code 1 when something is unsaved)\n"
        "  bio d [a] [b] [file]     show the changes (--stat for a summary; colors and a pager on a terminal)\n"
        "  bio show [-p] [id]       what one version changed (-p shows the patch)\n"
        "  bio restore <id> <file>  get a file back from an older version\n"
        "  bio verify [--repair]    check that nothing in .bio is damaged (--repair restores blobs from .git)\n"
        "  bio tidy [-y]            free space: remove unused saved data older than 14 days (-y to do it)\n"
        "  bio l [n|all]            history (--all branches, --graph, -S text to search)\n"
        "  bio ignore <pattern>     add a line to .biignore\n"
        "  bio archive <id> [file]  pack a version into .zip or .tar.gz\n"
        "  bio watch [seconds]      keep local checkpoints while you work (never twice for the same content)\n"
        "  bio checkpoints [n [file]]   list them / see what is in one / get files back from it\n\n"
        "UNDO\n"
        "  bio undo [files]         throw away unsaved changes (bio redo brings them back)\n"
        "  bio back [~n|id]         go look at an older version (bio sw <branch> to return)\n"
        "  bio reflog [n|all]       every move of a branch or HEAD (kept 90 days by bio tidy)\n\n"
        "BRANCHES\n"
        "  bio br [name [start]]    list branches / make one      (-d delete, -D force delete, -m old new rename)\n"
        "  bio sw [-c] <name|id>    switch branch (-c makes a new one)\n"
        "  bio merge <branch>       bring another branch in\n\n"
        "SERVERS (GitHub, GitLab, any git server, ssh, folders)\n"
        "  bio link <url>           connect a server\n"
        "  bio push                 upload          bio pull   download\n\n"
        "OTHER\n"
        "  bio grep [-I] [-v id] <text>   search files (skips ignored files; -I skips binary; -v searches a version)\n"
        "  bio sync [on|off]        the .git mirror next to .bio (on by default)\n"
        "  bio sync --prefer-bio|--prefer-git   settle a branch that changed in both bio and git\n"
        "PLUGINS (your own commands, written in C)\n"
        "  bio config extensions <folder>   choose where plugins live (default: <home>/extensions)\n"
        "  bio plugin new <name>    make <name>.c there from a template (works in every bio folder)\n"
        "  bio <name> [args]        run it          bio plugin list | build | rm <name> | path\n\n"
        "SAFETY\n"
        "  bio save refuses files that look like secrets (keys, .env, tokens); override: bio save -f\n"
        "  the automatic save before push, pull, switch, merge and back runs the same checks (override: -f, or --force-save for push/pull)\n"
        "  bio save runs your git hooks (pre-commit, commit-msg, post-commit); skip: bio save -n\n"
        "  bio save runs your plugins' before-save checks; skip: bio save --no-plugins\n\n"
        "  anything else            goes straight to git:  bio rebase, bio stash, bio tag, bio blame ...");
}
