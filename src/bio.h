#ifndef BIO_H
#define BIO_H
/* bio - simple version control that speaks git.  v0.6.1
 *
 * bio is its own tool: its own store (.bio/), its own SHA-256 snapshots, its own
 * short commands.  A built-in bridge translates to/from git, so the same folder
 * also has a normal .git that any git tool or server understands.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <unistd.h>
#include <dirent.h>
#include <fnmatch.h>
#include <limits.h>
#include <time.h>
#include <ctype.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <regex.h>
#include <dlfcn.h>
#include <errno.h>
#include <pwd.h>
#include <signal.h>
#include <fcntl.h>
#ifdef __has_include
#if __has_include(<sys/file.h>) && !defined(BIO_NO_FLOCK) /* -DBIO_NO_FLOCK tests the pid-file fallback */
#include <sys/file.h>
#define BIO_HAVE_FLOCK 1
#endif
#endif

#define VERSION "0.6.1"
#define PF(a, b) __attribute__((format(printf, a, b)))
#define BIG_FILE (4u << 20) /* files bigger than this are streamed, never loaded whole */

/* silence strtok deprecation noise on Android clang */
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"

typedef struct {
    char *d;
    size_t n, c;
} Buf;

#include "hash.h"

/* in-memory g2b during bulk import: avoids one map file + one process per object */
typedef struct {
    char (*g)[41];
    char (*b)[65];
    char *used;
    int n, c;
} GMap;

/* ================= sets ================= */
typedef struct {
    char (*k)[65];
    char *used;
    int n, c;
} Set;

/* ================= manifests (a snapshot = flat list of files) ================= */
typedef struct {
    char *path;
    int mode;
    char h[65];
} Ent;
typedef struct {
    Ent *e;
    int n, c;
} Man;
typedef struct {
    char c;
    char *p;
} Chg;

/* ================= commits ================= */
typedef struct {
    char tree[65];
    char par[16][65];
    int np;
    char *author;
    char *committer;
    long ts;
    char *msg;
} Cm;

typedef struct {
    char *name;
    char h[65];
} Ref;

/* ================= working tree ================= */
/* ---- ignore rules: git semantics (nested .gitignore, !negation, **, dir-only, anchored) ---- */
typedef struct {
    char *pat;
    char *base;
    int neg, dironly, anchored;
} Pat;
/* .bio/cache: "size mtime_s mtime_ns hash path" - lets bio skip hashing files that did not change */
typedef struct {
    char *p;
    long long sz, ms;
    long ns;
    char h[65];
} CE;
typedef struct bio_api {
    int version;
    const char *root, *cwd;
    const char *(*head)(void);
    const char *(*branch)(void);
    int (*sh)(const char *, ...);
    char *(*sh_out)(const char *, ...);
    int (*changes)(void (*)(char, const char *, void *), void *);
    char *(*file_at)(const char *, const char *, size_t *);
    int (*history)(int, void (*)(const char *, const char *, long, const char *, void *), void *);
    int (*save)(const char *);
    void (*fail)(const char *, ...);
    const char *extensions;
} bio_api;

/* shared globals */
extern const char PLUGIN_H[];
extern char origcwd[PATH_MAX], root[PATH_MAX];
extern int cap_rc;
extern GMap *g2b_mem;
extern const char *rl_action;
extern Ref *refs;
extern int nrefs, crefs;
extern char *skips[64];
extern int nskips;
extern int opt_force, opt_nohook, opt_noplug, explicit_save, save_rc;
extern int guard_mode, save_blocked;

/* shared functions */
const char *tr(const char *en);
PF(1, 2) void die(const char *f, ...);
void *xm(size_t n);
void *xr(void *p, size_t n);
char *xs(const char *s);
PF(1, 2) char *fmt(const char *f, ...);
void bp(Buf *b, const void *p, size_t n);
void bs(Buf *b, const char *s);
PF(2, 3) void bf(Buf *b, const char *f, ...);
int isdir(const char *p);
int exists(const char *p);
void mkpar(const char *path);
void rmpar(const char *path);
char *rd(const char *path, size_t *len);
void wr(const char *path, const void *d, size_t n, int mode);
void wrs(const char *path, const char *s);
int wt_mode(int gitmode);
void copy_atomic(const char *src, const char *path, int mode);
char *readline(const char *path);
char *join(char **a, int n);
char *shq(const char *s);
int have_git(void);
PF(2, 3) char *cap(size_t *len, const char *f, ...);
PF(1, 2) int run(const char *f, ...);
void trim(char *s);
void obj_path(const char *h, char *out);
void put(const void *d, size_t n, char h[65]);
char *get(const char *h, size_t *n);
int put_stream(const char *path, int store, char h[65]);
int map_get(const char *dir, const char *k, char *out);
void map_pair(const char *bio, const char *gitsha);
void gmap_free(GMap *m);
int g2b_get(const char *g, char *out);
void g2b_set(const char *g, const char *b);
int sadd(Set *s, const char *k);
int shas(Set *s, const char *k);
int safe_rel(const char *p);
void madd(Man *m, const char *path, int mode, const char *h);
void msort(Man *m);
Ent *mfind(Man *m, const char *p);
void mser(Man *m, Buf *b);
void mparse(char *d, Man *m);
int mdiff(Man *a, Man *b, Chg **out);
void rcm(const char *h, Cm *c);
void mload_tree(const char *t, Man *m);
void mload(const char *commit, Man *m);
char *clean_ident(const char *s);
char *ident(void);
void mkcommit(const char *tree, char **par, int np, const char *msg, char out[65]);
int valid_name(const char *s);
char *ref_conflict(const char *name);
void ref_conflict_die(const char *name);
char *ref_get(const char *name);
void reflog_add(const char *branch, const char *old, const char *nw);
void ref_set(const char *name, const char *h);
char *head_raw(void);
char *cur_branch(void);
char *head_commit(void);
void set_head_branch(const char *n);
void set_head_commit(const char *h);
void advance(const char *h);
void load_refs(void);
int resolve(const char *s, char out[65]);
int gm(const char *p, const char *s);
void load_ignore(void);
void scan_all(Man *m, int store);
void no_link_parents(const char *path);
void write_ent(const Ent *e);
void restore_tree(Man *t);
int is_dirty(void);
void ancestors(const char *start, Set *s);
int is_anc(const char *a, const char *b);
char *merge_base(const char *a, const char *b);
int import_blob(const char *g, char out[65]);
void mfree(Man *m);
int is_sha1(const char *s);
int import_rev(const char *sha);
void synced_set(const char *name, const char *b, const char *g);
void div_clear(const char *name);
void sync_import_do(void);
void sync_import(void);
void sync_export(void);
int secrets_ok(Man *w, Chg *c, int nc);
int lfs_ok(Chg *c, int nc);
int run_hook(const char *name, const char *arg);
const bio_api *api(void);
const char *home_dir(void);
const char *ext_dir(void);
int plug_exists(const char *name);
int plug_run(const char *name, int argc, char **argv);
int plug_hooks(int after, const char *id, const char *msg);
int cmd_config(char **a, int n);
int cmd_plugin(char **a, int n);
void lock_take(void);
void require_repo(void);
void make_dirs(void);
int cmd_make(void);
int save_impl(const char *msg, int quiet);
void autosave(const char *msg);
void take_force(char ***a, int *n, int allow_short);
int cmd_save(char **a, int n);
void flags_or_git(const char *cmd, const char *gitsub, char ***a, int *n);
int cmd_status(char **a, int n);
char *tmpwrite(const char *d, size_t n);
void fmtdate(long ts, char *out, size_t n);
void pad_cp(const char *s, int w, char *out, size_t on);
long long obj_size(const char *id);
int cmd_diff(char **av, int ac);
char *rel_to_root(const char *p);
int cmd_show(char **a, int n);
void backup_unsaved(void);
int cmd_restore(char **a, int n);
int cmd_reflog(char **a, int n);
int cmd_tidy(char **a, int n);
long clean_stale(int rm);
int cmd_verify(char **a, int n);
int cmd_log(char **a, int n);
int cmd_branch(char **a, int n);
int cmd_switch(char **a, int n);
int cmd_back(char **a, int n);
void undo_push(const char *id);
int cmd_undo(char **a, int n);
int cmd_redo(void);
int cmd_merge(char **a, int n);
int cmd_who(char **a, int n);
int cmd_link(char **a, int n);
int cmd_push(char **a, int n);
int cmd_pull(char **a, int n);
int cmd_clone(char **a, int n);
int cmd_sync(char **a, int n);
int cmd_archive(char **a, int n);
int cmd_checkpoints(char **a, int n);
int cmd_watch(char **a, int n);
int cmd_ignore(char **a, int n);
int cmd_grep(char **a, int n);
void help(void);

#endif
