/* guard.c - a bio plugin: stops a save when the changed files contain something you forgot.
 *
 *   Put it in your extensions folder (bio config shows where):   <extensions>/guard.c
 *   It runs by itself before every  bio save.   Test it any time:  bio guard
 *   Skip it once:  BIO_SKIP_GUARD=1 bio save "message"
 *
 * It STOPS the save for:
 *   - merge conflict markers  (lines starting with 7 "<" or 7 ">" and a space)
 *   - the word NOCOMMIT       (write it in a comment on anything you must not save)
 *   - debugger; / console.log(            in .js .jsx .ts .tsx .mjs files
 *   - breakpoint() / import pdb           in .py files
 * It only WARNS (does not stop) about TODO and FIXME.
 */
#include "bio_plugin.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *bio_help = "guard: stops saves with conflict markers, NOCOMMIT, leftover debug code";

typedef struct { int bad, todo; } St;

static int has_ext(const char *p, const char *e) { size_t a = strlen(p), b = strlen(e); return a >= b && !strcmp(p + a - b, e); }
static int is_js(const char *p) { return has_ext(p, ".js") || has_ext(p, ".jsx") || has_ext(p, ".ts") || has_ext(p, ".tsx") || has_ext(p, ".mjs"); }

static void block(St *st, const char *path, int line, const char *why) {
    printf("  guard: %s:%d  %s\n", path, line, why); st->bad++;
}

static void check_file(const char *path, St *st) {
    FILE *f = fopen(path, "rb"); if (!f) return;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 2 * 1024 * 1024) { fclose(f); return; }          /* empty or too big to bother */
    char *d = malloc(n + 1); if (!d) { fclose(f); return; }
    size_t got = fread(d, 1, n, f); fclose(f); d[got] = 0;
    if (memchr(d, 0, got)) { free(d); return; }                        /* binary file */
    int js = is_js(path), py = has_ext(path, ".py"), line = 0;
    for (char *l = d; *l; ) {
        char *e = strchr(l, '\n'); if (e) *e = 0; line++;
        if (!strncmp(l, "<<<<<<< ", 8) || !strncmp(l, ">>>>>>> ", 8)) block(st, path, line, "merge conflict marker");
        if (strstr(l, "NOCOMMIT")) block(st, path, line, "NOCOMMIT");
        if (js && (strstr(l, "debugger;") || strstr(l, "console.log("))) block(st, path, line, "leftover debug code");
        if (py && (strstr(l, "breakpoint()") || strstr(l, "import pdb"))) block(st, path, line, "leftover debugger");
        if (strstr(l, "TODO") || strstr(l, "FIXME")) st->todo++;
        if (!e) break; l = e + 1;
    }
    free(d);
}

static void each(char kind, const char *path, void *user) { if (kind != 'D') check_file(path, (St *)user); }

static int run_guard(const bio_api *bio) {
    St st = {0, 0};
    bio->changes(each, &st);
    if (st.todo) printf("  guard: note - %d TODO/FIXME line%s in the changed files\n", st.todo, st.todo == 1 ? "" : "s");
    if (st.bad) { printf("  guard: %d problem%s. Fix them, or skip once with  BIO_SKIP_GUARD=1\n", st.bad, st.bad == 1 ? "" : "s"); return 1; }
    return 0;
}

int bio_before_save(const bio_api *bio, const char *message) {
    (void)message;
    if (getenv("BIO_SKIP_GUARD")) return 0;
    return run_guard(bio);                                  /* non-zero = cancel the save */
}

/* bio guard  - check right now without saving */
int bio_run(const bio_api *bio, int argc, char **argv) {
    (void)argc; (void)argv;
    int bad = run_guard(bio);
    if (!bad) puts("guard: all clear");
    return bad;
}
