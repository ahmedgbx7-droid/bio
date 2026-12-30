#include "bio.h"

static int is_abs_path(const char *p);
static char *abs_user_path(const char *p);
static char *config_path(void);
static char *config_get(const char *key);
static void config_set(const char *key, const char *value);
static int ext_find(void);
static int valid_plugin_name(const char *n);
static void plug_header(void);
static void *plug_load(const char *name, int force, int quiet);
static int pcmp2(const void *a, const void *b);
static int plug_names(char ***out);
static int reserved_cmd(const char *x);

/* ---- global settings (like git's --global config): one small file, not tied to any repository ----
 * file:   $BIO_CONFIG, else <home>/.bio-settings   lines like:   extensions=/some/folder
 * bio config                  show settings        bio config extensions <folder>   choose the extensions folder */
static int is_abs_path(const char *p) {
    return p[0] == '/' || p[0] == '\\' ||
           (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '/' || p[2] == '\\'));
}
const char *home_dir(void) {
    static char hd[PATH_MAX];
    if (hd[0])
        return hd;
    const char *h = getenv("HOME");
    if (!h || !*h || !strcmp(h, "/"))
        h = getenv("USERPROFILE"); /* Windows shells (MSYS2, Git Bash, Cygwin) */
    if (!h || !*h || !strcmp(h, "/")) {
        struct passwd *pw = getpwuid(getuid());
        h = (pw && pw->pw_dir && *pw->pw_dir) ? pw->pw_dir : NULL;
    }
    if ((!h || !strcmp(h, "/")) && getuid() == 0)
        h = "/root";
    if (!h || !*h)
        return NULL;
    snprintf(hd, sizeof hd, "%s", h);
    return hd;
}
/* "~/x" -> home/x ; relative -> relative to where the user is ; absolute (/x or C:\x) stays */
static char *abs_user_path(const char *p) {
    char *r;
    if (p[0] == '~' && (p[1] == 0 || p[1] == '/' || p[1] == '\\')) {
        const char *h = home_dir();
        if (!h)
            die("cannot find your home folder for '%s'", p);
        r = fmt("%s%s", h, p + 1);
    } else if (is_abs_path(p))
        r = xs(p);
    else
        r = fmt("%s/%s", origcwd, p);
    size_t l = strlen(r);
    while (l > 1 && (r[l - 1] == '/' || r[l - 1] == '\\') && !(l == 3 && r[1] == ':'))
        r[--l] = 0;
    return r;
}
static char *config_path(void) {
    const char *e = getenv("BIO_CONFIG");
    if (e && *e)
        return abs_user_path(e);
    const char *h = home_dir();
    return h ? fmt("%s/.bio-settings", h) : NULL;
}
static char *config_get(const char *key) {
    char *cp = config_path();
    if (!cp)
        return NULL;
    char *d = rd(cp, NULL);
    free(cp);
    if (!d)
        return NULL;
    size_t kl = strlen(key);
    char *val = NULL;
    for (char *l = d; *l;) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        size_t n = strlen(l);
        while (n && (l[n - 1] == '\r' || l[n - 1] == ' '))
            l[--n] = 0;
        if (!strncmp(l, key, kl) && l[kl] == '=') {
            free(val);
            val = xs(l + kl + 1);
        }
        if (!e)
            break;
        l = e + 1;
    }
    free(d);
    return val;
}
static void config_set(const char *key, const char *value) {
    char *cp = config_path();
    if (!cp)
        die("cannot find your home folder (set BIO_CONFIG=/some/file)");
    char *d = rd(cp, NULL);
    Buf b = {0};
    size_t kl = strlen(key);
    for (char *l = d ? d : (char *)""; *l;) {
        char *e = strchr(l, '\n');
        size_t n = e ? (size_t)(e - l) : strlen(l);
        if (!(n > kl && !strncmp(l, key, kl) && l[kl] == '=') && n) {
            bp(&b, l, n);
            bs(&b, "\n");
        }
        if (!e)
            break;
        l = e + 1;
    }
    bf(&b, "%s=%s\n", key, value);
    wr(cp, b.d, b.n, 0644);
    free(cp);
}
/* the extensions folder, first match wins:  $BIO_EXTENSIONS  >  "bio config extensions"  >  <home>/extensions */
static char extdir[PATH_MAX];
static int ext_find(void) {
    if (extdir[0])
        return 1;
    char *p = NULL;
    const char *e = getenv("BIO_EXTENSIONS");
    if (e && *e)
        p = abs_user_path(e);
    if (!p) {
        char *c = config_get("extensions");
        if (c && *c)
            p = abs_user_path(c);
        free(c);
    }
    if (!p) {
        const char *h = home_dir();
        if (!h)
            return 0;
        p = fmt("%s/extensions", h);
    }
    snprintf(extdir, sizeof extdir, "%s", p);
    free(p);
    return 1;
}
const char *ext_dir(void) {
    if (!ext_find())
        die("cannot find your home folder: choose the folder with  bio config extensions <folder>");
    return extdir;
}
#if defined(__APPLE__)
#define SO_EXT "dylib"
#define SO_FLAGS "-dynamiclib"
#elif defined(__CYGWIN__) || defined(__MSYS__) || defined(_WIN32)
#define SO_EXT "dll"
#define SO_FLAGS "-shared"
#else
#define SO_EXT "so"
#define SO_FLAGS "-shared -fPIC"
#endif
static int valid_plugin_name(const char *n) {
    if (!*n)
        return 0;
    for (; *n; n++)
        if (!isalnum((unsigned char)*n) && *n != '_' && *n != '-')
            return 0;
    return 1;
}
int plug_exists(const char *name) {
    if (!valid_plugin_name(name) || !ext_find())
        return 0;
    char *p = fmt("%s/%s.c", ext_dir(), name);
    int ok = exists(p);
    free(p);
    return ok;
}
static void plug_header(void) {
    char *hp = fmt("%s/bio_plugin.h", ext_dir());
    int existed = isdir(ext_dir());
    mkpar(hp);
    mkdir(ext_dir(), 0777);
    if (!existed)
        chmod(ext_dir(),
              0700); /* a folder we just made is ours alone, whatever the umask (002 makes it 0775) */
    {
        struct stat est;
        if (stat(ext_dir(), &est) == 0 && (est.st_uid != geteuid() || (est.st_mode & 022)))
            die("the extensions folder %s must belong to you and must not be writable by others (it holds code bio runs)",
                ext_dir());
    }
    char *cur = rd(hp, NULL);
    if (!cur || strcmp(cur, PLUGIN_H))
        wrs(hp, PLUGIN_H);
    free(cur);
    free(hp);
}
/* compile when the source (or bio's header) changed since the last build, then load it */
static void *plug_load(const char *name, int force, int quiet) {
    plug_header();
    const char *ed = ext_dir();
    char *src = fmt("%s/%s.c", ed, name), *so = fmt("%s/build/%s." SO_EXT, ed, name),
         *hf = fmt("%s/build/%s.hash", ed, name);
    size_t n;
    char *code = rd(src, &n);
    if (!code) {
        if (!quiet)
            fprintf(stderr, "bio: no plugin '%s'\n", name);
        return NULL;
    }
    const char *cc = getenv("CC");
    if (!cc || !*cc)
        cc = "cc";
    Buf key = {0};
    bp(&key, code, n);
    bs(&key, PLUGIN_H);
    bs(&key, cc);
    char hh[65];
    hashhex(key.d, key.n, hh);
    char *old = readline(hf);
    if (force || !old || strcmp(old, hh) || !exists(so)) {
        {
            char *bd = fmt("%s/build", ed);
            mkdir(bd, 0777);
            free(bd);
        }
        char *log = fmt("%s/build/%s.log", ed, name);
        char *qs = shq(src), *qo = shq(so), *ql = shq(log);
        if (!quiet)
            fprintf(stderr, "bio: building plugin '%s'...\n", name);
        char *qi = shq(ed);
        int rc = run("%s " SO_FLAGS " -O2 -Wall -I%s -o %s %s 2>%s", cc, qi, qo, qs, ql);
        if (rc) {
            char *e = rd(log, NULL);
            fprintf(stderr, "bio: plugin '%s' does not compile:\n%s", name, e ? e : "(no output)");
            unlink(hf);
            return NULL;
        }
        char *s = fmt("%s\n", hh);
        wrs(hf, s);
    }
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "bio: cannot load plugin '%s': %s\n", name, dlerror());
        return NULL;
    }
    const int *pv = (const int *)dlsym(h, "bio_plugin_api");
    if (pv && *pv > 1) {
        fprintf(stderr, "bio: plugin '%s' was written for a newer bio (plugin API %d, this bio has 1)\n",
                name, *pv);
        dlclose(h);
        return NULL;
    }
    return h;
}
int plug_run(const char *name, int argc, char **argv) {
    void *h = plug_load(name, 0, 0);
    if (!h)
        return 1;
    int (*fn)(const bio_api *, int, char **) = (int (*)(const bio_api *, int, char **))dlsym(h, "bio_run");
    if (!fn) {
        fprintf(stderr, "bio: plugin '%s' has no bio_run()\n", name);
        return 1;
    }
    char **av = xm((argc + 2) * sizeof(char *));
    av[0] = (char *)name;
    for (int i = 0; i < argc; i++)
        av[i + 1] = argv[i];
    av[argc + 1] = NULL;
    return fn(api(), argc + 1, av);
}
static int pcmp2(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static int plug_names(char ***out) {
    DIR *D = opendir(ext_dir());
    char **v = NULL;
    int n = 0;
    if (!D) {
        *out = NULL;
        return 0;
    }
    struct dirent *e;
    while ((e = readdir(D))) {
        size_t l = strlen(e->d_name);
        if (l < 3 || strcmp(e->d_name + l - 2, ".c"))
            continue;
        char *nm = xs(e->d_name);
        nm[l - 2] = 0;
        if (!valid_plugin_name(nm)) {
            free(nm);
            continue;
        }
        v = xr(v, (n + 1) * sizeof(char *));
        v[n++] = nm;
    }
    closedir(D);
    if (n)
        qsort(v, n, sizeof(char *), pcmp2);
    *out = v;
    return n;
}
/* run bio_before_save / bio_after_save of every plugin; before-hooks can cancel the save */
int plug_hooks(int after, const char *id, const char *msg) {
    char **names;
    int n = plug_names(&names);
    for (int i = 0; i < n; i++) {
        void *h = plug_load(names[i], 0, 1);
        if (!h) {
            if (!after) {
                fprintf(
                    stderr,
                    "bio: save cancelled - plugin '%s' does not work (fix it, remove it: bio plugin rm %s, or skip plugins once: bio save --no-plugins)\n",
                    names[i], names[i]);
                return 0;
            }
            continue;
        }
        if (!after) {
            int (*fn)(const bio_api *, const char *) =
                (int (*)(const bio_api *, const char *))dlsym(h, "bio_before_save");
            if (fn && fn(api(), msg)) {
                fprintf(stderr, "bio: save cancelled by plugin '%s'\n", names[i]);
                return 0;
            }
        } else {
            void (*fn)(const bio_api *, const char *, const char *) =
                (void (*)(const bio_api *, const char *, const char *))dlsym(h, "bio_after_save");
            if (fn)
                fn(api(), id, msg);
        }
    }
    return 1;
}
int cmd_config(char **a, int n) {
    if (!n) {
        char *cp = config_path();
        char *c = config_get("extensions");
        printf("settings file : %s\nextensions    : %s%s\n", cp ? cp : "(none)",
               ext_find() ? ext_dir() : "(unknown)",
               getenv("BIO_EXTENSIONS") ? "   (from $BIO_EXTENSIONS)"
               : (c && *c)              ? "   (from bio config)"
                                        : "   (default: <home>/extensions)");
        return 0;
    }
    if (!strcmp(a[0], "extensions")) {
        if (n == 1) {
            puts(ext_dir());
            return 0;
        }
        if (!strcmp(a[1], "--reset")) {
            config_set("extensions", "");
            puts("extensions folder is back to the default");
            return 0;
        }
        char *p = abs_user_path(a[1]);
        config_set("extensions", p);
        printf("extensions folder: %s\n", p);
        if (!isdir(p))
            printf("(it does not exist yet; bio makes it when you run: bio plugin new <name>)\n");
        return 0;
    }
    die("usage: bio config [extensions [<folder> | --reset]]");
    return 1;
}
/* names a new plugin may not take: bio's own commands (and their short forms) and the common git subcommands bio passes through */
static int reserved_cmd(const char *x) {
    static const char *const r[] = {"help",
                                    "version",
                                    "who",
                                    "config",
                                    "make",
                                    "init",
                                    "clone",
                                    "save",
                                    "commit",
                                    "c",
                                    "s",
                                    "status",
                                    "st",
                                    "d",
                                    "diff",
                                    "show",
                                    "restore",
                                    "verify",
                                    "tidy",
                                    "l",
                                    "log",
                                    "br",
                                    "branch",
                                    "sw",
                                    "switch",
                                    "checkout",
                                    "co",
                                    "back",
                                    "undo",
                                    "redo",
                                    "merge",
                                    "link",
                                    "push",
                                    "pull",
                                    "sync",
                                    "reflog",
                                    "plugin",
                                    "plugins",
                                    "grep",
                                    "ignore",
                                    "amend",
                                    "add",
                                    "rm",
                                    "mv",
                                    "reset",
                                    "rebase",
                                    "stash",
                                    "tag",
                                    "fetch",
                                    "remote",
                                    "cherry-pick",
                                    "revert",
                                    "bisect",
                                    "blame",
                                    "clean",
                                    "describe",
                                    "gc",
                                    "fsck",
                                    "ls-files",
                                    "ls-tree",
                                    "cat-file",
                                    "rev-parse",
                                    "rev-list",
                                    "shortlog",
                                    "submodule",
                                    "worktree",
                                    "apply",
                                    "am",
                                    "archive",
                                    "bundle",
                                    "format-patch",
                                    "notes",
                                    "prune",
                                    "update-ref",
                                    "whatchanged",
                                    "difftool",
                                    "mergetool",
                                    "range-diff",
                                    "annotate",
                                    "sparse-checkout",
                                    "maintenance",
                                    "hash-object",
                                    "symbolic-ref",
                                    "for-each-ref",
                                    "name-rev",
                                    NULL};
    for (int i = 0; r[i]; i++)
        if (!strcmp(x, r[i]))
            return 1;
    return 0;
}
int cmd_plugin(char **a, int n) {
    const char *sub = n ? a[0] : "list";
    if (!strcmp(sub, "new")) {
        if (n < 2 || !valid_plugin_name(a[1]))
            die("usage: bio plugin new <name>   (letters, digits, - and _)");
        if (reserved_cmd(a[1]))
            die("'%s' is already a command (one of bio's own or a git command): pick another plugin name",
                a[1]);
        plug_header();
        char *p = fmt("%s/%s.c", ext_dir(), a[1]);
        if (exists(p))
            die("plugin '%s' already exists", a[1]);
        char *t = fmt(
            "#include \"bio_plugin.h\"\n#include <stdio.h>\n\nconst char *bio_help = \"%s: show what changed since the last save\";\n\n"
            "static void show(char kind, const char *path, void *user) { (void)user; printf(\"  %%c  %%s\\n\", kind, path); }\n\n"
            "/* bio %s ...   */\nint bio_run(const bio_api *bio, int argc, char **argv) {\n    (void)argc; (void)argv;\n"
            "    int n = bio->changes(show, NULL);\n    printf(\"%%d change(s) on %%s\\n\", n, bio->branch() ? bio->branch() : \"(old version)\");\n    return 0;\n}\n\n"
            "/* optional: return non-zero to cancel a save\nint bio_before_save(const bio_api *bio, const char *message) { return 0; }\n*/\n",
            a[1], a[1]);
        wrs(p, t);
        printf("created %s\nEdit it, then run:  bio %s   (it compiles by itself)\n", p, a[1]);
        return 0;
    }
    if (!strcmp(sub, "list")) {
        char **names;
        int c = plug_names(&names);
        if (!c) {
            printf("no plugins yet in %s\nMake one:  bio plugin new <name>\n", ext_dir());
            return 0;
        }
        for (int i = 0; i < c; i++) {
            void *h = plug_load(names[i], 0, 1);
            const char *help = h ? (const char *)dlsym(h, "bio_help") : NULL;
            const char *hp = help ? *(const char *const *)dlsym(h, "bio_help")
                                  : (h ? "" : "(does not compile - run: bio plugin build)");
            printf("  %-14s %s\n", names[i], hp);
        }
        return 0;
    }
    if (!strcmp(sub, "build")) {
        char **names;
        int c;
        if (n > 1) {
            names = &a[1];
            c = 1;
        } else
            c = plug_names(&names);
        int bad = 0;
        for (int i = 0; i < c; i++) {
            if (!plug_load(names[i], 1, 0))
                bad++;
            else
                printf("built %s\n", names[i]);
        }
        return bad ? 1 : 0;
    }
    if (!strcmp(sub, "rm")) {
        if (n < 2 || !valid_plugin_name(a[1]))
            die("usage: bio plugin rm <name>");
        char *p = fmt("%s/%s.c", ext_dir(), a[1]), *s = fmt("%s/build/%s." SO_EXT, ext_dir(), a[1]),
             *hh = fmt("%s/build/%s.hash", ext_dir(), a[1]);
        if (!exists(p))
            die("no plugin '%s'", a[1]);
        unlink(p);
        unlink(s);
        unlink(hh);
        printf("removed %s\n", a[1]);
        return 0;
    }
    if (!strcmp(sub, "path")) {
        puts(ext_dir());
        return 0;
    }
    die("usage: bio plugin [new <name> | list | build [name] | rm <name> | path]");
    return 1;
}
