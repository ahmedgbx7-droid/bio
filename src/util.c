#include "bio.h"

static int ar_lang(void);
static FILE *tmp_open(const char *path, char **tmp);
static mode_t cur_umask(void);

/* ================= utils ================= */
/* E10: optional Arabic UI via BIO_LANG=ar (English default) */
static int ar_lang(void) {
    const char *l = getenv("BIO_LANG");
    return l && (!strcmp(l, "ar") || !strncmp(l, "ar_", 3));
}
const char *tr(const char *en) {
    if (!ar_lang())
        return en;
    if (!strcmp(en, "everything saved"))
        return "كل حاجة محفوظة";
    if (!strcmp(en, "nothing to save: everything is already saved"))
        return "مفيش حاجة تتسجل: كل حاجة محفوظة";
    if (!strcmp(en, "no changes"))
        return "مفيش تغييرات";
    if (!strcmp(en, "nothing saved yet"))
        return "لسه مفيش نسخ محفوظة";
    if (!strcmp(en, "already up to date"))
        return "بالفعل محدّث";
    if (!strcmp(en, "already a bio folder"))
        return "ده فولدر bio بالفعل";
    if (!strcmp(en, "nothing logged yet"))
        return "لسه مفيش حاجة مسجلة";
    if (!strcmp(en, "nothing to undo"))
        return "مفيش حاجة تتراجع عنها";
    if (!strcmp(en, "restored what undo threw away"))
        return "رجّعت اللي التراجع كان رماه";
    if (!strcmp(en, "no branches yet (save something first)"))
        return "لسه مفيش فروع (احفظ حاجة الأول)";
    if (!strcmp(en, "already there"))
        return "إنت فيه بالفعل";
    if (!strcmp(en, "undone. Changed your mind?  bio redo"))
        return "اتراجع. غيرت رأيك؟  bio redo";
    if (!strcmp(en, "git mirror off"))
        return "نسخة git الموازية اتقفلت";
    if (!strcmp(en, "git mirror on"))
        return "نسخة git الموازية اشتغلت";
    if (!strcmp(en, "no checkpoints"))
        return "مفيش نقاط حفظ";
    if (!strcmp(en, "nothing to settle"))
        return "مفيش حاجة تتحسم";
    return en;
}
PF(1, 2) void die(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fprintf(stderr, "bio: ");
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
    exit(1);
}
void *xm(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}
void *xr(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p)
        die("out of memory");
    return p;
}
char *xs(const char *s) {
    size_t n = strlen(s);
    char *p = xm(n + 1);
    memcpy(p, s, n + 1);
    return p;
}
PF(1, 2) char *fmt(const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *p = NULL;
    if (vasprintf(&p, f, a) < 0)
        die("out of memory");
    va_end(a);
    return p;
}
void bp(Buf *b, const void *p, size_t n) {
    if (b->n + n + 1 > b->c) {
        b->c = (b->n + n + 1) * 2;
        b->d = xr(b->d, b->c);
    }
    if (n)
        memcpy(b->d + b->n, p, n);
    b->n += n;
    b->d[b->n] = 0;
}
void bs(Buf *b, const char *s) {
    bp(b, s, strlen(s));
}
PF(2, 3) void bf(Buf *b, const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *p = NULL;
    if (vasprintf(&p, f, a) < 0)
        die("out of memory");
    va_end(a);
    bs(b, p);
    free(p);
}
int isdir(const char *p) {
    struct stat s;
    return stat(p, &s) == 0 && S_ISDIR(s.st_mode);
}
int exists(const char *p) {
    struct stat s;
    return lstat(p, &s) == 0;
}
void mkpar(const char *path) {
    char *p = xs(path);
    for (char *q = p + 1; *q; q++)
        if (*q == '/') {
            *q = 0;
            mkdir(p, 0777);
            *q = '/';
        }
    free(p);
}
void rmpar(const char *path) {
    char *p = xs(path), *s;
    while ((s = strrchr(p, '/'))) {
        *s = 0;
        if (rmdir(p) != 0)
            break;
    }
    free(p);
}
char *rd(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    Buf b = {0};
    char t[65536];
    size_t n;
    while ((n = fread(t, 1, sizeof t, f)) > 0)
        bp(&b, t, n);
    if (ferror(f)) {
        fclose(f);
        free(b.d);
        errno = EIO;
        return NULL;
    }
    fclose(f);
    if (!b.d) {
        b.d = xm(1);
        b.d[0] = 0;
    }
    if (len)
        *len = b.n;
    return b.d;
}
/* atomic: write a temp file next to the target, flush it to disk, then rename over the target.
 * A crash or power cut leaves either the old file or the new one, never a half-written one. */
/* the temp file lives next to the target and is made with mkstemp: O_EXCL, so it can never follow a link somebody planted, and its name cannot be guessed */
static FILE *tmp_open(const char *path, char **tmp) {
    const char *sl = strrchr(path, '/');
    *tmp = sl ? fmt("%.*s/.bio-tmp-XXXXXX", (int)(sl - path), path) : xs(".bio-tmp-XXXXXX");
    int fd = mkstemp(*tmp);
    if (fd < 0)
        die("cannot write %s", path);
    FILE *f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        unlink(*tmp);
        die("cannot write %s", path);
    }
    return f;
}
void wr(const char *path, const void *d, size_t n, int mode) {
    mkpar(path);
    char *tmp;
    FILE *f = tmp_open(path, &tmp);
    if (n && fwrite(d, 1, n, f) != n) {
        fclose(f);
        unlink(tmp);
        die("write failed for %s (disk full?)", path);
    }
    int inside =
        !strncmp(path, ".bio/", 5); /* bio's own store is always flushed; working files are not (speed) */
    if (fflush(f) != 0 || (inside && fsync(fileno(f)) != 0)) {
        fclose(f);
        unlink(tmp);
        die("write failed for %s", path);
    }
    if (fclose(f) != 0) {
        unlink(tmp);
        die("write failed for %s", path);
    }
    chmod(tmp, mode);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        die("cannot write %s", path);
    }
    free(tmp);
}
void wrs(const char *path, const char *s) {
    wr(path, s, strlen(s), 0644);
}
/* same as wr(), but the data comes from another file and is copied in chunks (big files never sit in memory) */
/* files in the working folder get what a normal program would get: 0666 or 0777 minus the user's umask (not a fixed 0644/0755) */
static mode_t cur_umask(void) {
    static int got;
    static mode_t u;
    if (!got) {
        u = umask(0);
        umask(u);
        got = 1;
    }
    return u;
}
int wt_mode(int gitmode) {
    return (gitmode == 100755 ? 0777 : 0666) & ~cur_umask();
}
void copy_atomic(const char *src, const char *path, int mode) {
    mkpar(path);
    char *tmp;
    FILE *o = tmp_open(path, &tmp);
    FILE *f = fopen(src, "rb");
    if (!f) {
        fclose(o);
        unlink(tmp);
        die("cannot read %s", src);
    }
    static char cbuf[65536];
    size_t n;
    while ((n = fread(cbuf, 1, sizeof cbuf, f)) > 0)
        if (fwrite(cbuf, 1, n, o) != n) {
            fclose(f);
            fclose(o);
            unlink(tmp);
            die("write failed for %s (disk full?)", path);
        }
    fclose(f);
    if (fclose(o) != 0) {
        unlink(tmp);
        die("write failed for %s (disk full?)", path);
    }
    chmod(tmp, mode);
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        die("cannot write %s", path);
    }
    free(tmp);
}
char *readline(const char *path) {
    size_t n;
    char *d = rd(path, &n);
    if (!d)
        return NULL;
    while (n && (d[n - 1] == '\n' || d[n - 1] == '\r'))
        d[--n] = 0;
    return d;
}
char *join(char **a, int n) {
    Buf b = {0};
    for (int i = 0; i < n; i++) {
        if (i)
            bs(&b, " ");
        bs(&b, a[i]);
    }
    if (!b.d)
        b.d = xs("");
    return b.d;
}
char *shq(const char *s) {
    Buf b = {0};
    bs(&b, "'");
    for (; *s; s++) {
        if (*s == '\'')
            bs(&b, "'\\''");
        else
            bp(&b, s, 1);
    }
    bs(&b, "'");
    return b.d;
}
