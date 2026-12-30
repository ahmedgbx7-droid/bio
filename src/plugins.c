#include "bio.h"

static const char *api_head(void);
static const char *api_branch(void);
PF(1, 2) static int api_sh(const char *f, ...);
PF(1, 2) static char *api_sh_out(const char *f, ...);
static int api_changes(void (*cb)(char, const char *, void *), void *u);
static char *api_file_at(const char *rev, const char *path, size_t *len);
static int api_history(int limit, void (*cb)(const char *, const char *, long, const char *, void *),
                       void *u);
static int api_save(const char *msg);
PF(1, 2) static void api_fail(const char *f, ...);

/* ---- plugins ---- */
/* the plugin header, embedded so a single "cc bio.c" still works.  "make" builds it from bio_plugin.h instead;
 * "make check" fails when the two copies differ. */
#ifdef BIO_USE_INC
const char PLUGIN_H[] =
#include "../plugin_h.inc"
    ;
#else
const char PLUGIN_H[] =
    "/* bio_plugin.h - everything a bio plugin can use.\n"
    " *\n"
    " * A plugin is ONE .c file in your extensions folder:  NAME.c   (see: bio config)\n"
    " * bio compiles it by itself the first time (and again whenever you edit it) and runs it:\n"
    " *\n"
    " *      bio NAME args...        runs  bio_run()\n"
    " *\n"
    " * Optional extras (define only what you need):\n"
    " *      const char *bio_help;                                   one line shown by  bio plugin list\n"
    " *      int  bio_before_save(const bio_api *bio, const char *message);   return non-zero to CANCEL a save\n"
    " *      void bio_after_save (const bio_api *bio, const char *id, const char *message);\n"
    " * A plugin that fails to compile CANCELS the save (its before-hook cannot run). Fix it or: bio plugin rm NAME\n"
    " *\n"
    " * The same plugins work in every bio folder.  Choose the folder:  bio config extensions <folder>\n"
    " * They live outside the repository, so a repository can't ship code to you.\n"
    " */\n"
    "#ifndef BIO_PLUGIN_H\n"
    "#define BIO_PLUGIN_H\n"
    "#include <stddef.h>\n"
    "#define BIO_API_VERSION 1\n"
    "\n"
    "/* every plugin exports its API version, so bio can refuse a plugin built for a newer bio */\n"
    "const int bio_plugin_api = BIO_API_VERSION;\n"
    "\n"
    "typedef struct bio_api {\n"
    "    int         version;                       /* BIO_API_VERSION */\n"
    "    const char *root;                          /* the repository folder (also the current folder while you run) */\n"
    "    const char *cwd;                           /* the folder the user typed the command in */\n"
    "    const char *(*head)(void);                 /* id of the current version, NULL if nothing is saved yet */\n"
    "    const char *(*branch)(void);               /* current branch name, NULL when looking at an old version */\n"
    "    int   (*sh)(const char *fmt, ...);         /* run a shell command; returns its exit code */\n"
    "    char *(*sh_out)(const char *fmt, ...);     /* run a shell command and return its output (free() it) */\n"
    "    int   (*changes)(void (*cb)(char kind, const char *path, void *user), void *user); /* unsaved changes, kind = A/M/D; returns how many */\n"
    "    char *(*file_at)(const char *rev, const char *path, size_t *len); /* a file as it was in a version/branch (free() it), NULL if absent */\n"
    "    int   (*history)(int limit, void (*cb)(const char *id, const char *author, long time, const char *message, void *user), void *user);\n"
    "    int   (*save)(const char *message);        /* save everything now; returns 1 if a version was made */\n"
    "    void  (*fail)(const char *fmt, ...);       /* print \"bio: ...\" and stop */\n"
    "    const char *extensions;                    /* the extensions folder (keep your plugin's own data there) */\n"
    "} bio_api;\n"
    "\n"
    "#endif\n";
#endif
static const char *api_head(void) {
    return head_commit();
}
static const char *api_branch(void) {
    return cur_branch();
}
PF(1, 2) static int api_sh(const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0)
        die("out of memory");
    va_end(a);
    return run("%s", cmd);
}
PF(1, 2) static char *api_sh_out(const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0)
        die("out of memory");
    va_end(a);
    return cap(NULL, "%s", cmd);
}
static int api_changes(void (*cb)(char, const char *, void *), void *u) {
    Man h = {0}, w = {0};
    Chg *c;
    mload(head_commit(), &h);
    scan_all(&w, 0);
    int n = mdiff(&h, &w, &c);
    for (int i = 0; i < n; i++)
        cb(c[i].c, c[i].p, u);
    return n;
}
static char *api_file_at(const char *rev, const char *path, size_t *len) {
    char t[65];
    const char *r = rev;
    if (!r || !strcmp(r, "HEAD")) {
        r = head_commit();
        if (!r)
            return NULL;
        strcpy(t, r);
    } else if (!resolve(r, t))
        return NULL;
    Man m = {0};
    mload(t, &m);
    Ent *e = mfind(&m, path);
    if (!e || e->mode == 160000)
        return NULL;
    return get(e->h, len);
}
static int api_history(int limit, void (*cb)(const char *, const char *, long, const char *, void *),
                       void *u) {
    char *h = head_commit();
    int n = 0;
    while (h && (limit <= 0 || n < limit)) {
        Cm c;
        rcm(h, &c);
        cb(h, c.author ? c.author : "", c.ts, c.msg, u);
        n++;
        h = c.np ? xs(c.par[0]) : NULL;
    }
    return n;
}
static int api_save(const char *msg) {
    int e = explicit_save;
    explicit_save = 0;
    int r = save_impl(msg, 1);
    explicit_save = e;
    return r;
}
PF(1, 2) static void api_fail(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "bio: ");
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
    exit(1);
}
static bio_api the_api;
const bio_api *api(void) {
    if (!the_api.version) {
        the_api = (bio_api){1,           root,        origcwd,     api_head, api_branch, api_sh,   api_sh_out,
                            api_changes, api_file_at, api_history, api_save, api_fail,   ext_dir()};
    }
    return &the_api;
}
