#include "bio.h"

static char *head_word(void);
static void walk_refs(const char *rel);
static int refcmp(const void *a, const void *b);

/* ================= refs & HEAD ================= */
int valid_name(const char *s) {
    size_t sl = strlen(s);
    if (!sl || sl > 200 || s[0] == '-' || s[0] == '/' || s[0] == '.' || s[sl - 1] == '/' ||
        s[sl - 1] == '.' || strstr(s, "..") || strstr(s, "//") || strstr(s, "/.") || strstr(s, "@{") ||
        !strcmp(s, "@") || (sl > 5 && !strcmp(s + sl - 5, ".lock")))
        return 0;
    for (; *s; s++)
        if ((unsigned char)*s < 33 || (unsigned char)*s == 127 || strchr("~^:?*[\\", *s))
            return 0; /* space, control chars and DEL */
    return 1;
}
/* a branch is a file under .bio/refs, so "a" and "a/b" cannot both exist (a file cannot also be a folder).
 * Returns the name of the branch in the way (a prefix of name, or name itself when branches called name/... exist), else NULL. */
char *ref_conflict(const char *name) {
    char *p;
    for (const char *sl = strchr(name, '/'); sl; sl = strchr(sl + 1, '/')) {
        char *pre = fmt("%.*s", (int)(sl - name), name);
        p = fmt(".bio/refs/%s", pre);
        struct stat st;
        if (!lstat(p, &st) && S_ISREG(st.st_mode)) {
            free(p);
            return pre;
        }
        free(p);
        free(pre);
    }
    p = fmt(".bio/refs/%s", name);
    int d = isdir(p);
    free(p);
    return d ? fmt("%s/...", name) : NULL;
}
void ref_conflict_die(const char *name) {
    if (!strcmp(name, "HEAD") || !strcmp(name, "FETCH_HEAD") || !strcmp(name, "ORIG_HEAD") ||
        !strcmp(name, "MERGE_HEAD"))
        die("'%s' is a reserved name. Pick another branch name", name);
    char *c = ref_conflict(name);
    if (c)
        die("cannot create branch '%s': '%s' is already a branch name in the way (a name cannot also be a folder of other names). Pick another name",
            name, c);
}
char *ref_get(const char *name) {
    if (!valid_name(name))
        return NULL;
    char *p = fmt(".bio/refs/%s", name), *r = readline(p);
    free(p);
    if (r && !is_id(r))
        r = NULL;
    return r;
}
/* ---- .bio/reflog: append-only history of every branch and HEAD move: "<time> <action> <branch|HEAD> <old|-> <new|->" ---- */
const char *rl_action = "ref";
/* the command that is making the change (set in main) */
void reflog_add(const char *branch, const char *old, const char *nw) {
    if (!isdir(".bio"))
        return;
    char act[40];
    snprintf(act, sizeof act, "%s", rl_action);
    for (char *q = act; *q; q++)
        if ((unsigned char)*q <= 32 || *q == 127)
            *q = '_';
    int fd = open(".bio/reflog", O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd < 0)
        return; /* the log must never stop real work */
    char line[400];
    int n = snprintf(line, sizeof line, "%ld %s %s %s %s\n", (long)time(NULL), act, branch, old ? old : "-",
                     nw ? nw : "-");
    if (n > 0 && n < (int)sizeof line && write(fd, line, (size_t)n) < 0) { /* ignore */
    }
    fsync(fd);
    close(fd);
}
void ref_set(const char *name, const char *h) {
    if (!valid_name(name) || !is_id(h))
        die("bad branch name or version id");
    char *old = ref_get(name);
    if (!old || strcmp(old, h))
        reflog_add(name, old, h);
    char *p = fmt(".bio/refs/%s", name), *s = fmt("%s\n", h);
    wrs(p, s);
    free(p);
    free(s);
}
char *head_raw(void) {
    return readline(".bio/HEAD");
}
char *cur_branch(void) {
    char *h = head_raw();
    return (h && !strncmp(h, "ref: ", 5) && valid_name(h + 5)) ? h + 5 : NULL;
}
char *head_commit(void) {
    char *h = head_raw();
    if (!h)
        return NULL;
    if (!strncmp(h, "ref: ", 5))
        return ref_get(h + 5);
    return is_id(h) ? h : NULL;
}
static char *head_word(void) {
    char *h = head_raw();
    if (h && !strncmp(h, "ref: ", 5))
        return fmt("ref:%s", h + 5);
    return h ? xs(h) : NULL;
}
void set_head_branch(const char *n) {
    char *old = head_word(), *nw = fmt("ref:%s", n);
    if (!old || strcmp(old, nw))
        reflog_add("HEAD", old, nw);
    char *s = fmt("ref: %s\n", n);
    wrs(".bio/HEAD", s);
    free(s);
    free(old);
    free(nw);
}
void set_head_commit(const char *h) {
    char *old = head_word();
    if (!old || strcmp(old, h))
        reflog_add("HEAD", old, h);
    char *s = fmt("%s\n", h);
    wrs(".bio/HEAD", s);
    free(s);
    free(old);
}
void advance(const char *h) {
    char *b = cur_branch();
    if (b)
        ref_set(b, h);
    else
        set_head_commit(h);
}
Ref *refs;
int nrefs, crefs;
static void walk_refs(const char *rel) {
    char *d = rel[0] ? fmt(".bio/refs/%s", rel) : xs(".bio/refs");
    DIR *D = opendir(d);
    free(d);
    if (!D)
        return;
    struct dirent *e;
    while ((e = readdir(D))) {
        if (e->d_name[0] == '.')
            continue;
        char *r = rel[0] ? fmt("%s/%s", rel, e->d_name) : xs(e->d_name), *p = fmt(".bio/refs/%s", r);
        if (isdir(p))
            walk_refs(r);
        else {
            char *h = readline(p);
            if (h && is_id(h)) {
                if (nrefs == crefs) {
                    crefs = crefs ? crefs * 2 : 16;
                    refs = xr(refs, crefs * sizeof(Ref));
                }
                refs[nrefs].name = xs(r);
                strcpy(refs[nrefs].h, h);
                nrefs++;
            }
        }
        free(p);
    }
    closedir(D);
}
static int refcmp(const void *a, const void *b) {
    return strcmp(((const Ref *)a)->name, ((const Ref *)b)->name);
}
void load_refs(void) {
    nrefs = 0;
    walk_refs("");
    if (nrefs)
        qsort(refs, nrefs, sizeof(Ref), refcmp);
}
int resolve(const char *s, char out[65]) {
    const char *tilde = strchr(s, '~');
    if (tilde) { /* "~2", "HEAD~2", "branch~2": that many versions back along the first parent */
        const char *num = tilde + 1;
        if (!*num || num[strspn(num, "0123456789")] || strlen(num) > 6)
            return 0;
        char *base = fmt("%.*s", (int)(tilde - s), s);
        int ok;
        if (!*base || !strcmp(base, "HEAD")) {
            char *h = head_commit();
            ok = h != NULL;
            if (ok)
                snprintf(out, 65, "%s", h);
        } else
            ok = resolve(base, out);
        free(base);
        for (int k = atoi(num); ok && k > 0; k--) {
            Cm c;
            rcm(out, &c);
            ok = c.np > 0;
            if (ok)
                snprintf(out, 65, "%s", c.par[0]);
        }
        return ok;
    }
    char *r = ref_get(s);
    if (r && strlen(r) == 64) {
        strcpy(out, r);
        return 1;
    }
    if (*s && !strchr(s, '\'') && !strchr(s, '`') && !strchr(s, '$') && isdir(".git") &&
        have_git()) { /* git tags */
        char *q = shq(s),
             *o = cap(NULL, "git rev-parse --verify -q \"refs/tags/\"%s\"^{commit}\" 2>/dev/null", q);
        trim(o);
        char bt[65];
        if (is_sha1(o) && import_rev(o) && map_get("g2b", o, bt)) {
            strcpy(out, bt);
            return 1;
        }
    }
    size_t l = strlen(s);
    if (l < 4 || l > 64)
        return 0;
    for (size_t i = 0; i < l; i++)
        if (hexval(s[i]) < 0)
            return 0;
    char *dp = fmt(".bio/obj/%.2s", s);
    DIR *D = opendir(dp);
    free(dp);
    if (!D)
        return 0;
    struct dirent *e;
    int found = 0;
    while ((e = readdir(D))) {
        if (strncmp(e->d_name, s + 2, l - 2))
            continue;
        char full[400];
        snprintf(full, sizeof full, "%.2s%s", s, e->d_name);
        if (strlen(full) != 64)
            continue;
        size_t n;
        char *d = get(full, &n);
        if (n > 5 && !strncmp(d, "tree ", 5)) {
            if (found) {
                closedir(D);
                return 0;
            }
            strcpy(out, full);
            found = 1;
        }
    }
    closedir(D);
    return found;
}
