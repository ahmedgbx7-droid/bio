/* bio - simple version control that speaks git.  v0.5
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
# if __has_include(<sys/file.h>) && !defined(BIO_NO_FLOCK)   /* -DBIO_NO_FLOCK tests the pid-file fallback */
#  include <sys/file.h>
#  define BIO_HAVE_FLOCK 1
# endif
#endif

#define VERSION "0.5"
#define PF(a, b) __attribute__((format(printf, a, b)))
#define BIG_FILE (4u << 20)   /* files bigger than this are streamed, never loaded whole */

/* ================= utils ================= */
/* E10: optional Arabic UI via BIO_LANG=ar (English default) */
static int ar_lang(void) { const char *l = getenv("BIO_LANG"); return l && (!strcmp(l, "ar") || !strncmp(l, "ar_", 3)); }
static const char *tr(const char *en) {
    if (!ar_lang()) return en;
    if (!strcmp(en, "everything saved")) return "كل حاجة محفوظة";
    if (!strcmp(en, "nothing to save: everything is already saved")) return "مفيش حاجة تتسجل: كل حاجة محفوظة";
    if (!strcmp(en, "no changes")) return "مفيش تغييرات";
    if (!strcmp(en, "nothing saved yet")) return "لسه مفيش نسخ محفوظة";
    if (!strcmp(en, "already up to date")) return "بالفعل محدّث";
    if (!strcmp(en, "already a bio folder")) return "ده فولدر bio بالفعل";
    if (!strcmp(en, "nothing logged yet")) return "لسه مفيش حاجة مسجلة";
    if (!strcmp(en, "nothing to undo")) return "مفيش حاجة تتراجع عنها";
    if (!strcmp(en, "restored what undo threw away")) return "رجّعت اللي التراجع كان رماه";
    if (!strcmp(en, "no branches yet (save something first)")) return "لسه مفيش فروع (احفظ حاجة الأول)";
    if (!strcmp(en, "already there")) return "إنت فيه بالفعل";
    if (!strcmp(en, "undone. Changed your mind?  bio redo")) return "اتراجع. غيرت رأيك؟  bio redo";
    if (!strcmp(en, "git mirror off")) return "نسخة git الموازية اتقفلت";
    if (!strcmp(en, "git mirror on")) return "نسخة git الموازية اشتغلت";
    if (!strcmp(en, "no checkpoints")) return "مفيش نقاط حفظ";
    if (!strcmp(en, "nothing to settle")) return "مفيش حاجة تتحسم";
    return en;
}
PF(1, 2) static void die(const char *f, ...) {
    va_list a; va_start(a, f);
    fprintf(stderr, "bio: "); vfprintf(stderr, f, a); fputc('\n', stderr);
    va_end(a); exit(1);
}
/* silence strtok deprecation noise on Android clang */
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
static void *xm(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory"); return p; }
static void *xr(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) die("out of memory"); return p; }
static char *xs(const char *s) { size_t n = strlen(s); char *p = xm(n + 1); memcpy(p, s, n + 1); return p; }
PF(1, 2) static char *fmt(const char *f, ...) {
    va_list a; va_start(a, f); char *p = NULL;
    if (vasprintf(&p, f, a) < 0) die("out of memory");
    va_end(a); return p;
}

typedef struct { char *d; size_t n, c; } Buf;
static void bp(Buf *b, const void *p, size_t n) {
    if (b->n + n + 1 > b->c) { b->c = (b->n + n + 1) * 2; b->d = xr(b->d, b->c); }
    if (n) memcpy(b->d + b->n, p, n);
    b->n += n; b->d[b->n] = 0;
}
static void bs(Buf *b, const char *s) { bp(b, s, strlen(s)); }
PF(2, 3) static void bf(Buf *b, const char *f, ...) {
    va_list a; va_start(a, f); char *p = NULL;
    if (vasprintf(&p, f, a) < 0) die("out of memory");
    va_end(a); bs(b, p); free(p);
}

static int isdir(const char *p) { struct stat s; return stat(p, &s) == 0 && S_ISDIR(s.st_mode); }
static int exists(const char *p) { struct stat s; return lstat(p, &s) == 0; }
static void mkpar(const char *path) {
    char *p = xs(path);
    for (char *q = p + 1; *q; q++) if (*q == '/') { *q = 0; mkdir(p, 0777); *q = '/'; }
    free(p);
}
static void rmpar(const char *path) {
    char *p = xs(path), *s;
    while ((s = strrchr(p, '/'))) { *s = 0; if (rmdir(p) != 0) break; }
    free(p);
}
static char *rd(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    Buf b = {0}; char t[65536]; size_t n;
    while ((n = fread(t, 1, sizeof t, f)) > 0) bp(&b, t, n);
    if (ferror(f)) { fclose(f); free(b.d); errno = EIO; return NULL; }
    fclose(f);
    if (!b.d) { b.d = xm(1); b.d[0] = 0; }
    if (len) *len = b.n;
    return b.d;
}
/* atomic: write a temp file next to the target, flush it to disk, then rename over the target.
 * A crash or power cut leaves either the old file or the new one, never a half-written one. */
/* the temp file lives next to the target and is made with mkstemp: O_EXCL, so it can never follow a link somebody planted, and its name cannot be guessed */
static FILE *tmp_open(const char *path, char **tmp) {
    const char *sl = strrchr(path, '/');
    *tmp = sl ? fmt("%.*s/.bio-tmp-XXXXXX", (int)(sl - path), path) : xs(".bio-tmp-XXXXXX");
    int fd = mkstemp(*tmp); if (fd < 0) die("cannot write %s", path);
    FILE *f = fdopen(fd, "wb"); if (!f) { close(fd); unlink(*tmp); die("cannot write %s", path); }
    return f;
}
static void wr(const char *path, const void *d, size_t n, int mode) {
    mkpar(path);
    char *tmp; FILE *f = tmp_open(path, &tmp);
    if (n && fwrite(d, 1, n, f) != n) { fclose(f); unlink(tmp); die("write failed for %s (disk full?)", path); }
    int inside = !strncmp(path, ".bio/", 5);          /* bio's own store is always flushed; working files are not (speed) */
    if (fflush(f) != 0 || (inside && fsync(fileno(f)) != 0)) { fclose(f); unlink(tmp); die("write failed for %s", path); }
    if (fclose(f) != 0) { unlink(tmp); die("write failed for %s", path); }
    chmod(tmp, mode);
    if (rename(tmp, path) != 0) { unlink(tmp); die("cannot write %s", path); }
    free(tmp);
}
static void wrs(const char *path, const char *s) { wr(path, s, strlen(s), 0644); }
/* same as wr(), but the data comes from another file and is copied in chunks (big files never sit in memory) */
/* files in the working folder get what a normal program would get: 0666 or 0777 minus the user's umask (not a fixed 0644/0755) */
static mode_t cur_umask(void) { static int got; static mode_t u; if (!got) { u = umask(0); umask(u); got = 1; } return u; }
static int wt_mode(int gitmode) { return (gitmode == 100755 ? 0777 : 0666) & ~cur_umask(); }
static void copy_atomic(const char *src, const char *path, int mode) {
    mkpar(path);
    char *tmp; FILE *o = tmp_open(path, &tmp);
    FILE *f = fopen(src, "rb"); if (!f) { fclose(o); unlink(tmp); die("cannot read %s", src); }
    static char cbuf[65536]; size_t n;
    while ((n = fread(cbuf, 1, sizeof cbuf, f)) > 0)
        if (fwrite(cbuf, 1, n, o) != n) { fclose(f); fclose(o); unlink(tmp); die("write failed for %s (disk full?)", path); }
    fclose(f);
    if (fclose(o) != 0) { unlink(tmp); die("write failed for %s (disk full?)", path); }
    chmod(tmp, mode);
    if (rename(tmp, path) != 0) { unlink(tmp); die("cannot write %s", path); }
    free(tmp);
}
static char *readline(const char *path) {
    size_t n; char *d = rd(path, &n); if (!d) return NULL;
    while (n && (d[n - 1] == '\n' || d[n - 1] == '\r')) d[--n] = 0;
    return d;
}
static char *join(char **a, int n) {
    Buf b = {0};
    for (int i = 0; i < n; i++) { if (i) bs(&b, " "); bs(&b, a[i]); }
    if (!b.d) b.d = xs("");
    return b.d;
}
static char *shq(const char *s) {
    Buf b = {0}; bs(&b, "'");
    for (; *s; s++) { if (*s == '\'') bs(&b, "'\\''"); else bp(&b, s, 1); }
    bs(&b, "'"); return b.d;
}

/* ================= hashing ================= */
static const uint32_t K256[64] = {
0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void s256blk(uint32_t *h, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, hh, t1, t2; int i;
    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
    for (; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; hh = h[7];
    for (i = 0; i < 64; i++) {
        t1 = hh + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
static void sha256(const void *d, size_t n, uint8_t o[32]) {
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    const uint8_t *p = d; size_t i = 0;
    for (; i + 64 <= n; i += 64) s256blk(h, p + i);
    uint8_t t[128] = {0}; size_t r = n - i; if (r) memcpy(t, p + i, r);
    t[r] = 0x80; size_t tl = r < 56 ? 64 : 128; uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = bits >> (8 * k);
    s256blk(h, t); if (tl == 128) s256blk(h, t + 64);
    for (int k = 0; k < 8; k++) { o[4*k] = h[k] >> 24; o[4*k+1] = h[k] >> 16; o[4*k+2] = h[k] >> 8; o[4*k+3] = h[k]; }
}
static void s1blk(uint32_t *h, const uint8_t *p) {
    uint32_t w[80], a, b, c, d, e, f, k, t; int i;
    for (i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8 | p[4*i+3];
    for (; i < 80; i++) { t = w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16]; w[i] = (t << 1) | (t >> 31); }
    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for (i = 0; i < 80; i++) {
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        t = ((a << 5) | (a >> 27)) + f + e + k + w[i];
        e = d; d = c; c = (b << 30) | (b >> 2); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
static void sha1(const void *d, size_t n, uint8_t o[20]) {
    uint32_t h[5] = {0x67452301,0xEFCDAB89,0x98BADCFE,0x10325476,0xC3D2E1F0};
    const uint8_t *p = d; size_t i = 0;
    for (; i + 64 <= n; i += 64) s1blk(h, p + i);
    uint8_t t[128] = {0}; size_t r = n - i; if (r) memcpy(t, p + i, r);
    t[r] = 0x80; size_t tl = r < 56 ? 64 : 128; uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = bits >> (8 * k);
    s1blk(h, t); if (tl == 128) s1blk(h, t + 64);
    for (int k = 0; k < 5; k++) { o[4*k] = h[k] >> 24; o[4*k+1] = h[k] >> 16; o[4*k+2] = h[k] >> 8; o[4*k+3] = h[k]; }
}
typedef struct { uint32_t h[5]; uint8_t b[64]; size_t bl; uint64_t n; } S1;
static void s1_init(S1 *s) { static const uint32_t i0[5] = {0x67452301,0xEFCDAB89,0x98BADCFE,0x10325476,0xC3D2E1F0}; memcpy(s->h, i0, sizeof i0); s->bl = 0; s->n = 0; }
static void s1_add(S1 *s, const void *d, size_t n) {
    const uint8_t *p = d; s->n += n;
    if (s->bl) {
        size_t t = 64 - s->bl; if (t > n) t = n;
        memcpy(s->b + s->bl, p, t); s->bl += t; p += t; n -= t;
        if (s->bl == 64) { s1blk(s->h, s->b); s->bl = 0; }
    }
    for (; n >= 64; p += 64, n -= 64) s1blk(s->h, p);
    if (n) { memcpy(s->b, p, n); s->bl = n; }
}
static void s1_end(S1 *s, uint8_t o[20]) {
    uint8_t t[128] = {0}; size_t r = s->bl; memcpy(t, s->b, r);
    t[r] = 0x80; size_t tl = r < 56 ? 64 : 128; uint64_t bits = s->n * 8;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = bits >> (8 * k);
    s1blk(s->h, t); if (tl == 128) s1blk(s->h, t + 64);
    for (int k = 0; k < 5; k++) { o[4*k] = s->h[k] >> 24; o[4*k+1] = s->h[k] >> 16; o[4*k+2] = s->h[k] >> 8; o[4*k+3] = s->h[k]; }
}
static void tohex(const uint8_t *o, int n, char *out) {
    static const char *x = "0123456789abcdef";
    for (int i = 0; i < n; i++) { out[2*i] = x[o[i] >> 4]; out[2*i+1] = x[o[i] & 15]; }
    out[2*n] = 0;
}
static int hexval(int c) { return isdigit(c) ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1; }
static void hex2raw(const char *h, uint8_t *o, int n) { for (int i = 0; i < n; i++) o[i] = hexval(h[2*i]) * 16 + hexval(h[2*i+1]); }
static void hashhex(const void *d, size_t n, char h[65]) { uint8_t o[32]; sha256(d, n, o); tohex(o, 32, h); }
/* every id read from a file or from git is checked with these before it is used in a path, a buffer or a command */
static int hex_len(const char *s, size_t want) { if (strlen(s) != want) return 0; for (; *s; s++) if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return 0; return 1; }
static int is_id(const char *s) { return s && hex_len(s, 64); }
static int is_sha1(const char *s);
typedef struct { uint32_t h[8]; uint8_t b[64]; size_t bl; uint64_t n; } S256;
static void s256_init(S256 *s) {
    static const uint32_t i0[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(s->h, i0, sizeof i0); s->bl = 0; s->n = 0;
}
static void s256_add(S256 *s, const void *d, size_t n) {
    const uint8_t *p = d; s->n += n;
    if (s->bl) {
        size_t t = 64 - s->bl; if (t > n) t = n;
        memcpy(s->b + s->bl, p, t); s->bl += t; p += t; n -= t;
        if (s->bl == 64) { s256blk(s->h, s->b); s->bl = 0; }
    }
    for (; n >= 64; p += 64, n -= 64) s256blk(s->h, p);
    if (n) { memcpy(s->b, p, n); s->bl = n; }
}
static void s256_end(S256 *s, char hex[65]) {
    uint8_t t[128] = {0}, o[32]; size_t r = s->bl; memcpy(t, s->b, r);
    t[r] = 0x80; size_t tl = r < 56 ? 64 : 128; uint64_t bits = s->n * 8;
    for (int k = 0; k < 8; k++) t[tl - 1 - k] = bits >> (8 * k);
    s256blk(s->h, t); if (tl == 128) s256blk(s->h, t + 64);
    for (int k = 0; k < 8; k++) { o[4*k] = s->h[k] >> 24; o[4*k+1] = s->h[k] >> 16; o[4*k+2] = s->h[k] >> 8; o[4*k+3] = s->h[k]; }
    tohex(o, 32, hex);
}

/* ================= processes ================= */
static char origcwd[PATH_MAX], root[PATH_MAX];
static int cap_rc;
static int have_git(void) { static int g = -1; if (g < 0) g = system("git --version >/dev/null 2>&1") == 0; return g; }
PF(2, 3) static char *cap(size_t *len, const char *f, ...) {
    va_list a; va_start(a, f); char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0) die("out of memory");
    va_end(a);
    FILE *p = popen(cmd, "r"); Buf b = {0};
    if (p) {
        char t[65536]; size_t n;
        while ((n = fread(t, 1, sizeof t, p)) > 0) bp(&b, t, n);
        int st = pclose(p); cap_rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    } else cap_rc = -1;
    free(cmd);
    if (!b.d) { b.d = xm(1); b.d[0] = 0; }
    if (len) *len = b.n;
    return b.d;
}
PF(1, 2) static int run(const char *f, ...) {
    va_list a; va_start(a, f); char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0) die("out of memory");
    va_end(a);
    int st = system(cmd); free(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
static void trim(char *s) { size_t n = strlen(s); while (n && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ')) s[--n] = 0; }

/* ================= object store ================= */
/* out must hold 200 bytes. A malformed id never reaches the path: it becomes a name that does not exist. */
static void obj_path(const char *h, char *out) {
    if (!is_id(h)) { snprintf(out, 200, ".bio/obj/invalid-id"); return; }
    snprintf(out, 200, ".bio/obj/%.2s/%s", h, h + 2);
}
static void put(const void *d, size_t n, char h[65]) {
    hashhex(d, n, h); char p[200]; obj_path(h, p);
    if (!exists(p)) wr(p, d, n, 0444);
}
static char *get(const char *h, size_t *n) {
    char p[200]; size_t tn; if (!n) n = &tn;
    obj_path(h, p); char *d = rd(p, n);
    if (!d) die("missing object %.64s (damaged repository?)", h);
    char got[65]; hashhex(d, *n, got);
    if (strcmp(got, h)) die("object %.64s is damaged (check with: bio verify)", h);
    return d;
}
/* hash a file without loading it; with store=1 it is also saved as an object in the same pass. returns 0 when it cannot be read */
static int put_stream(const char *path, int store, char h[65]) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    S256 s; s256_init(&s); char tmp[64] = ""; FILE *o = NULL;
    if (store) {
        snprintf(tmp, sizeof tmp, ".bio/obj/.tmp-%ld", (long)getpid());
        o = fopen(tmp, "wb"); if (!o) { fclose(f); die("cannot write %s", tmp); }
    }
    static char sbuf[65536]; size_t n;
    while ((n = fread(sbuf, 1, sizeof sbuf, f)) > 0) {
        s256_add(&s, sbuf, n);
        if (o && fwrite(sbuf, 1, n, o) != n) { fclose(o); fclose(f); unlink(tmp); die("write failed (disk full?)"); }
    }
    int bad = ferror(f); fclose(f); s256_end(&s, h);
    if (o) {
        if (fflush(o) != 0 || fsync(fileno(o)) != 0) bad = 1;
        fclose(o);
        if (bad) { unlink(tmp); return 0; }
        char p[200]; obj_path(h, p);
        if (exists(p)) unlink(tmp);
        else { mkpar(p); chmod(tmp, 0444); if (rename(tmp, p) != 0) { unlink(tmp); die("cannot write %s", p); } }
    }
    return !bad;
}
/* the id maps hold bio ids (64 hex) and git ids (40 hex): b2g maps 64 -> 40, g2b maps 40 -> 64; anything else is ignored */
static int map_get(const char *dir, const char *k, char *out) {
    int b2g = !strcmp(dir, "b2g");
    if (!hex_len(k, b2g ? 64 : 40)) return 0;
    char *p = fmt(".bio/map/%s/%s", dir, k); char *r = readline(p); free(p);
    if (!r) return 0;
    if (!hex_len(r, b2g ? 40 : 64)) { free(r); return 0; }
    memcpy(out, r, strlen(r) + 1); free(r); return 1;
}
static void map_set(const char *dir, const char *k, const char *v) {
    int b2g = !strcmp(dir, "b2g");
    if (!hex_len(k, b2g ? 64 : 40) || !hex_len(v, b2g ? 40 : 64)) return;
    char *p = fmt(".bio/map/%s/%s", dir, k); char *s = fmt("%s\n", v); wrs(p, s); free(p); free(s);
}
static void map_pair(const char *bio, const char *gitsha) { map_set("b2g", bio, gitsha); map_set("g2b", gitsha, bio); }

/* in-memory g2b during bulk import: avoids one map file + one process per object */
typedef struct { char (*g)[41]; char (*b)[65]; char *used; int n, c; } GMap;
static GMap *g2b_mem;
static unsigned gmap_h(const char *s) { unsigned h = 5381; while (*s) h = h * 33 + (unsigned char)*s++; return h; }
static int gmap_get(GMap *m, const char *g, char *out) {
    if (!m || !m->c) return 0;
    unsigned i = gmap_h(g) & (m->c - 1);
    while (m->used[i]) { if (!strcmp(m->g[i], g)) { memcpy(out, m->b[i], 65); return 1; } i = (i + 1) & (m->c - 1); }
    return 0;
}
static void gmap_set(GMap *m, const char *g, const char *b) {
    if (!m) return;
    if (m->n * 2 >= m->c) {
        GMap o = *m; m->c = m->c ? m->c * 2 : 256; m->n = 0;
        m->g = xm(m->c * 41); m->b = xm(m->c * 65); m->used = xm(m->c); memset(m->used, 0, m->c);
        for (int i = 0; i < o.c; i++) if (o.used[i]) gmap_set(m, o.g[i], o.b[i]);
        free(o.g); free(o.b); free(o.used);
    }
    unsigned i = gmap_h(g) & (m->c - 1);
    while (m->used[i]) { if (!strcmp(m->g[i], g)) { memcpy(m->b[i], b, 65); return; } i = (i + 1) & (m->c - 1); }
    m->used[i] = 1; snprintf(m->g[i], 41, "%s", g); snprintf(m->b[i], 65, "%s", b); m->n++;
}
static void gmap_free(GMap *m) { if (!m) return; free(m->g); free(m->b); free(m->used); free(m); }
static int g2b_get(const char *g, char *out) {
    if (g2b_mem && gmap_get(g2b_mem, g, out)) return 1;
    return map_get("g2b", g, out);
}
static void g2b_set(const char *g, const char *b) {
    if (g2b_mem) gmap_set(g2b_mem, g, b);
    map_set("g2b", g, b);
    map_set("b2g", b, g);
}

/* ================= sets ================= */
typedef struct { char (*k)[65]; char *used; int n, c; } Set;
static unsigned hstr(const char *s) { unsigned h = 5381; while (*s) h = h * 33 + (unsigned char)*s++; return h; }
static int sadd(Set *s, const char *k) {
    if (s->n * 2 >= s->c) {
        Set o = *s; s->c = s->c ? s->c * 2 : 256; s->n = 0;
        s->k = xm(s->c * 65); s->used = xm(s->c); memset(s->used, 0, s->c);
        for (int i = 0; i < o.c; i++) if (o.used[i]) sadd(s, o.k[i]);
        free(o.k); free(o.used);
    }
    unsigned i = hstr(k) & (s->c - 1);
    while (s->used[i]) { if (!strcmp(s->k[i], k)) return 0; i = (i + 1) & (s->c - 1); }
    s->used[i] = 1; snprintf(s->k[i], 65, "%s", k); s->n++; return 1;
}
static int shas(Set *s, const char *k) {
    if (!s->c) return 0;
    unsigned i = hstr(k) & (s->c - 1);
    while (s->used[i]) { if (!strcmp(s->k[i], k)) return 1; i = (i + 1) & (s->c - 1); }
    return 0;
}

/* ================= manifests (a snapshot = flat list of files) ================= */
typedef struct { char *path; int mode; char h[65]; } Ent;
typedef struct { Ent *e; int n, c; } Man;
typedef struct { char c; char *p; } Chg;
/* a path that comes from a repository must stay inside the folder and away from bio's and git's own data */
static int safe_rel(const char *p) {
    if (!*p || p[0] == '/') return 0;
    for (const char *s = p; ; ) {
        const char *e = strchr(s, '/'); size_t l = e ? (size_t)(e - s) : strlen(s);
        if (!l || (l == 1 && s[0] == '.') || (l == 2 && s[0] == '.' && s[1] == '.')) return 0;
        if (l == 4 && (!strncasecmp(s, ".bio", 4) || !strncasecmp(s, ".git", 4))) return 0;
        if (l >= 9 && !strncmp(s, ".bio-tmp-", 9)) return 0;      /* bio's own temp files: a repository must never ship one */
        if (!e) break;
        s = e + 1;
    }
    return 1;
}
static int unsafe_seen;
static void madd(Man *m, const char *path, int mode, const char *h) {
    if (!safe_rel(path)) { if (unsafe_seen++ < 5) fprintf(stderr, "bio: ignoring unsafe path '%s' (it points into .bio/.git or uses '..')\n", path); return; }
    if (!(mode == 100644 || mode == 100755 || mode == 120000 || mode == 160000) || !(mode == 160000 ? is_sha1(h) : is_id(h))) {
        if (unsafe_seen++ < 5) fprintf(stderr, "bio: ignoring damaged entry '%s'\n", path);
        return;
    }
    if (m->n == m->c) { m->c = m->c ? m->c * 2 : 64; m->e = xr(m->e, m->c * sizeof(Ent)); }
    m->e[m->n].path = xs(path); m->e[m->n].mode = mode; memcpy(m->e[m->n].h, h, strlen(h) + 1); m->n++;
}
static int ecmp(const void *a, const void *b) { return strcmp(((const Ent *)a)->path, ((const Ent *)b)->path); }
static void msort(Man *m) { if (m->n) qsort(m->e, m->n, sizeof(Ent), ecmp); }
static Ent *mfind(Man *m, const char *p) {
    int lo = 0, hi = m->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, c = strcmp(p, m->e[mid].path);
        if (!c) return &m->e[mid];
        if (c < 0) hi = mid - 1; else lo = mid + 1;
    }
    return NULL;
}
static void mser(Man *m, Buf *b) {
    for (int i = 0; i < m->n; i++) {
        bf(b, "%d %s ", m->e[i].mode, m->e[i].h);
        for (const char *p = m->e[i].path; *p; p++) {
            if (*p == '\n') bs(b, "\\n"); else if (*p == '\\') bs(b, "\\\\"); else bp(b, p, 1);
        }
        bs(b, "\n");
    }
}
static void unesc(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] == 'n') { *o++ = '\n'; s++; }
        else if (s[0] == '\\' && s[1] == '\\') { *o++ = '\\'; s++; }
        else *o++ = *s;
    }
    *o = 0;
}
static void mparse(char *d, Man *m) {
    char *sv;
    for (char *l = strtok_r(d, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        char *sp = strchr(l, ' '); if (!sp) continue;
        char *h = sp + 1, *sp2 = strchr(h, ' '); if (!sp2) continue;
        *sp2 = 0; unesc(sp2 + 1); madd(m, sp2 + 1, atoi(l), h);
    }
    msort(m);
}
static int mdiff(Man *a, Man *b, Chg **out) {
    Chg *r = NULL; int n = 0, i = 0, j = 0;
    while (i < a->n || j < b->n) {
        int c = i >= a->n ? 1 : j >= b->n ? -1 : strcmp(a->e[i].path, b->e[j].path);
        char t = 0; const char *p;
        if (c < 0) { t = 'D'; p = a->e[i].path; i++; }
        else if (c > 0) { t = 'A'; p = b->e[j].path; j++; }
        else {
            if (strcmp(a->e[i].h, b->e[j].h) || a->e[i].mode != b->e[j].mode) t = 'M';
            p = a->e[i].path; i++; j++;
        }
        if (t) { r = xr(r, (n + 1) * sizeof(Chg)); r[n].c = t; r[n].p = (char *)p; n++; }
    }
    *out = r; return n;
}

/* ================= commits ================= */
typedef struct { char tree[65]; char par[16][65]; int np; char *author; char *committer; long ts; char *msg; } Cm;
static void rcm(const char *h, Cm *c) {
    size_t n; char *d = get(h, &n); memset(c, 0, sizeof *c);
    char *p = d;
    while (*p && *p != '\n') {
        char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        size_t l = e - p;
        if (!strncmp(p, "tree ", 5) && l >= 69) { char t[65]; memcpy(t, p + 5, 64); t[64] = 0; if (is_id(t)) memcpy(c->tree, t, 65); }
        else if (!strncmp(p, "parent ", 7) && l >= 71 && c->np < 16) { char t[65]; memcpy(t, p + 7, 64); t[64] = 0; if (is_id(t)) memcpy(c->par[c->np++], t, 65); }
        else if (!strncmp(p, "author ", 7)) { c->author = xm(l); memcpy(c->author, p + 7, l - 7); c->author[l - 7] = 0; }
        else if (!strncmp(p, "committer ", 10)) { c->committer = xm(l); memcpy(c->committer, p + 10, l - 10); c->committer[l - 10] = 0; }
        p = *e ? e + 1 : e;
    }
    if (*p == '\n') p++;
    c->msg = xs(p);
    if (!c->author) c->author = xs("bio user <bio@localhost> 0 +0000");
    if (c->author) {
        char *t = xs(c->author), *s = strrchr(t, ' ');
        if (s) { *s = 0; s = strrchr(t, ' '); if (s) c->ts = atol(s + 1); }
        free(t);
    }
}
static void mload_tree(const char *t, Man *m) { size_t n; char *d = get(t, &n); mparse(d, m); }
static void mload(const char *commit, Man *m) {
    if (!commit) return;
    Cm c; rcm(commit, &c); mload_tree(c.tree, m);
}
static const char *home_dir(void);
/* names and e-mails end up in commit headers: no line breaks, control characters or < > (they could forge extra header lines) */
static char *clean_ident(const char *s) { char *r = xs(s), *o = r; for (const char *p = s; *p; p++) if ((unsigned char)*p >= 32 && *p != '<' && *p != '>') *o++ = *p; *o = 0; return r; }
static char *ident(void) {
    static char *id; if (id) return id;
    const char *h = home_dir(); char *p = fmt("%s/.bioconfig", h ? h : "."), *nm = NULL, *em = NULL;
    char *d = rd(p, NULL);
    if (d) { char *nl = strchr(d, '\n'); if (nl) { *nl = 0; nm = d; em = nl + 1; char *e2 = strchr(em, '\n'); if (e2) *e2 = 0; } }
    if ((!nm || !*nm) && have_git()) {
        char *x = cap(NULL, "git config user.name 2>/dev/null"), *y = cap(NULL, "git config user.email 2>/dev/null");
        trim(x); trim(y); if (*x && *y) { nm = x; em = y; }
    }
    if (!nm || !*nm) { nm = "bio user"; em = "bio@localhost"; }
    id = fmt("%s <%s>", clean_ident(nm), clean_ident(em)); return id;
}
static char *who_line(int committer) {
    const char *n = getenv(committer ? "GIT_COMMITTER_NAME" : "GIT_AUTHOR_NAME"), *e = getenv(committer ? "GIT_COMMITTER_EMAIL" : "GIT_AUTHOR_EMAIL");
    if (n && e && *n && *e) return fmt("%s <%s>", clean_ident(n), clean_ident(e));
    return ident();
}
static void tzstr(char out[16]) {
    time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm); long off = tm.tm_gmtoff / 60, a = off < 0 ? -off : off;
    snprintf(out, 16, "%c%02d%02d", off < 0 ? '-' : '+', (int)((a / 60) % 100), (int)(a % 60));
}
static void mkcommit(const char *tree, char **par, int np, const char *msg, char out[65]) {
    Buf b = {0}; bf(&b, "tree %s\n", tree); char tz[16]; tzstr(tz); long now = (long)time(NULL);
    for (int i = 0; i < np; i++) bf(&b, "parent %s\n", par[i]);
    bf(&b, "author %s %ld %s\ncommitter %s %ld %s\n\n%s\n", who_line(0), now, tz, who_line(1), now, tz, msg);
    put(b.d, b.n, out);
}

/* ================= refs & HEAD ================= */
static int valid_name(const char *s) {
    size_t sl = strlen(s);
    if (!sl || sl > 200 || s[0] == '-' || s[0] == '/' || s[0] == '.' || s[sl - 1] == '/' || s[sl - 1] == '.' || strstr(s, "..") || strstr(s, "//") ||
        strstr(s, "/.") || strstr(s, "@{") || !strcmp(s, "@") || (sl > 5 && !strcmp(s + sl - 5, ".lock"))) return 0;
    for (; *s; s++) if ((unsigned char)*s < 33 || (unsigned char)*s == 127 || strchr("~^:?*[\\", *s)) return 0;   /* space, control chars and DEL */
    return 1;
}
/* a branch is a file under .bio/refs, so "a" and "a/b" cannot both exist (a file cannot also be a folder).
 * Returns the name of the branch in the way (a prefix of name, or name itself when branches called name/... exist), else NULL. */
static char *ref_conflict(const char *name) {
    char *p;
    for (const char *sl = strchr(name, '/'); sl; sl = strchr(sl + 1, '/')) {
        char *pre = fmt("%.*s", (int)(sl - name), name); p = fmt(".bio/refs/%s", pre);
        struct stat st; if (!lstat(p, &st) && S_ISREG(st.st_mode)) { free(p); return pre; }
        free(p); free(pre);
    }
    p = fmt(".bio/refs/%s", name); int d = isdir(p); free(p);
    return d ? fmt("%s/...", name) : NULL;
}
static void ref_conflict_die(const char *name) {
    char *c = ref_conflict(name);
    if (c) die("cannot create branch '%s': '%s' is already a branch name in the way (a name cannot also be a folder of other names). Pick another name", name, c);
}
static char *ref_get(const char *name) {
    if (!valid_name(name)) return NULL;
    char *p = fmt(".bio/refs/%s", name), *r = readline(p); free(p);
    if (r && !is_id(r)) r = NULL;
    return r;
}
/* ---- .bio/reflog: append-only history of every branch and HEAD move: "<time> <action> <branch|HEAD> <old|-> <new|->" ---- */
static const char *rl_action = "ref";   /* the command that is making the change (set in main) */
static void reflog_add(const char *branch, const char *old, const char *nw) {
    if (!isdir(".bio")) return;
    char act[40]; snprintf(act, sizeof act, "%s", rl_action);
    for (char *q = act; *q; q++) if ((unsigned char)*q <= 32 || *q == 127) *q = '_';
    int fd = open(".bio/reflog", O_WRONLY | O_APPEND | O_CREAT, 0644); if (fd < 0) return;   /* the log must never stop real work */
    char line[400]; int n = snprintf(line, sizeof line, "%ld %s %s %s %s\n", (long)time(NULL), act, branch, old ? old : "-", nw ? nw : "-");
    if (n > 0 && n < (int)sizeof line && write(fd, line, (size_t)n) < 0) { /* ignore */ }
    fsync(fd); close(fd);
}
static char *ref_get(const char *name);
static void ref_set(const char *name, const char *h) {
    if (!valid_name(name) || !is_id(h)) die("bad branch name or version id");
    char *old = ref_get(name); if (!old || strcmp(old, h)) reflog_add(name, old, h);
    char *p = fmt(".bio/refs/%s", name), *s = fmt("%s\n", h); wrs(p, s); free(p); free(s);
}
static char *head_raw(void) { return readline(".bio/HEAD"); }
static char *cur_branch(void) { char *h = head_raw(); return (h && !strncmp(h, "ref: ", 5) && valid_name(h + 5)) ? h + 5 : NULL; }
static char *head_commit(void) {
    char *h = head_raw(); if (!h) return NULL;
    if (!strncmp(h, "ref: ", 5)) return ref_get(h + 5);
    return is_id(h) ? h : NULL;
}
static char *head_word(void) { char *h = head_raw(); if (h && !strncmp(h, "ref: ", 5)) return fmt("ref:%s", h + 5); return h ? xs(h) : NULL; }
static void set_head_branch(const char *n) {
    char *old = head_word(), *nw = fmt("ref:%s", n); if (!old || strcmp(old, nw)) reflog_add("HEAD", old, nw);
    char *s = fmt("ref: %s\n", n); wrs(".bio/HEAD", s); free(s); free(old); free(nw);
}
static void set_head_commit(const char *h) {
    char *old = head_word(); if (!old || strcmp(old, h)) reflog_add("HEAD", old, h);
    char *s = fmt("%s\n", h); wrs(".bio/HEAD", s); free(s); free(old);
}
static void advance(const char *h) { char *b = cur_branch(); if (b) ref_set(b, h); else set_head_commit(h); }

typedef struct { char *name; char h[65]; } Ref;
static Ref *refs; static int nrefs, crefs;
static void walk_refs(const char *rel) {
    char *d = rel[0] ? fmt(".bio/refs/%s", rel) : xs(".bio/refs");
    DIR *D = opendir(d); free(d); if (!D) return;
    struct dirent *e;
    while ((e = readdir(D))) {
        if (e->d_name[0] == '.') continue;
        char *r = rel[0] ? fmt("%s/%s", rel, e->d_name) : xs(e->d_name), *p = fmt(".bio/refs/%s", r);
        if (isdir(p)) walk_refs(r);
        else {
            char *h = readline(p);
            if (h && is_id(h)) {
                if (nrefs == crefs) { crefs = crefs ? crefs * 2 : 16; refs = xr(refs, crefs * sizeof(Ref)); }
                refs[nrefs].name = xs(r); strcpy(refs[nrefs].h, h); nrefs++;
            }
        }
        free(p);
    }
    closedir(D);
}
static int refcmp(const void *a, const void *b) { return strcmp(((const Ref *)a)->name, ((const Ref *)b)->name); }
static void load_refs(void) { nrefs = 0; walk_refs(""); if (nrefs) qsort(refs, nrefs, sizeof(Ref), refcmp); }

static int is_sha1(const char *s);
static int import_rev(const char *sha);
static int have_git(void);
static int resolve(const char *s, char out[65]) {
    char *r = ref_get(s);
    if (r && strlen(r) == 64) { strcpy(out, r); return 1; }
    if (*s && !strchr(s, '\'') && !strchr(s, '`') && !strchr(s, '$') && isdir(".git") && have_git()) {   /* git tags */
        char *q = shq(s), *o = cap(NULL, "git rev-parse --verify -q \"refs/tags/\"%s\"^{commit}\" 2>/dev/null", q); trim(o);
        char bt[65];
        if (is_sha1(o) && import_rev(o) && map_get("g2b", o, bt)) { strcpy(out, bt); return 1; }
    }
    size_t l = strlen(s);
    if (l < 4 || l > 64) return 0;
    for (size_t i = 0; i < l; i++) if (hexval(s[i]) < 0) return 0;
    char *dp = fmt(".bio/obj/%.2s", s); DIR *D = opendir(dp); free(dp);
    if (!D) return 0;
    struct dirent *e; int found = 0;
    while ((e = readdir(D))) {
        if (strncmp(e->d_name, s + 2, l - 2)) continue;
        char full[400]; snprintf(full, sizeof full, "%.2s%s", s, e->d_name);
        if (strlen(full) != 64) continue;
        size_t n; char *d = get(full, &n);
        if (n > 5 && !strncmp(d, "tree ", 5)) { if (found) { closedir(D); return 0; } strcpy(out, full); found = 1; }
    }
    closedir(D); return found;
}

/* ================= working tree ================= */
/* ---- ignore rules: git semantics (nested .gitignore, !negation, **, dir-only, anchored) ---- */
typedef struct { char *pat; char *base; int neg, dironly, anchored; } Pat;
static Pat *pats; static int npat, cpat;
static Man *trk;                 /* files already saved: ignore rules never hide these (like git) */
static int is_sha1(const char *s);

/* glob with * ? [..] \x and ** (zero or more directories) */
static long gm_budget;
static int gm_rec(const char *p, const char *s) {
    if (--gm_budget < 0) return 0;   /* a hostile pattern (many *) cannot make bio spin */
    while (*p) {
        if (p[0] == '*' && p[1] == '*') {
            if (p[2] == '/') {
                const char *q = p + 3;
                if (gm_rec(q, s)) return 1;
                for (const char *t = s; *t; t++) if (*t == '/' && gm_rec(q, t + 1)) return 1;
                return 0;
            }
            if (!p[2]) return *s != 0;
            p += 2;
            for (;;) { if (gm_rec(p, s)) return 1; if (!*s) return 0; s++; }
        }
        if (*p == '*') {
            p++;
            for (;;) { if (gm_rec(p, s)) return 1; if (!*s || *s == '/') return 0; s++; }
        }
        if (*p == '?') { if (!*s || *s == '/') return 0; p++; s++; continue; }
        if (*p == '[') {
            const char *q = p + 1; int neg = 0, ok = 0;
            if (*q == '!' || *q == '^') { neg = 1; q++; }
            const char *first = q;
            if (!*s || *s == '/') return 0;
            while (*q && (*q != ']' || q == first)) {
                if (q[1] == '-' && q[2] && q[2] != ']') { if ((unsigned char)*s >= (unsigned char)q[0] && (unsigned char)*s <= (unsigned char)q[2]) ok = 1; q += 3; }
                else { if (*s == *q) ok = 1; q++; }
            }
            if (*q != ']') return 0;
            if (ok == neg) return 0;
            p = q + 1; s++; continue;
        }
        if (*p == '\\' && p[1]) p++;
        if (*p != *s) return 0;
        p++; s++;
    }
    return !*s;
}
static int gm(const char *p, const char *s) { gm_budget = 200000; return gm_rec(p, s); }
static void add_pat(const char *line, const char *base) {
    char *l = xs(line); size_t n = strlen(l);
    while (n && (l[n-1] == '\r' || (l[n-1] == ' ' && (n < 2 || l[n-2] != '\\')))) l[--n] = 0;
    if (!n || l[0] == '#') { free(l); return; }
    Pat p; memset(&p, 0, sizeof p); char *q = l;
    if (q[0] == '!') { p.neg = 1; q++; } else if (q[0] == '\\' && (q[1] == '!' || q[1] == '#')) q++;
    size_t m = strlen(q); if (m && q[m-1] == '/') { p.dironly = 1; q[--m] = 0; }
    if (!m) { free(l); return; }
    if (strchr(q, '/')) { p.anchored = 1; if (q[0] == '/') q++; }
    p.pat = xs(q); p.base = xs(base); free(l);
    if (npat == cpat) { cpat = cpat ? cpat * 2 : 64; pats = xr(pats, cpat * sizeof(Pat)); }
    pats[npat++] = p;
}
static void add_pat_file(const char *path, const char *base) {
    char *d = rd(path, NULL); if (!d) return; char *l = d;
    while (*l) { char *e = strchr(l, '\n'); if (e) *e = 0; add_pat(l, base); if (!e) break; l = e + 1; }
    free(d);
}
/* lowest priority first: .git/info/exclude and .biignore; each folder's .gitignore is added while scanning */
static void load_ignore(void) {
    npat = 0; add_pat_file(".git/info/exclude", ""); add_pat_file(".biignore", "");
    /* D3: also honour git's global and core.excludesFile */
    const char *h = home_dir();
    if (h) {
        char *gi = fmt("%s/.config/git/ignore", h); add_pat_file(gi, ""); free(gi);
        char *gi2 = fmt("%s/.gitignore_global", h); add_pat_file(gi2, ""); free(gi2);
    }
    if (have_git()) {
        char *ef = cap(NULL, "git config --get core.excludesFile 2>/dev/null");
        if (ef && *ef) { char *nl = strchr(ef, '\n'); if (nl) *nl = 0; if (*ef == '~' && ef[1] == '/' && h) {
            char *exp = fmt("%s/%s", h, ef + 2); add_pat_file(exp, ""); free(exp);
        } else add_pat_file(ef, ""); }
        free(ef);
    }
}
static int ignored(const char *rel, int isdir) {
    int res = 0;
    for (int i = 0; i < npat; i++) {
        Pat *p = &pats[i]; if (p->dironly && !isdir) continue;
        const char *s = rel; size_t bl = strlen(p->base);
        if (bl) { if (strncmp(rel, p->base, bl) || rel[bl] != '/') continue; s = rel + bl + 1; }
        int m;
        if (p->anchored) m = gm(p->pat, s);
        else { const char *b2 = strrchr(s, '/'); m = gm(p->pat, b2 ? b2 + 1 : s); }
        if (m) res = !p->neg;
    }
    return res;
}
static int has_tracked_under(const char *rel) {
    if (!trk || !trk->n) return 0;
    char *pre = fmt("%s/", rel); size_t l = strlen(pre); int lo = 0, hi = trk->n - 1, res = 0;
    while (lo <= hi) { int mid = (lo + hi) / 2; if (strcmp(trk->e[mid].path, pre) < 0) lo = mid + 1; else hi = mid - 1; }
    if (lo < trk->n && !strncmp(trk->e[lo].path, pre, l)) res = 1;
    free(pre); return res;
}
/* .bio/cache: "size mtime_s mtime_ns hash path" - lets bio skip hashing files that did not change */
typedef struct { char *p; long long sz, ms; long ns; char h[65]; } CE;
static CE *cc_old, *cc_new; static int ncc_old, ncc_new, ccap_new, cc_changed, cc_ok;
#ifdef __APPLE__
#define ST_MT(st) ((st).st_mtimespec)
#else
#define ST_MT(st) ((st).st_mtim)
#endif
static int cecmp(const void *a, const void *b) { return strcmp(((const CE *)a)->p, ((const CE *)b)->p); }
static void cache_load(void) {
    cc_ok = !getenv("BIO_NOCACHE"); ncc_old = ncc_new = 0; cc_changed = 0; if (!cc_ok) return;
    size_t n; char *d = rd(".bio/cache", &n); if (!d) { cc_changed = 1; return; }
    int cap2 = 0;
    for (char *l = d; *l; ) {
        char *e = strchr(l, '\n'); if (e) *e = 0;
        CE c; char hh[70]; int off = 0;
        if (sscanf(l, "%lld %lld %ld %64s %n", &c.sz, &c.ms, &c.ns, hh, &off) == 4 && strlen(hh) == 64 && l[off]) {
            if (ncc_old == cap2) { cap2 = cap2 ? cap2 * 2 : 256; cc_old = xr(cc_old, cap2 * sizeof(CE)); }
            c.p = xs(l + off); strcpy(c.h, hh); cc_old[ncc_old++] = c;
        }
        if (!e) break;
        l = e + 1;
    }
    free(d); if (ncc_old) qsort(cc_old, ncc_old, sizeof(CE), cecmp);
}
static const char *cache_get(const char *rel, const struct stat *st) {
    if (!cc_ok || !ncc_old) return NULL;
    CE k; k.p = (char *)rel; CE *c = bsearch(&k, cc_old, ncc_old, sizeof(CE), cecmp);
    if (c && c->sz == (long long)st->st_size && c->ms == (long long)ST_MT(*st).tv_sec && c->ns == (long)ST_MT(*st).tv_nsec) return c->h;
    return NULL;
}
static void cache_note(const char *rel, const struct stat *st, const char *h, int was_hit) {
    if (!cc_ok || strchr(rel, '\n')) return;
    if (!was_hit) { cc_changed = 1; if (ST_MT(*st).tv_sec >= time(NULL) - 2) return; }   /* too fresh to trust: it could change again within the same clock tick */
    if (ncc_new == ccap_new) { ccap_new = ccap_new ? ccap_new * 2 : 256; cc_new = xr(cc_new, ccap_new * sizeof(CE)); }
    CE c = {xs(rel), (long long)st->st_size, (long long)ST_MT(*st).tv_sec, (long)ST_MT(*st).tv_nsec, {0}}; strcpy(c.h, h); cc_new[ncc_new++] = c;
}
static void cache_save(void) {
    if (!cc_ok) return;
    if (ncc_new != ncc_old) cc_changed = 1;
    if (cc_changed) { Buf b = {0}; for (int i = 0; i < ncc_new; i++) bf(&b, "%lld %lld %ld %s %s\n", cc_new[i].sz, cc_new[i].ms, cc_new[i].ns, cc_new[i].h, cc_new[i].p); wr(".bio/cache", b.d ? b.d : "", b.n, 0644); }
    for (int i = 0; i < ncc_new; i++) free(cc_new[i].p);
    for (int i = 0; i < ncc_old; i++) free(cc_old[i].p);
    free(cc_new); free(cc_old); cc_new = cc_old = NULL; ncc_new = ncc_old = ccap_new = 0;
}
/* anything scan() cannot read is collected here; the save is aborted (an unreadable file must never be recorded as deleted) */
static Buf scan_bad;
static void scan_fail(const char *path, int err) { if (err == ENOENT) return; bf(&scan_bad, "  %s  (%s)\n", path, strerror(err)); }
static void scan(Man *m, const char *dir, int store) {
    DIR *D = opendir(dir[0] ? dir : "."); if (!D) { scan_fail(dir[0] ? dir : ".", errno); return; }
    int mark = npat;
    { char *gi = dir[0] ? fmt("%s/.gitignore", dir) : xs(".gitignore"); add_pat_file(gi, dir); free(gi); }
    struct dirent *e;
    while ((e = readdir(D))) {
        const char *nm = e->d_name;
        if (!strcmp(nm, ".") || !strcmp(nm, "..") || !strcmp(nm, ".bio") || !strcmp(nm, ".git") || !strncmp(nm, ".bio-tmp-", 9)) continue;
        char *rel = dir[0] ? fmt("%s/%s", dir, nm) : xs(nm);
        struct stat st;
        if (lstat(rel, &st)) { scan_fail(rel, errno); free(rel); continue; }
        int isd = S_ISDIR(st.st_mode);
        int tracked = trk && (isd ? (has_tracked_under(rel) || mfind(trk, rel) != NULL) : mfind(trk, rel) != NULL);
        if (!tracked && ignored(rel, isd)) { free(rel); continue; }
        char h[65];
        if (isd) {
            char *gp = fmt("%s/.git", rel); int sub = exists(gp); free(gp);
            if (sub) {   /* nested repository = submodule: remember only which commit it is at */
                if (have_git()) {
                    char *q = shq(rel), *o = cap(NULL, "git -C %s rev-parse HEAD 2>/dev/null", q); trim(o);
                    if (is_sha1(o)) madd(m, rel, 160000, o);
                    free(o); free(q);
                }
            } else scan(m, rel, store);
        }
        else if (S_ISLNK(st.st_mode)) {
            char t[PATH_MAX]; ssize_t n = readlink(rel, t, sizeof t - 1);
            if (n >= 0) { if (store) put(t, n, h); else hashhex(t, n, h); madd(m, rel, 120000, h); }
            else scan_fail(rel, errno);
        } else if (S_ISREG(st.st_mode)) {
            int mode = (st.st_mode & 0100) ? 100755 : 100644; const char *ch = cache_get(rel, &st); char op[200];
            if (ch && (!store || (obj_path(ch, op), exists(op)))) { strcpy(h, ch); madd(m, rel, mode, h); cache_note(rel, &st, h, 1); }
            else if (st.st_size > (off_t)BIG_FILE) {
                if (put_stream(rel, store, h)) { madd(m, rel, mode, h); cache_note(rel, &st, h, 0); }
                else scan_fail(rel, errno ? errno : EIO);
            } else {
                size_t n; char *d = rd(rel, &n);
                if (d) { if (store) put(d, n, h); else hashhex(d, n, h); madd(m, rel, mode, h); cache_note(rel, &st, h, 0); free(d); }
                else scan_fail(rel, errno ? errno : EIO);
            }
        }
        free(rel);
    }
    closedir(D);
    npat = mark;
}
static void scan_all(Man *m, int store) {
    Man hm = {0}; mload(head_commit(), &hm); trk = &hm;
    cache_load(); scan_bad.n = 0; scan(m, "", store); cache_save(); trk = NULL;
    if (scan_bad.n) {
        fprintf(stderr, "bio: stopped - these files or folders cannot be read, so they would have been recorded as deleted:\n%.*s"
                        "Fix the permissions, or add them to .gitignore, then try again.\n", (int)scan_bad.n, scan_bad.d);
        exit(1);
    }
    msort(m);
    int add = 0;   /* submodule folders that are not checked out keep their saved commit */
    for (int i = 0; i < hm.n; i++) if (hm.e[i].mode == 160000 && !mfind(m, hm.e[i].path)) {
        char *gp = fmt("%s/.git", hm.e[i].path); int has = exists(gp); free(gp);
        if (!has) { madd(m, hm.e[i].path, 160000, hm.e[i].h); add = 1; }
    }
    if (add) msort(m);
}
/* never write through a symbolic link: a repository could use one to put files outside the folder */
static void no_link_parents(const char *path) {
    char *p = xs(path);
    for (char *q = p; (q = strchr(q, '/')); q++) {
        *q = 0; struct stat st;
        if (lstat(p, &st) == 0 && S_ISLNK(st.st_mode)) die("refusing to write through the link '%s'", p);
        *q = '/';
    }
    free(p);
}
static void write_ent(const Ent *e) {
    if (!safe_rel(e->path)) die("refusing to write unsafe path '%s'", e->path);
    no_link_parents(e->path);
    if (e->mode != 160000 && e->mode != 120000) {
        char op[200]; struct stat os; obj_path(e->h, op);
        if (stat(op, &os) == 0 && os.st_size > (off_t)BIG_FILE) { copy_atomic(op, e->path, wt_mode(e->mode)); return; }
    }
    if (e->mode == 160000) { mkpar(e->path); if (!isdir(e->path)) mkdir(e->path, 0777); return; }   /* submodules are managed by git */
    size_t n; char *d = get(e->h, &n);
    if (e->mode == 120000) { mkpar(e->path); unlink(e->path); char *t = xm(n + 1); memcpy(t, d, n); t[n] = 0; if (symlink(t, e->path)) die("cannot link %s", e->path); free(t); }
    else wr(e->path, d, n, wt_mode(e->mode));
    free(d);
}
/* make the folder look exactly like the snapshot */
static void restore_tree(Man *t) {
    Man w = {0}; scan_all(&w, 0);
    for (int i = 0; i < w.n; i++) if (!mfind(t, w.e[i].path) && w.e[i].mode != 160000) { unlink(w.e[i].path); rmpar(w.e[i].path); }
    for (int i = 0; i < t->n; i++) {
        if (t->e[i].mode == 160000) { write_ent(&t->e[i]); continue; }
        Ent *x = mfind(&w, t->e[i].path);
        if (x && !strcmp(x->h, t->e[i].h) && x->mode == t->e[i].mode) continue;
        write_ent(&t->e[i]);
    }
}
static int is_dirty(void) {
    Man h = {0}, w = {0}; Chg *c; mload(head_commit(), &h); scan_all(&w, 0); return mdiff(&h, &w, &c);
}

/* ================= history graph ================= */
static void ancestors(const char *start, Set *s) {
    char **st = xm(sizeof(char *)); int n = 0, cap2 = 1;
    st[n++] = xs(start);
    while (n) {
        char *h = st[--n];
        if (sadd(s, h)) {
            Cm c; rcm(h, &c);
            for (int i = 0; i < c.np; i++) { if (n == cap2) { cap2 *= 2; st = xr(st, cap2 * sizeof(char *)); } st[n++] = xs(c.par[i]); }
        }
        free(h);
    }
    free(st);
}
static int is_anc(const char *a, const char *b) { Set s = {0}; ancestors(b, &s); return shas(&s, a); }
/* closest common ancestor by commit timestamp; on criss-cross pick the newest common one (stable: lexicographically largest id on ties) */
static char *merge_base(const char *a, const char *b) {
    Set sa = {0}, sb = {0}; ancestors(a, &sa); ancestors(b, &sb);
    char *best = NULL; long best_ts = -1;
    for (int i = 0; i < sa.c; i++) if (sa.used[i] && shas(&sb, sa.k[i])) {
        Cm c; rcm(sa.k[i], &c);
        if (c.ts > best_ts || (c.ts == best_ts && best && strcmp(sa.k[i], best) > 0)) {
            best_ts = c.ts; free(best); best = xs(sa.k[i]);
        } else if (!best) best = xs(sa.k[i]);
    }
    return best;
}

/* ================= git bridge: import ================= */
/* import several blobs with one git cat-file --batch process */
static void import_blobs_batch(char **shas, int nsha) {
    if (nsha <= 0) return;
    const char *td = getenv("TMPDIR"); if (!td || !*td) td = "/tmp";
    char *list = fmt("%s/bio-batch-%ld", td, (long)getpid());
    FILE *lf = fopen(list, "w"); if (!lf) { free(list); return; }
    int need = 0;
    for (int i = 0; i < nsha; i++) { char t[65]; if (is_sha1(shas[i]) && !g2b_get(shas[i], t)) { fprintf(lf, "%s\n", shas[i]); need++; } }
    fclose(lf);
    if (!need) { unlink(list); free(list); return; }
    char *cmd = fmt("git cat-file --batch < %s", list);
    FILE *p = popen(cmd, "r"); free(cmd);
    if (!p) { unlink(list); free(list); return; }
    for (;;) {
        char hdr[256]; if (!fgets(hdr, sizeof hdr, p)) break;
        char sha[41] = "", type[16] = ""; long long sz = 0;
        if (sscanf(hdr, "%40s %15s %lld", sha, type, &sz) < 3) continue;
        if (strcmp(type, "blob") || sz < 0) continue;
        if (sz > (long long)BIG_FILE) {
            char tmp[64]; snprintf(tmp, sizeof tmp, ".bio/obj/.imp-%ld", (long)getpid());
            FILE *tf = fopen(tmp, "wb");
            char buf[65536]; long long left = sz;
            while (left > 0) { size_t r = fread(buf, 1, left > (long long)sizeof buf ? sizeof buf : (size_t)left, p); if (!r) break; if (tf) fwrite(buf, 1, r, tf); left -= (long long)r; }
            (void)fgetc(p); if (tf) { fclose(tf); char out[65]; if (put_stream(tmp, 1, out)) g2b_set(sha, out); unlink(tmp); }
        } else {
            char *d = xm((size_t)sz + 1); size_t got = 0;
            while (got < (size_t)sz) { size_t r = fread(d + got, 1, (size_t)sz - got, p); if (!r) break; got += r; }
            (void)fgetc(p);
            char out[65]; put(d, got, out); g2b_set(sha, out); free(d);
        }
    }
    pclose(p); unlink(list); free(list);
}
static int import_blob(const char *g, char out[65]) {
    if (!is_sha1(g)) return 0;
    if (g2b_get(g, out)) return 1;
    char *one[1] = { (char *)g }; import_blobs_batch(one, 1);
    return g2b_get(g, out);
}
static void mfree(Man *m) {
    for (int i = 0; i < m->n; i++) free(m->e[i].path);
    free(m->e); m->e = NULL; m->n = m->c = 0;
}
static void mdel(Man *m, const char *path) {
    Ent *e = mfind(m, path); if (!e) return;
    free(e->path);
    int i = (int)(e - m->e);
    memmove(m->e + i, m->e + i + 1, (m->n - i - 1) * sizeof(Ent));
    m->n--;
}
static void import_one(const char *c) {
    size_t n; char *t = cap(&n, "git cat-file commit %s", c);
    char tree[41] = "", *author = NULL, *committer = NULL, par[16][41]; int np = 0; char *p = t;
    while (*p && *p != '\n') {
        char *e = strchr(p, '\n'); if (!e) e = p + strlen(p);
        size_t l = e - p;
        if (!strncmp(p, "tree ", 5) && l >= 45) { memcpy(tree, p + 5, 40); tree[40] = 0; }
        else if (!strncmp(p, "parent ", 7) && l >= 47 && np < 16) { memcpy(par[np], p + 7, 40); par[np][40] = 0; if (is_sha1(par[np])) np++; }
        else if (!strncmp(p, "author ", 7) && !author) { author = xm(l); memcpy(author, p + 7, l - 7); author[l - 7] = 0; }
        else if (!strncmp(p, "committer ", 10) && !committer) { committer = xm(l); memcpy(committer, p + 10, l - 10); committer[l - 10] = 0; }
        p = *e ? e + 1 : e;
    }
    if (*p == '\n') p++;
    Man m = {0};
    char pbio[65];
    int used_diff = 0;
    if (np >= 1 && g2b_get(par[0], pbio)) {
        /* reuse parent manifest and apply only the diff */
        mload(pbio, &m);
        size_t dn; char *diff = cap(&dn, "git diff-tree -r -z --no-commit-id %s %s 2>/dev/null", par[0], c);
        if (cap_rc == 0 && diff) {
            used_diff = 1;
            char *q = diff;
            while (q < diff + dn && *q) {
                /* :oldmode newmode oldsha newsha status\0path\0 */
                if (*q != ':') { char *z = memchr(q, 0, diff + dn - q); if (!z) break; q = z + 1; continue; }
                char *sp1 = strchr(q + 1, ' '); if (!sp1) break;
                char *sp2 = strchr(sp1 + 1, ' '); if (!sp2) break;
                char *sp3 = strchr(sp2 + 1, ' '); if (!sp3) break;
                char *sp4 = strchr(sp3 + 1, ' '); if (!sp4) break;
                char *z1 = memchr(sp4 + 1, 0, diff + dn - (sp4 + 1)); if (!z1) break;
                char status = sp4[1];
                char *path = z1 + 1;
                char *z2 = memchr(path, 0, diff + dn - path); if (!z2) break;
                char newmode[16], newsha[41];
                size_t ml = sp2 - (sp1 + 1); if (ml > 15) ml = 15;
                memcpy(newmode, sp1 + 1, ml); newmode[ml] = 0;
                size_t sl = sp4 - (sp3 + 1); if (sl > 40) sl = 40;
                memcpy(newsha, sp3 + 1, sl); newsha[sl] = 0;
                if (status == 'D') mdel(&m, path);
                else if (status == 'A' || status == 'M' || status == 'T') {
                    int mode = atoi(newmode);
                    if (mode == 160000) { mdel(&m, path); madd(&m, path, 160000, newsha); }
                    else if (is_sha1(newsha)) {
                        char bh[65];
                        if (import_blob(newsha, bh)) { mdel(&m, path); madd(&m, path, mode == 100755 ? 100755 : mode == 120000 ? 120000 : 100644, bh); }
                    }
                }
                q = z2 + 1;
            }
            free(diff);
        } else free(diff);
    }
    if (!used_diff) {
        mfree(&m);
        size_t ln; char *l = cap(&ln, "git ls-tree -r -z %s", c);
        char *q = l;
        while (q < l + ln) {
            char *s1 = strchr(q, ' '); if (!s1) break; *s1 = 0;
            char *type = s1 + 1, *s2 = strchr(type, ' '); if (!s2) break; *s2 = 0;
            char *sha = s2 + 1, *tab = strchr(sha, '\t'); if (!tab) break; *tab = 0;
            char *path = tab + 1; char *next = path + strlen(path) + 1;
            if (!strcmp(type, "blob")) {
                char bh[65];
                if (import_blob(sha, bh)) madd(&m, path, !strcmp(q, "100755") ? 100755 : !strcmp(q, "120000") ? 120000 : 100644, bh);
            } else if (!strcmp(type, "commit")) madd(&m, path, 160000, sha);
            q = next;
        }
        free(l);
    }
    msort(&m);
    Buf tb = {0}; mser(&m, &tb); char th[65]; put(tb.d, tb.n, th);
    Buf cb = {0}; bf(&cb, "tree %s\n", th);
    for (int i = 0; i < np; i++) { char bp2[65]; if (g2b_get(par[i], bp2)) bf(&cb, "parent %s\n", bp2); }
    bf(&cb, "author %s\n", author ? author : "bio user <bio@localhost> 0 +0000");
    if (committer) bf(&cb, "committer %s\n", committer);
    bf(&cb, "\n%s", p);
    char ch[65]; put(cb.d, cb.n, ch); g2b_set(c, ch);
    free(t); free(author); free(committer); mfree(&m); free(tb.d); free(cb.d);
}
static int is_sha1(const char *s) { if (strlen(s) != 40) return 0; for (int i = 0; i < 40; i++) if (hexval(s[i]) < 0) return 0; return 1; }
static int import_rev(const char *sha) {
    char b[65]; if (!is_sha1(sha)) return 0;
    if (g2b_get(sha, b)) return 1;
    GMap *prev = g2b_mem;
    g2b_mem = xm(sizeof(GMap)); memset(g2b_mem, 0, sizeof(GMap));
    char *l = cap(NULL, "git rev-list --reverse --topo-order %s 2>/dev/null", sha);
    if (cap_rc != 0) { gmap_free(g2b_mem); g2b_mem = prev; return 0; }
    char *sv; for (char *s = strtok_r(l, "\n", &sv); s; s = strtok_r(NULL, "\n", &sv))
        if (is_sha1(s) && !g2b_get(s, b)) import_one(s);
    free(l);
    int ok = g2b_get(sha, b);
    gmap_free(g2b_mem); g2b_mem = prev;
    return ok;
}
static char *skips[64]; static int nskips;
/* ---- sync memory: .bio/synced/<branch> holds the last (bio id, git id) pair the two sides agreed on.
 * With it bio can tell who moved: only git (reset, amend, rebase: follow git, even backwards), only bio (export),
 * or both (a real divergence, reported once; settle it with: bio sync --prefer-bio | --prefer-git). ---- */
static int synced_get(const char *name, char rb[65], char rg[41]) {
    char *p = fmt(".bio/synced/%s", name), *l = readline(p); free(p);
    if (!l || strlen(l) != 105 || l[64] != ' ') return 0;
    char b[65], g[41]; memcpy(b, l, 64); b[64] = 0; memcpy(g, l + 65, 40); g[40] = 0;
    if (!is_id(b) || !is_sha1(g)) return 0;
    strcpy(rb, b); strcpy(rg, g); return 1;
}
static void synced_set(const char *name, const char *b, const char *g) {
    char ob[65], og[41]; if (synced_get(name, ob, og) && !strcmp(ob, b) && !strcmp(og, g)) return;
    char *p = fmt(".bio/synced/%s", name), *s2 = fmt("%s %s\n", b, g); wrs(p, s2); free(p); free(s2);
}
/* .bio/diverged: one line per branch that changed on both sides: "<branch> <bio id> <id git has>" */
static void div_rewrite(const char *name, const char *line) {   /* drop the old line for name, add line (if any) */
    char *old = rd(".bio/diverged", NULL); Buf b = {0}; size_t nl = strlen(name);
    if (old) for (char *l = old; *l; ) {
        char *e = strchr(l, '\n'); size_t len = e ? (size_t)(e - l) : strlen(l);
        if (!(len > nl && !strncmp(l, name, nl) && l[nl] == ' ')) { bp(&b, l, len); bs(&b, "\n"); }
        l += len + (e ? 1 : 0);
    }
    if (line) { bs(&b, line); bs(&b, "\n"); }
    if (b.n) wr(".bio/diverged", b.d, b.n, 0644); else unlink(".bio/diverged");
}
static void div_clear(const char *name) { if (exists(".bio/diverged")) div_rewrite(name, NULL); }
static void diverge(const char *name, const char *cur, const char *theirs) {
    char *line = fmt("%s %s %s", name, cur, theirs), *old = rd(".bio/diverged", NULL);
    int seen = old && strstr(old, line);
    if (!seen) {
        fprintf(stderr, "bio: branch '%s' changed in bio AND in git since they last agreed. Both are left as they are.\n"
                        "     Keep bio's version:  bio sync --prefer-bio     Keep git's version:  bio sync --prefer-git\n", name);
        div_rewrite(name, line);
    }
    free(line);
    if (nskips < 64) skips[nskips++] = xs(name);
}
static void sync_import_do(void) {
    if (!isdir(".git") || !have_git() || exists(".bio/nosync")) return;
    char *o = cap(NULL, "git for-each-ref --format='%%(objectname) %%(refname)' refs/heads 2>/dev/null");
    char *sv;
    for (char *l = strtok_r(o, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
        if (strlen(l) < 52 || strncmp(l + 41, "refs/heads/", 11)) continue;
        l[40] = 0; const char *sha = l, *name = l + 52; char bt[65];
        if (!is_sha1(sha) || !valid_name(name)) continue;
        if (!import_rev(sha) || !map_get("g2b", sha, bt)) continue;
        char *cur = ref_get(name), rb[65], rg[41];
        if (!cur && ref_conflict(name)) continue;        /* a git branch whose name clashes with a bio branch (a vs a/b) is left alone */
        int rec = synced_get(name, rb, rg);
        if (!cur) { ref_set(name, bt); synced_set(name, bt, sha); }
        else if (!strcmp(cur, bt)) { synced_set(name, bt, sha); div_clear(name); }
        else {
            int gmoved = rec && strcmp(rg, sha), bmoved = rec && strcmp(rb, cur);
            if (rec && gmoved && !bmoved) { ref_set(name, bt); synced_set(name, bt, sha); div_clear(name); }   /* only git moved: follow it, even backwards or rewritten */
            else if (rec && !gmoved && bmoved) { /* only bio moved: export will update git */ }
            else if (is_anc(bt, cur)) { /* bio is ahead; export will update git */ }
            else if (is_anc(cur, bt)) { ref_set(name, bt); synced_set(name, bt, sha); div_clear(name); }
            else diverge(name, cur, bt);
        }
    }
    char *gh = readline(".git/HEAD"), *rec = readline(".bio/gitHEAD");
    if (gh && (!rec || strcmp(gh, rec))) {
        if (!strncmp(gh, "ref: refs/heads/", 16)) { char *r = ref_get(gh + 16); if (r) set_head_branch(gh + 16); }
        else if (is_sha1(gh)) { char b[65]; if (import_rev(gh) && map_get("g2b", gh, b)) set_head_commit(b); }
        char *s = fmt("%s\n", gh); wrs(".bio/gitHEAD", s);
    }
}

/* ================= git bridge: export ================= */
static void gwrite_obj(const char *type, const void *d, size_t n, char hex[41]) {
    Buf b = {0}; bf(&b, "%s %zu", type, n); bp(&b, "", 1); bp(&b, d, n);
    uint8_t o[20]; sha1(b.d, b.n, o); tohex(o, 20, hex);
    char *p = fmt(".git/objects/%.2s/%s", hex, hex + 2);
    if (!exists(p)) {
        Buf z = {0}; bp(&z, "\x78\x01", 2); size_t off = 0;
        do {
            size_t l = b.n - off; if (l > 65535) l = 65535;
            uint8_t h[5] = {(uint8_t)(off + l == b.n), l & 255, l >> 8, (~l) & 255, ((~l) >> 8) & 255};
            bp(&z, h, 5); bp(&z, b.d + off, l); off += l;
        } while (off < b.n);
        uint32_t A = 1, B = 0;
        for (size_t i = 0; i < b.n; i++) { A = (A + (uint8_t)b.d[i]) % 65521; B = (B + A) % 65521; }
        uint8_t ad[4] = {B >> 8, B, A >> 8, A}; bp(&z, ad, 4);
        wr(p, z.d, z.n, 0444); free(z.d);
    }
    free(p); free(b.d);
}
/* like gwrite_obj, but the content is read from a file in chunks (for big blobs) */
static void gwrite_file(const char *type, const char *src, size_t n, char hex[41]) {
    char hd[64]; int hl = snprintf(hd, sizeof hd, "%s %zu", type, n) + 1;   /* the header ends with a NUL */
    static char buf[65535]; size_t total = (size_t)hl + n, k;
    S1 sh; s1_init(&sh); s1_add(&sh, hd, hl);
    FILE *f = fopen(src, "rb"); if (!f) die("cannot read %s", src);
    while ((k = fread(buf, 1, sizeof buf, f)) > 0) s1_add(&sh, buf, k);
    fclose(f); uint8_t o[20]; s1_end(&sh, o); tohex(o, 20, hex);
    char *p = fmt(".git/objects/%.2s/%s", hex, hex + 2);
    if (!exists(p)) {
        char *tmp = fmt("%s.tmp-%ld", p, (long)getpid()); mkpar(p);
        FILE *z = fopen(tmp, "wb"); f = fopen(src, "rb"); if (!z || !f) die("cannot write %s", p);
        const uint8_t zh[2] = {0x78, 0x01}; fwrite(zh, 1, 2, z);
        uint32_t A = 1, B = 0; size_t off = 0;
        while (off < total) {
            size_t l = total - off; if (l > 65535) l = 65535;
            size_t got = 0;
            if (off < (size_t)hl) { size_t t = hl - off; if (t > l) t = l; memcpy(buf, hd + off, t); got = t; }
            if (got < l && fread(buf + got, 1, l - got, f) != l - got) { fclose(f); fclose(z); unlink(tmp); die("read failed for %s", src); }
            uint8_t bh[5] = {(uint8_t)(off + l == total), l & 255, l >> 8, (~l) & 255, ((~l) >> 8) & 255};
            if (fwrite(bh, 1, 5, z) != 5 || fwrite(buf, 1, l, z) != l) { fclose(f); fclose(z); unlink(tmp); die("write failed for %s (disk full?)", p); }
            for (size_t i = 0; i < l; i++) { A = (A + (uint8_t)buf[i]) % 65521; B = (B + A) % 65521; }
            off += l;
        }
        uint8_t ad[4] = {B >> 8, B, A >> 8, A}; fwrite(ad, 1, 4, z); fclose(f);
        if (fflush(z) != 0 || fsync(fileno(z)) != 0 || fclose(z) != 0) { unlink(tmp); die("write failed for %s", p); }
        chmod(tmp, 0444);
        if (rename(tmp, p) != 0) { unlink(tmp); die("cannot write %s", p); }
        free(tmp);
    }
    free(p);
}
static void bgit(const char *bio, char out[41]) {
    if (map_get("b2g", bio, out)) return;
    char op[200]; struct stat os; obj_path(bio, op);
    if (stat(op, &os) == 0 && os.st_size > (off_t)BIG_FILE) { gwrite_file("blob", op, (size_t)os.st_size, out); map_pair(bio, out); return; }
    size_t n; char *d = get(bio, &n); gwrite_obj("blob", d, n, out); map_pair(bio, out); free(d);
}
static void tree_build(Ent *e, int n, size_t plen, char out[41]) {
    Buf t = {0}; int i = 0;
    while (i < n) {
        const char *name = e[i].path + plen, *sl = strchr(name, '/'); uint8_t raw[20]; char g[41];
        if (!sl) { if (e[i].mode == 160000) snprintf(g, 41, "%s", e[i].h); else bgit(e[i].h, g); hex2raw(g, raw, 20); bf(&t, "%d %s", e[i].mode, name); bp(&t, "", 1); bp(&t, raw, 20); i++; }
        else {
            size_t nl = sl - name; int j = i;
            while (j < n && !strncmp(e[j].path + plen, name, nl) && e[j].path[plen + nl] == '/') j++;
            tree_build(e + i, j - i, plen + nl + 1, g); hex2raw(g, raw, 20);
            bf(&t, "40000 %.*s", (int)nl, name); bp(&t, "", 1); bp(&t, raw, 20); i = j;
        }
    }
    gwrite_obj("tree", t.d ? t.d : "", t.n, out); free(t.d);
}
static void export_one(const char *h, char out[41]) {   /* all parents are already exported */
    Cm c; rcm(h, &c); char pg[16][41];
    for (int i = 0; i < c.np; i++) if (!map_get("b2g", c.par[i], pg[i])) die("internal error: parent %.8s was not exported", c.par[i]);
    Man m = {0}; mload_tree(c.tree, &m); char t[41]; tree_build(m.e, m.n, 0, t);
    Buf b = {0}; bf(&b, "tree %s\n", t);
    for (int i = 0; i < c.np; i++) bf(&b, "parent %s\n", pg[i]);
    bf(&b, "author %s\ncommitter %s\n\n%s", c.author, c.committer ? c.committer : c.author, c.msg);
    gwrite_obj("commit", b.d, b.n, out); map_pair(h, out);
}
/* walks the history with an explicit stack: a long history must not overflow the call stack */
static void export_commit(const char *h, char out[41]) {
    if (map_get("b2g", h, out)) return;
    char (*st)[65] = xm(65); int n = 0, cap = 1; snprintf(st[n++], 65, "%s", h);
    while (n) {
        char g[41];
        if (map_get("b2g", st[n - 1], g)) { n--; continue; }
        Cm c; rcm(st[n - 1], &c); int pending = 0;
        for (int i = 0; i < c.np; i++) if (!map_get("b2g", c.par[i], g)) {
            if (n == cap) { cap *= 2; st = xr(st, (size_t)cap * 65); }
            snprintf(st[n++], 65, "%s", c.par[i]); pending = 1;
        }
        if (!pending) { char o2[41]; export_one(st[n - 1], o2); n--; }
    }
    free(st);
    if (!map_get("b2g", h, out)) die("internal error: %.8s was not exported", h);
}
static void sync_import(void) {
    if (!isdir(".git") || !have_git() || exists(".bio/nosync")) return;
    /* fingerprint of all heads + HEAD: skip the whole sync when nothing moved in git */
    char *refs = cap(NULL, "git for-each-ref --format='%%(objectname) %%(refname)' refs/heads 2>/dev/null");
    char *gh = readline(".git/HEAD");
    Buf fp = {0}; if (refs) bs(&fp, refs); bs(&fp, "\n"); if (gh) bs(&fp, gh);
    char *old = rd(".bio/syncstate", NULL);
    if (old && fp.d && !strcmp(old, fp.d)) { free(refs); free(gh); free(old); free(fp.d); return; }
    free(old);
    const char *prev = rl_action; rl_action = "sync"; sync_import_do(); rl_action = prev;
    if (fp.d) wrs(".bio/syncstate", fp.d); else unlink(".bio/syncstate");
    free(refs); free(gh); free(fp.d);
}
static void sync_export(void) {
    if (exists(".bio/nosync")) return;
    if (!isdir(".git")) {
        if (!(have_git() && run("git init -q") == 0)) {
            mkdir(".git", 0777); mkdir(".git/objects", 0777); mkdir(".git/refs", 0777);
            mkdir(".git/refs/heads", 0777); mkdir(".git/refs/tags", 0777);
            wrs(".git/config", "[core]\n\trepositoryformatversion = 0\n\tfilemode = true\n\tbare = false\n");
        }
    }
    /* git must never write into bio's own folder (a repository could ship .bio/secrets-allow ...): keep it out of git's checkouts */
    if (have_git() && !exists(".git/info/sparse-checkout")) { mkpar(".git/info/sparse-checkout"); wrs(".git/info/sparse-checkout", "/*\n!/.bio/\n"); run("git config core.sparseCheckout true"); }
    { char *ex = rd(".git/info/exclude", NULL); Buf eb = {0}; int ch = 0; if (ex) bs(&eb, ex);
      static const char *want[] = {".bio/", ".bio-tmp-*", NULL};
      for (int i = 0; want[i]; i++) if (!ex || !strstr(ex, want[i])) { if (eb.n && eb.d[eb.n-1] != '\n') bs(&eb, "\n"); bs(&eb, want[i]); bs(&eb, "\n"); ch = 1; }
      if (ch) wr(".git/info/exclude", eb.d, eb.n, 0644); }
    load_refs(); int changed = 0; char *dvg = rd(".bio/diverged", NULL);
    for (int i = 0; i < nrefs; i++) {
        int skip = 0; for (int k = 0; k < nskips; k++) if (!strcmp(skips[k], refs[i].name)) skip = 1;
        if (!skip && dvg) { size_t nl = strlen(refs[i].name); for (char *l = dvg; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) if (!strncmp(l, refs[i].name, nl) && l[nl] == ' ') skip = 1; }   /* a branch that diverged stays untouched across commands */
        if (skip) continue;
        char g[41]; export_commit(refs[i].h, g);
        char *p = fmt(".git/refs/heads/%s", refs[i].name), *old = readline(p);
        if (!old || strcmp(old, g)) { char *s = fmt("%s\n", g); wrs(p, s); changed = 1; }
        synced_set(refs[i].name, refs[i].h, g);
    }
    char *hr = head_raw(), *want = NULL;
    if (hr && !strncmp(hr, "ref: ", 5)) want = fmt("ref: refs/heads/%s", hr + 5);
    else if (hr) { char g[41]; export_commit(hr, g); want = xs(g); }
    if (want) {
        char *gh = readline(".git/HEAD");
        if (!gh || strcmp(gh, want)) { char *s = fmt("%s\n", want); wrs(".git/HEAD", s); changed = 1; }
        char *s = fmt("%s\n", want); wrs(".bio/gitHEAD", s);
    }
    if ((changed || !exists(".git/index")) && have_git() && head_commit()) run("git reset -q >/dev/null 2>&1");
}


/* ================= safety nets, git hooks, plugins ================= */
static int opt_force, opt_nohook, opt_noplug, explicit_save, save_rc;
static int guard_mode, save_blocked;   /* guard_mode: an autosave that must pass the same checks as bio save */
static int save_impl(const char *msg, int quiet);
static void autosave(const char *msg);

/* ---- secrets guard ---- */
static int name_is_secret(const char *rel) {
    const char *b = strrchr(rel, '/'); b = b ? b + 1 : rel;
    static const char *bad[] = {".env", ".env.*", "*.pem", "*.key", "*.p12", "*.pfx", "*.jks", "*.keystore", "id_rsa", "id_dsa", "id_ecdsa", "id_ed25519",
                                "credentials.json", "service-account*.json", ".netrc", ".pgpass", "*.kdbx", ".npmrc", ".pypirc", ".git-credentials", ".htpasswd",
                                "*.ovpn", "*.tfstate", "*.p8", "kubeconfig", "secrets.yml", "secrets.yaml",
                                ".dockercfg", "*.tfvars", "wallet.dat", "*.wallet", NULL};
    static const char *safe[] = {"*.example", "*.sample", "*.template", "*.dist", "*.pub", NULL};
    for (int i = 0; safe[i]; i++) if (gm(safe[i], b)) return 0;
    for (int i = 0; bad[i]; i++) if (gm(bad[i], b)) return 1;
    return 0;
}
static const char *secret_content(const char *d) {
    static const struct { const char *re, *what; int icase; } rx[] = {
        {"-----BEGIN ([A-Z]+ )?PRIVATE KEY", "private key", 0}, {"AKIA[0-9A-Z]{16}", "AWS access key", 0},
        {"gh[pousr]_[A-Za-z0-9]{36,}", "GitHub token", 0}, {"xox[abprs]-[A-Za-z0-9-]{10,}", "Slack token", 0},
        {"AIza[0-9A-Za-z_-]{35}", "Google API key", 0}, {"sk_live_[0-9a-zA-Z]{24,}", "Stripe live key", 0},
        {"[0-9]{8,10}:AA[A-Za-z0-9_-]{33}", "Telegram bot token", 0},
        {"(^|[^A-Za-z0-9])sk-(ant-|proj-)?[A-Za-z0-9_-]{32,}", "OpenAI/Anthropic API key", 0},
        {"glpat-[A-Za-z0-9_-]{20,}", "GitLab token", 0}, {"npm_[A-Za-z0-9]{36}", "npm token", 0}, {"hf_[A-Za-z0-9]{34,}", "Hugging Face token", 0},
        {"SG\\.[A-Za-z0-9_-]{22}\\.[A-Za-z0-9_-]{43}", "SendGrid key", 0}, {"ya29\\.[0-9A-Za-z_-]{20,}", "Google OAuth token", 0},
        {"eyJ[A-Za-z0-9_-]{10,}\\.eyJ[A-Za-z0-9_-]{10,}\\.[A-Za-z0-9_-]{10,}", "JWT", 0},
        {"-----BEGIN PGP PRIVATE KEY BLOCK", "PGP private key", 0},
        {"(password|passwd|api_?key|secret)[[:space:]]*[=:][[:space:]]*[\"'][A-Za-z0-9_/+=.@!#$%^&*-]{8,}[\"']", "hard-coded password/key", 1},
        {"[MN][A-Za-z0-9]{23}\\.[A-Za-z0-9_-]{6}\\.[A-Za-z0-9_-]{27}", "Discord token", 0},
        {"SK[0-9a-fA-F]{32}", "Twilio API key", 0},
        {"key-[0-9a-zA-Z]{32}", "Mailgun key", 0},
        {"dop_v1_[a-f0-9]{64}", "DigitalOcean token", 0},
        {"DefaultEndpointsProtocol=https;AccountName=[^;]+;AccountKey=[A-Za-z0-9+/=]{40,}", "Azure storage key", 0},
        {NULL, NULL, 0}};
    static regex_t compiled[48]; static const char *whats[48]; static int ncomp, ready;
    if (!ready) {
        ncomp = 0;
        for (int i = 0; rx[i].re && ncomp < 48; i++) {
            if (regcomp(&compiled[ncomp], rx[i].re, REG_EXTENDED | REG_NOSUB | (rx[i].icase ? REG_ICASE : 0)) == 0) {
                whats[ncomp] = rx[i].what; ncomp++;
            }
        }
        ready = 1;
    }
    for (int i = 0; i < ncomp; i++)
        if (regexec(&compiled[i], d, 0, NULL, 0) == 0) return whats[i];
    /* high-entropy values in assignments (key = "...", key: ...): a long run of letters, digits and + / _ - that mixes upper case,
     * lower case and digits and uses many different characters. Plain words, hashes and repeated text do not qualify. */
    for (const char *p = d; *p; p++) {
        if (*p != '=' && *p != ':') continue;
        const char *q = p + 1; while (*q == ' ' || *q == '\t' || *q == '"' || *q == '\'') q++;
        int seen[256] = {0}, distinct = 0, up = 0, lo = 0, dg = 0, len = 0;
        for (; (*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') || *q == '+' || *q == '/' || *q == '_' || *q == '-'; q++, len++) {
            unsigned char ch = (unsigned char)*q; if (!seen[ch]++) distinct++;
            if (ch >= 'A' && ch <= 'Z') up = 1; else if (ch >= 'a' && ch <= 'z') lo = 1; else if (ch >= '0' && ch <= '9') dg = 1;
        }
        int need = (len < 64 ? len : 64) * 45 / 100; if (need < 18) need = 18;
        if (len >= 32 && len <= 512 && up && lo && dg && distinct >= need) return "high-entropy secret-looking value";
        if (q > p) p = q - 1;
    }
    return NULL;
}
/* allow lines: plain path (any content) or path@sha256hex (only that exact content) */
static int in_allow(const char *allow, const char *path, const char *content_hash) {
    if (!allow) return 0;
    size_t pl = strlen(path); const char *l = allow;
    while (*l) {
        const char *e = strchr(l, '\n'); size_t n = e ? (size_t)(e - l) : strlen(l);
        while (n && (l[n-1] == '\r' || l[n-1] == ' ')) n--;
        if (n == pl && !strncmp(l, path, n)) return 1;
        if (n > pl + 1 && l[pl] == '@' && !strncmp(l, path, pl) && content_hash && n == pl + 1 + 64 && !strncmp(l + pl + 1, content_hash, 64))
            return 1;
        if (!e) break;
        l = e + 1;
    }
    return 0;
}
static int secrets_ok(Man *w, Chg *c, int nc) {
    char *allow = rd(".bio/secrets-allow", NULL); Buf rep = {0}; int bad = 0;
    for (int i = 0; i < nc; i++) {
        if (c[i].c == 'D') continue;
        Ent *e = mfind(w, c[i].p); if (!e || e->mode == 160000 || e->mode == 120000) continue;
        if (in_allow(allow, c[i].p, e->h)) continue;
        const char *why = NULL;
        if (name_is_secret(c[i].p)) why = "secret-looking file name";
        else {
            char op[200]; struct stat os; obj_path(e->h, op);
            if (stat(op, &os) == 0 && os.st_size < (2 << 20)) {
                size_t n; char *d = get(e->h, &n);
                if (!memchr(d, 0, n)) why = secret_content(d);
                free(d);
            }
        }
        if (why) { bf(&rep, "  %s  (%s)\n", c[i].p, why); bad++; }
    }
    if (!bad) return 1;
    fprintf(stderr, "bio: not saved - possible secrets in this save:\n%s", rep.d);
    fprintf(stderr, "Keep them out: add the file to .gitignore.   They are fine: bio save -f   (or list the path in .bio/secrets-allow)\n");
    return 0;
}
/* ---- Git LFS: bio can't store those files properly yet, so refuse instead of corrupting them ---- */
static int lfs_ok(Chg *c, int nc) {
    char *ga = rd(".gitattributes", NULL); if (!ga || !strstr(ga, "filter=lfs")) return 1;
    int bad = 0; char *l = ga;
    while (*l) {
        char *e = strchr(l, '\n'); if (e) *e = 0;
        if (strstr(l, "filter=lfs")) {
            char *pat = xs(l); char *sp = strpbrk(pat, " \t"); if (sp) *sp = 0;
            const char *pp = pat[0] == '/' ? pat + 1 : pat;
            for (int i = 0; i < nc; i++) {
                if (c[i].c == 'D') continue;
                const char *b = strrchr(c[i].p, '/'); b = b ? b + 1 : c[i].p;
                if (strchr(pp, '/') ? gm(pp, c[i].p) : gm(pp, b)) { if (!bad) fprintf(stderr, "bio: these files are tracked by Git LFS, which bio can't store yet:\n"); fprintf(stderr, "  %s\n", c[i].p); bad++; }
            }
            free(pat);
        }
        if (!e) break;
        l = e + 1;
    }
    if (bad) fprintf(stderr, "Commit them with git instead:  git add <file> && git commit   (bio will pick the commit up)\n");
    return !bad;
}
/* ---- git hooks (pre-commit, commit-msg, post-commit; honours core.hooksPath) ---- */
static int run_hook(const char *name, const char *arg) {
    if (!isdir(".git") || !have_git()) return 0;
    char *o = cap(NULL, "git config --get core.hooksPath 2>/dev/null"); trim(o);
    char *dir = *o ? (o[0] == '/' ? xs(o) : fmt("%s/%s", root, o)) : fmt("%s/.git/hooks", root);
    char *p = fmt("%s/%s", dir, name);
    if (access(p, X_OK)) return 0;
    char *q = shq(p), *a = arg ? shq(arg) : xs("");
    return run("%s %s", q, a);
}

/* ---- plugins ---- */
/* the plugin header, embedded so a single "cc bio.c" still works.  "make" builds it from bio_plugin.h instead;
 * "make check" fails when the two copies differ. */
#ifdef BIO_USE_INC
static const char PLUGIN_H[] =
#include "plugin_h.inc"
;
#else
static const char PLUGIN_H[] =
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

typedef struct bio_api {
    int version; const char *root, *cwd;
    const char *(*head)(void); const char *(*branch)(void);
    int (*sh)(const char *, ...); char *(*sh_out)(const char *, ...);
    int (*changes)(void (*)(char, const char *, void *), void *);
    char *(*file_at)(const char *, const char *, size_t *);
    int (*history)(int, void (*)(const char *, const char *, long, const char *, void *), void *);
    int (*save)(const char *); void (*fail)(const char *, ...);
    const char *extensions;
} bio_api;
static const char *api_head(void) { return head_commit(); }
static const char *api_branch(void) { return cur_branch(); }
PF(1, 2) static int api_sh(const char *f, ...) {
    va_list a; va_start(a, f); char *cmd = NULL; if (vasprintf(&cmd, f, a) < 0) die("out of memory"); va_end(a);
    return run("%s", cmd);
}
PF(1, 2) static char *api_sh_out(const char *f, ...) {
    va_list a; va_start(a, f); char *cmd = NULL; if (vasprintf(&cmd, f, a) < 0) die("out of memory"); va_end(a);
    return cap(NULL, "%s", cmd);
}
static int api_changes(void (*cb)(char, const char *, void *), void *u) {
    Man h = {0}, w = {0}; Chg *c; mload(head_commit(), &h); scan_all(&w, 0); int n = mdiff(&h, &w, &c);
    for (int i = 0; i < n; i++) cb(c[i].c, c[i].p, u);
    return n;
}
static char *api_file_at(const char *rev, const char *path, size_t *len) {
    char t[65]; const char *r = rev;
    if (!r || !strcmp(r, "HEAD")) { r = head_commit(); if (!r) return NULL; strcpy(t, r); }
    else if (!resolve(r, t)) return NULL;
    Man m = {0}; mload(t, &m); Ent *e = mfind(&m, path);
    if (!e || e->mode == 160000) return NULL;
    return get(e->h, len);
}
static int api_history(int limit, void (*cb)(const char *, const char *, long, const char *, void *), void *u) {
    char *h = head_commit(); int n = 0;
    while (h && (limit <= 0 || n < limit)) {
        Cm c; rcm(h, &c); cb(h, c.author ? c.author : "", c.ts, c.msg, u); n++;
        h = c.np ? xs(c.par[0]) : NULL;
    }
    return n;
}
static int api_save(const char *msg) { int e = explicit_save; explicit_save = 0; int r = save_impl(msg, 1); explicit_save = e; return r; }
PF(1, 2) static void api_fail(const char *f, ...) {
    va_list a; va_start(a, f); fprintf(stderr, "bio: "); vfprintf(stderr, f, a); fputc('\n', stderr); va_end(a); exit(1);
}
static const char *ext_dir(void);
static bio_api the_api;
static const bio_api *api(void) {
    if (!the_api.version) {
        the_api = (bio_api){1, root, origcwd, api_head, api_branch, api_sh, api_sh_out, api_changes, api_file_at, api_history, api_save, api_fail, ext_dir()};
    }
    return &the_api;
}
/* ---- global settings (like git's --global config): one small file, not tied to any repository ----
 * file:   $BIO_CONFIG, else <home>/.bio-settings   lines like:   extensions=/some/folder
 * bio config                  show settings        bio config extensions <folder>   choose the extensions folder */
static int is_abs_path(const char *p) {
    return p[0] == '/' || p[0] == '\\' || (isalpha((unsigned char)p[0]) && p[1] == ':' && (p[2] == '/' || p[2] == '\\'));
}
static const char *home_dir(void) {
    static char hd[PATH_MAX]; if (hd[0]) return hd;
    const char *h = getenv("HOME");
    if (!h || !*h || !strcmp(h, "/")) h = getenv("USERPROFILE");             /* Windows shells (MSYS2, Git Bash, Cygwin) */
    if (!h || !*h || !strcmp(h, "/")) { struct passwd *pw = getpwuid(getuid()); h = (pw && pw->pw_dir && *pw->pw_dir) ? pw->pw_dir : NULL; }
    if ((!h || !strcmp(h, "/")) && getuid() == 0) h = "/root";
    if (!h || !*h) return NULL;
    snprintf(hd, sizeof hd, "%s", h); return hd;
}
/* "~/x" -> home/x ; relative -> relative to where the user is ; absolute (/x or C:\x) stays */
static char *abs_user_path(const char *p) {
    char *r;
    if (p[0] == '~' && (p[1] == 0 || p[1] == '/' || p[1] == '\\')) { const char *h = home_dir(); if (!h) die("cannot find your home folder for '%s'", p); r = fmt("%s%s", h, p + 1); }
    else if (is_abs_path(p)) r = xs(p);
    else r = fmt("%s/%s", origcwd, p);
    size_t l = strlen(r); while (l > 1 && (r[l - 1] == '/' || r[l - 1] == '\\') && !(l == 3 && r[1] == ':')) r[--l] = 0;
    return r;
}
static char *config_path(void) {
    const char *e = getenv("BIO_CONFIG"); if (e && *e) return abs_user_path(e);
    const char *h = home_dir(); return h ? fmt("%s/.bio-settings", h) : NULL;
}
static char *config_get(const char *key) {
    char *cp = config_path(); if (!cp) return NULL; char *d = rd(cp, NULL); free(cp); if (!d) return NULL;
    size_t kl = strlen(key); char *val = NULL;
    for (char *l = d; *l; ) {
        char *e = strchr(l, '\n'); if (e) *e = 0;
        size_t n = strlen(l); while (n && (l[n-1] == '\r' || l[n-1] == ' ')) l[--n] = 0;
        if (!strncmp(l, key, kl) && l[kl] == '=') { free(val); val = xs(l + kl + 1); }
        if (!e) break; l = e + 1;
    }
    free(d); return val;
}
static void config_set(const char *key, const char *value) {
    char *cp = config_path(); if (!cp) die("cannot find your home folder (set BIO_CONFIG=/some/file)");
    char *d = rd(cp, NULL); Buf b = {0}; size_t kl = strlen(key);
    for (char *l = d ? d : (char *)""; *l; ) {
        char *e = strchr(l, '\n'); size_t n = e ? (size_t)(e - l) : strlen(l);
        if (!(n > kl && !strncmp(l, key, kl) && l[kl] == '=') && n) { bp(&b, l, n); bs(&b, "\n"); }
        if (!e) break; l = e + 1;
    }
    bf(&b, "%s=%s\n", key, value); wr(cp, b.d, b.n, 0644); free(cp);
}
/* the extensions folder, first match wins:  $BIO_EXTENSIONS  >  "bio config extensions"  >  <home>/extensions */
static char extdir[PATH_MAX];
static int ext_find(void) {
    if (extdir[0]) return 1;
    char *p = NULL; const char *e = getenv("BIO_EXTENSIONS");
    if (e && *e) p = abs_user_path(e);
    if (!p) { char *c = config_get("extensions"); if (c && *c) p = abs_user_path(c); free(c); }
    if (!p) { const char *h = home_dir(); if (!h) return 0; p = fmt("%s/extensions", h); }
    snprintf(extdir, sizeof extdir, "%s", p); free(p); return 1;
}
static const char *ext_dir(void) {
    if (!ext_find()) die("cannot find your home folder: choose the folder with  bio config extensions <folder>");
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
    if (!*n) return 0;
    for (; *n; n++) if (!isalnum((unsigned char)*n) && *n != '_' && *n != '-') return 0;
    return 1;
}
static int plug_exists(const char *name) {
    if (!valid_plugin_name(name) || !ext_find()) return 0;
    char *p = fmt("%s/%s.c", ext_dir(), name); int ok = exists(p); free(p); return ok;
}
static void plug_header(void) {
    char *hp = fmt("%s/bio_plugin.h", ext_dir()); int existed = isdir(ext_dir()); mkpar(hp); mkdir(ext_dir(), 0777);
    if (!existed) chmod(ext_dir(), 0700);   /* a folder we just made is ours alone, whatever the umask (002 makes it 0775) */
    { struct stat est; if (stat(ext_dir(), &est) == 0 && (est.st_uid != geteuid() || (est.st_mode & 022))) die("the extensions folder %s must belong to you and must not be writable by others (it holds code bio runs)", ext_dir()); }
    char *cur = rd(hp, NULL);
    if (!cur || strcmp(cur, PLUGIN_H)) wrs(hp, PLUGIN_H);
    free(cur); free(hp);
}
/* compile when the source (or bio's header) changed since the last build, then load it */
static void *plug_load(const char *name, int force, int quiet) {
    plug_header();
    const char *ed = ext_dir();
    char *src = fmt("%s/%s.c", ed, name), *so = fmt("%s/build/%s." SO_EXT, ed, name), *hf = fmt("%s/build/%s.hash", ed, name);
    size_t n; char *code = rd(src, &n); if (!code) { if (!quiet) fprintf(stderr, "bio: no plugin '%s'\n", name); return NULL; }
    const char *cc = getenv("CC"); if (!cc || !*cc) cc = "cc";
    Buf key = {0}; bp(&key, code, n); bs(&key, PLUGIN_H); bs(&key, cc); char hh[65]; hashhex(key.d, key.n, hh);
    char *old = readline(hf);
    if (force || !old || strcmp(old, hh) || !exists(so)) {
        { char *bd = fmt("%s/build", ed); mkdir(bd, 0777); free(bd); }
        char *log = fmt("%s/build/%s.log", ed, name);
        char *qs = shq(src), *qo = shq(so), *ql = shq(log);
        if (!quiet) fprintf(stderr, "bio: building plugin '%s'...\n", name);
        char *qi = shq(ed);
        int rc = run("%s " SO_FLAGS " -O2 -Wall -I%s -o %s %s 2>%s", cc, qi, qo, qs, ql);
        if (rc) {
            char *e = rd(log, NULL); fprintf(stderr, "bio: plugin '%s' does not compile:\n%s", name, e ? e : "(no output)");
            unlink(hf); return NULL;
        }
        char *s = fmt("%s\n", hh); wrs(hf, s);
    }
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "bio: cannot load plugin '%s': %s\n", name, dlerror()); return NULL; }
    const int *pv = (const int *)dlsym(h, "bio_plugin_api");
    if (pv && *pv > 1) { fprintf(stderr, "bio: plugin '%s' was written for a newer bio (plugin API %d, this bio has 1)\n", name, *pv); dlclose(h); return NULL; }
    return h;
}
static int plug_run(const char *name, int argc, char **argv) {
    void *h = plug_load(name, 0, 0); if (!h) return 1;
    int (*fn)(const bio_api *, int, char **) = (int (*)(const bio_api *, int, char **))dlsym(h, "bio_run");
    if (!fn) { fprintf(stderr, "bio: plugin '%s' has no bio_run()\n", name); return 1; }
    char **av = xm((argc + 2) * sizeof(char *)); av[0] = (char *)name; for (int i = 0; i < argc; i++) av[i + 1] = argv[i]; av[argc + 1] = NULL;
    return fn(api(), argc + 1, av);
}
static int pcmp2(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int plug_names(char ***out) {
    DIR *D = opendir(ext_dir()); char **v = NULL; int n = 0; if (!D) { *out = NULL; return 0; }
    struct dirent *e;
    while ((e = readdir(D))) {
        size_t l = strlen(e->d_name); if (l < 3 || strcmp(e->d_name + l - 2, ".c")) continue;
        char *nm = xs(e->d_name); nm[l - 2] = 0; if (!valid_plugin_name(nm)) { free(nm); continue; }
        v = xr(v, (n + 1) * sizeof(char *)); v[n++] = nm;
    }
    closedir(D); if (n) qsort(v, n, sizeof(char *), pcmp2); *out = v; return n;
}
/* run bio_before_save / bio_after_save of every plugin; before-hooks can cancel the save */
static int plug_hooks(int after, const char *id, const char *msg) {
    char **names; int n = plug_names(&names);
    for (int i = 0; i < n; i++) {
        void *h = plug_load(names[i], 0, 1);
        if (!h) {
            if (!after) { fprintf(stderr, "bio: save cancelled - plugin '%s' does not work (fix it, remove it: bio plugin rm %s, or skip plugins once: bio save --no-plugins)\n", names[i], names[i]); return 0; }
            continue;
        }
        if (!after) {
            int (*fn)(const bio_api *, const char *) = (int (*)(const bio_api *, const char *))dlsym(h, "bio_before_save");
            if (fn && fn(api(), msg)) { fprintf(stderr, "bio: save cancelled by plugin '%s'\n", names[i]); return 0; }
        } else {
            void (*fn)(const bio_api *, const char *, const char *) = (void (*)(const bio_api *, const char *, const char *))dlsym(h, "bio_after_save");
            if (fn) fn(api(), id, msg);
        }
    }
    return 1;
}
static int cmd_config(char **a, int n) {
    if (!n) {
        char *cp = config_path(); char *c = config_get("extensions");
        printf("settings file : %s\nextensions    : %s%s\n", cp ? cp : "(none)", ext_find() ? ext_dir() : "(unknown)",
               getenv("BIO_EXTENSIONS") ? "   (from $BIO_EXTENSIONS)" : (c && *c) ? "   (from bio config)" : "   (default: <home>/extensions)");
        return 0;
    }
    if (!strcmp(a[0], "extensions")) {
        if (n == 1) { puts(ext_dir()); return 0; }
        if (!strcmp(a[1], "--reset")) { config_set("extensions", ""); puts("extensions folder is back to the default"); return 0; }
        char *p = abs_user_path(a[1]); config_set("extensions", p); printf("extensions folder: %s\n", p);
        if (!isdir(p)) printf("(it does not exist yet; bio makes it when you run: bio plugin new <name>)\n");
        return 0;
    }
    die("usage: bio config [extensions [<folder> | --reset]]");
    return 1;
}
/* names a new plugin may not take: bio's own commands (and their short forms) and the common git subcommands bio passes through */
static int reserved_cmd(const char *x) {
    static const char *const r[] = {
        "help", "version", "who", "config", "make", "init", "clone", "save", "commit", "c", "s", "status", "st", "d", "diff", "show",
        "restore", "verify", "tidy", "l", "log", "br", "branch", "sw", "switch", "checkout", "co", "back", "undo", "redo", "merge",
        "link", "push", "pull", "sync", "reflog", "plugin", "plugins", "grep", "ignore", "amend",
        "add", "rm", "mv", "reset", "rebase", "stash", "tag", "fetch", "remote", "cherry-pick", "revert", "bisect", "blame", "clean",
        "describe", "gc", "fsck", "ls-files", "ls-tree", "cat-file", "rev-parse", "rev-list", "shortlog", "submodule", "worktree",
        "apply", "am", "archive", "bundle", "format-patch", "notes", "prune", "update-ref", "whatchanged", "difftool", "mergetool",
        "range-diff", "annotate", "sparse-checkout", "maintenance", "hash-object", "symbolic-ref", "for-each-ref", "name-rev", NULL };
    for (int i = 0; r[i]; i++) if (!strcmp(x, r[i])) return 1;
    return 0;
}
static int cmd_plugin(char **a, int n) {
    const char *sub = n ? a[0] : "list";
    if (!strcmp(sub, "new")) {
        if (n < 2 || !valid_plugin_name(a[1])) die("usage: bio plugin new <name>   (letters, digits, - and _)");
        if (reserved_cmd(a[1])) die("'%s' is already a command (one of bio's own or a git command): pick another plugin name", a[1]);
        plug_header(); char *p = fmt("%s/%s.c", ext_dir(), a[1]);
        if (exists(p)) die("plugin '%s' already exists", a[1]);
        char *t = fmt(
"#include \"bio_plugin.h\"\n#include <stdio.h>\n\nconst char *bio_help = \"%s: show what changed since the last save\";\n\n"
"static void show(char kind, const char *path, void *user) { (void)user; printf(\"  %%c  %%s\\n\", kind, path); }\n\n"
"/* bio %s ...   */\nint bio_run(const bio_api *bio, int argc, char **argv) {\n    (void)argc; (void)argv;\n"
"    int n = bio->changes(show, NULL);\n    printf(\"%%d change(s) on %%s\\n\", n, bio->branch() ? bio->branch() : \"(old version)\");\n    return 0;\n}\n\n"
"/* optional: return non-zero to cancel a save\nint bio_before_save(const bio_api *bio, const char *message) { return 0; }\n*/\n", a[1], a[1]);
        wrs(p, t); printf("created %s\nEdit it, then run:  bio %s   (it compiles by itself)\n", p, a[1]); return 0;
    }
    if (!strcmp(sub, "list")) {
        char **names; int c = plug_names(&names);
        if (!c) { printf("no plugins yet in %s\nMake one:  bio plugin new <name>\n", ext_dir()); return 0; }
        for (int i = 0; i < c; i++) {
            void *h = plug_load(names[i], 0, 1); const char *help = h ? (const char *)dlsym(h, "bio_help") : NULL;
            const char *hp = help ? *(const char *const *)dlsym(h, "bio_help") : (h ? "" : "(does not compile - run: bio plugin build)");
            printf("  %-14s %s\n", names[i], hp);
        }
        return 0;
    }
    if (!strcmp(sub, "build")) {
        char **names; int c; if (n > 1) { names = &a[1]; c = 1; } else c = plug_names(&names); int bad = 0;
        for (int i = 0; i < c; i++) { if (!plug_load(names[i], 1, 0)) bad++; else printf("built %s\n", names[i]); }
        return bad ? 1 : 0;
    }
    if (!strcmp(sub, "rm")) {
        if (n < 2 || !valid_plugin_name(a[1])) die("usage: bio plugin rm <name>");
        char *p = fmt("%s/%s.c", ext_dir(), a[1]), *s = fmt("%s/build/%s." SO_EXT, ext_dir(), a[1]), *hh = fmt("%s/build/%s.hash", ext_dir(), a[1]);
        if (!exists(p)) die("no plugin '%s'", a[1]);
        unlink(p); unlink(s); unlink(hh); printf("removed %s\n", a[1]); return 0;
    }
    if (!strcmp(sub, "path")) { puts(ext_dir()); return 0; }
    die("usage: bio plugin [new <name> | list | build [name] | rm <name> | path]");
    return 1;
}

/* ================= commands ================= */
/* one bio command at a time per folder.
 * Preferred: flock() on .bio/LOCK. The system drops the lock when the process dies, so there is never a stale lock to clean up.
 * Fallback (no flock, or a file system that refuses it): .bio/LOCK holds the pid of the running command. */
static char lockpath[PATH_MAX + 16]; static int lock_mine;   /* 1: flock held, 2: pid file held */
static void lock_release(void) { if (lock_mine == 2) unlink(lockpath); lock_mine = 0; }
static void lock_signal(int sg) { if (lock_mine == 2) unlink(lockpath); _exit(128 + sg); }
#ifdef BIO_HAVE_FLOCK
/* 1 = taken, 0 = still busy after about 10 s, -1 = flock cannot be used here */
static int lock_try_flock(void) {
    int fd = open(lockpath, O_CREAT | O_RDWR, 0644); if (fd < 0) return -1;
    int fl = fcntl(fd, F_GETFD); if (fl >= 0) fcntl(fd, F_SETFD, fl | FD_CLOEXEC);   /* hooks and plugins must not keep the lock alive */
    for (int tries = 0; tries < 100; tries++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
            char b[32]; int l = snprintf(b, sizeof b, "%ld\n", (long)getpid());      /* only informational: the lock is the flock */
            if (ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 && write(fd, b, l) < 0) {}
            lock_mine = 1; return 1;                                                  /* fd stays open until the process ends */
        }
        if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) { close(fd); return -1; }
        usleep(100000);
    }
    close(fd); return 0;
}
#endif
/* remove a lock whose owner is gone. Two commands that both see the same dead owner must not both delete and re-create:
 * only the one holding the short-lived .reap guard may unlink, and only if the file still names that same dead pid. */
static void lock_reap(long deadpid) {
    char *g = fmt("%s.reap", lockpath); struct stat st;
    int fd = open(g, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) { if (!stat(g, &st) && time(NULL) - st.st_mtime > 5) unlink(g); free(g); return; }   /* busy, or left by a crash: retry */
    close(fd);
    char *o = readline(lockpath);
    if (o && atol(o) == deadpid && kill((pid_t)deadpid, 0) != 0 && errno == ESRCH) unlink(lockpath);
    unlink(g); free(g);
}
static void lock_take(void) {
    if (getenv("BIO_LOCKED")) return;                 /* a git hook or plugin started by bio itself */
    snprintf(lockpath, sizeof lockpath, "%s/.bio/LOCK", root);
    int got = 0;
#ifdef BIO_HAVE_FLOCK
    int f = lock_try_flock();
    if (f == 0) die("another bio command is running in this folder (wait for it to finish)");
    got = f > 0;
#endif
    for (int tries = 0; !got && tries < 100; tries++) {
        int fd = open(lockpath, O_CREAT | O_EXCL | O_WRONLY, 0644);
        if (fd >= 0) {
            char b[32]; int l = snprintf(b, sizeof b, "%ld\n", (long)getpid()); if (write(fd, b, l) < 0) {} close(fd);
            lock_mine = 2; got = 1; break;
        }
        char *o = readline(lockpath); long pid = o ? atol(o) : 0;
        if (pid > 0 && kill((pid_t)pid, 0) != 0 && errno == ESRCH) { lock_reap(pid); continue; }   /* the owner is gone */
        if (!o && !exists(lockpath)) continue;
        usleep(100000);
    }
    if (!got) die("another bio command is running in this folder (if not, delete .bio/LOCK)");
    atexit(lock_release); setenv("BIO_LOCKED", "1", 1);
    signal(SIGINT, lock_signal); signal(SIGTERM, lock_signal); signal(SIGHUP, lock_signal);
}
static void require_repo(void) { 
    char d[PATH_MAX];
    if (!getcwd(d, sizeof d)) die("cannot read current folder");
    for (;;) {
        char *p = fmt("%s/.bio", d); int ok = isdir(p); free(p);
        if (ok) {
            struct stat bst; char *bp2 = fmt("%s/.bio", d);
            if (stat(bp2, &bst) == 0 && bst.st_uid != geteuid()) die("refusing to use %s: it belongs to another user", bp2);
            free(bp2); strcpy(root, d); if (chdir(root)) die("cannot enter %s", root); return;
        }
        char *s = strrchr(d, '/');
        if (!s || (s == d && d[1] == 0)) break;
        if (s == d) d[1] = 0; else *s = 0;
    }
    die("not a bio folder here. Start one with:  bio make");
}

static void make_dirs(void) {
    mkdir(".bio", 0700); mkdir(".bio/obj", 0777); mkdir(".bio/refs", 0777); mkdir(".bio/map", 0777);
    mkdir(".bio/map/b2g", 0777); mkdir(".bio/map/g2b", 0777);
    wrs(".bio/HEAD", "ref: main\n");
}
static int cmd_make(void) {
    if (isdir(".bio")) { puts(tr("already a bio folder")); return 0; }
    make_dirs();
    if (!getcwd(root, sizeof root)) die("cannot read current folder");
    load_ignore(); sync_import();
    if (head_commit()) { printf("bio folder created (history imported from git)\n"); }
    else puts("bio folder created. Next:  bio save \"first version\"");
    return 0;
}

static char *auto_msg(Chg *c, int n) {
    Buf b = {0}; bs(&b, "update ");
    if (n <= 3) { for (int i = 0; i < n; i++) { if (i) bs(&b, ", "); const char *s = strrchr(c[i].p, '/'); bs(&b, s ? s + 1 : c[i].p); } }
    else bf(&b, "%d files", n);
    return b.d;
}
static int save_impl(const char *msg, int quiet) {
    Man w = {0}, h = {0}; scan_all(&w, 1);
    char *hc = head_commit(); mload(hc, &h);
    char *mh = readline(".bio/MERGE_HEAD"), *gm = NULL;
    if (!mh && isdir(".git") && have_git() && exists(".git/MERGE_HEAD")) {
        char *sha = readline(".git/MERGE_HEAD"), b[65];
        if (sha && import_rev(sha) && map_get("g2b", sha, b)) gm = xs(b);
        unlink(".git/MERGE_HEAD"); unlink(".git/MERGE_MSG"); unlink(".git/MERGE_MODE");
    }
    Chg *c; int nc = mdiff(&h, &w, &c);
    if (!nc && !mh && !gm) { if (!quiet) puts(tr("nothing to save: everything is already saved")); return 0; }
    char *m = (msg && *msg) ? xs(msg) : mh ? xs("finish merge") : gm ? xs("merge") : auto_msg(c, nc);
    if (explicit_save || guard_mode) {
        if (!lfs_ok(c, nc)) { save_rc = 1; save_blocked = 1; return 0; }
        if (!opt_force && !secrets_ok(&w, c, nc)) { save_rc = 1; save_blocked = 1; return 0; }
        /* B7: refuse unresolved conflict markers while a merge is in progress */
        if (!opt_force && (mh || gm)) {
            int bad = 0; Buf rep = {0};
            for (int i = 0; i < nc; i++) {
                if (c[i].c == 'D') continue;
                Ent *e = mfind(&w, c[i].p); if (!e || e->mode == 160000 || e->mode == 120000) continue;
                size_t ln; char *d = get(e->h, &ln);
                if (d && !memchr(d, 0, ln < 4096 ? ln : 4096) &&
                    (strstr(d, "<<<<<<<") || strstr(d, ">>>>>>>") || strstr(d, "======="))) {
                    bf(&rep, "  %s\n", c[i].p); bad++;
                }
                free(d);
            }
            if (bad) {
                fprintf(stderr, "bio: not saved - unresolved conflict markers in %d file%s:\n%s", bad, bad == 1 ? "" : "s", rep.d);
                fprintf(stderr, "Fix them, or force with: bio save -f\n");
                free(rep.d); save_rc = 1; save_blocked = 1; return 0;
            }
            free(rep.d);
        }
        if (!opt_noplug && !plug_hooks(0, NULL, m)) { save_rc = 1; save_blocked = 1; return 0; }
    }
    if (explicit_save) {
        if (!opt_nohook && isdir(".git") && have_git()) {
            run("git add -A >/dev/null 2>&1");
            int hrc = run_hook("pre-commit", NULL);
            if (hrc) { run("git reset -q >/dev/null 2>&1"); fprintf(stderr, "bio: not saved - the pre-commit hook failed (skip it with: bio save -n)\n"); save_rc = 1; return 0; }
            char *mf = fmt("%s\n", m); wrs(".git/COMMIT_EDITMSG", mf);
            hrc = run_hook("commit-msg", ".git/COMMIT_EDITMSG");
            if (hrc) { run("git reset -q >/dev/null 2>&1"); fprintf(stderr, "bio: not saved - the commit-msg hook rejected the message\n"); save_rc = 1; return 0; }
            char *nm = readline(".git/COMMIT_EDITMSG"); if (nm && *nm) m = nm;
        }
        /* hooks (formatters, plugins) may have changed files: look again, so the commit holds what is on disk now */
        { Man w2 = {0}; scan_all(&w2, 1); Chg *c2; int d = mdiff(&w, &w2, &c2);
          if (d) {
              w = w2; nc = mdiff(&h, &w, &c);
              if (!opt_force && !secrets_ok(&w, c2, d)) { save_rc = 1; save_blocked = 1; return 0; }
              if (!nc && !mh && !gm) { if (!quiet) puts(tr("nothing to save: everything is already saved")); return 0; }
          } }
    }
    Buf tb = {0}; mser(&w, &tb); char t[65]; put(tb.d, tb.n, t);
    char *par[2]; int np = 0; if (hc) par[np++] = hc; if (mh) par[np++] = mh; if (gm) par[np++] = gm;
    char out[65]; mkcommit(t, par, np, m, out);
    if (explicit_save) { char *s2 = fmt("%s\n", out); wrs(".bio/LAST_SAVE", s2); }
    char *br = cur_branch(); advance(out); unlink(".bio/MERGE_HEAD");
    if (!quiet) {
        printf("saved %.8s on %s: %s (%d file%s changed)\n", out, br ? br : "(detached)", m, nc, nc == 1 ? "" : "s");
        if (!br) puts("note: you are not on a branch. Keep this with:  bio br <name>");
    }
    return 1;
}
/* the automatic save before push, pull, sw, merge and back: same secrets/LFS/plugin checks as bio save.
 * If the check refuses, the command stops here and nothing is pushed, switched or merged. */
static void autosave(const char *msg) {
    guard_mode = 1; save_blocked = 0;
    int r = save_impl(msg, 1);
    guard_mode = 0;
    if (save_blocked) die("stopped: your unsaved changes were not checked clean. Fix them, or override with -f (push/pull: --force-save)");
    if (r) puts("(unsaved changes were saved first)");
}
/* -f / --force-save: take the override flag out of a command's arguments (push/pull only accept --force-save: -f there belongs to git) */
static void take_force(char ***a, int *n, int allow_short) {
    char **o = *a; int k = 0;
    for (int i = 0; i < *n; i++) {
        if (!strcmp(o[i], "--force-save") || (allow_short && !strcmp(o[i], "-f"))) { opt_force = 1; continue; }
        o[k++] = o[i];
    }
    *n = k;
}
static int cmd_save(char **a, int n) {
    int amend = 0;
    while (n && a[0][0] == '-' && a[0][1]) {
        if (!strcmp(a[0], "-f") || !strcmp(a[0], "--force")) opt_force = 1;
        else if (!strcmp(a[0], "-n") || !strcmp(a[0], "--no-verify")) opt_nohook = 1;
        else if (!strcmp(a[0], "--no-plugins")) opt_noplug = 1;
        else if (!strcmp(a[0], "--amend")) amend = 1;
        else if (!strcmp(a[0], "-m") && n > 1) { a++; n--; break; }
        else if (!strcmp(a[0], "--")) { a++; n--; break; }   /* everything after -- is the message, even if it starts with - */
        else die("unknown option '%s' for save (a message that starts with - goes after --: bio save -- \"-fix\")", a[0]);
        a++; n--;
    }
    char *msg = join(a, n); explicit_save = 1; unlink(".bio/LAST_SAVE");
    if (amend) {
        char *hc = head_commit(); if (!hc) die("nothing to amend");
        Cm old; rcm(hc, &old);
        if (!msg || !*msg) msg = xs(old.msg ? old.msg : "");
        /* rebuild tip with same parents, new tree from working copy */
        Man w = {0}; scan_all(&w, 1); Buf tb = {0}; mser(&w, &tb); char th[65]; put(tb.d, tb.n, th);
        char *pars[16]; int np = old.np; for (int i = 0; i < np; i++) pars[i] = old.par[i];
        char nh[65]; mkcommit(th, pars, np, msg, nh);
        char *br = cur_branch(); if (br) ref_set(br, nh); else set_head_commit(nh);
        char *s = fmt("%s\n", nh); wrs(".bio/LAST_SAVE", s); free(s);
        printf("amended %.8s -> %.8s\n", hc, nh);
        sync_export();
        return 0;
    }
    int saved = save_impl(msg, 0); explicit_save = 0;
    if (saved) {
        sync_export();
        run_hook("post-commit", NULL);
        char *id = readline(".bio/LAST_SAVE"); if (!opt_noplug) plug_hooks(1, id ? id : "", msg);
    }
    return save_rc;
}
/* status/diff/log: bio's own words are versions and numbers. Any other -flag is an error, unless this is a git folder:
 * then the whole command goes to git (so `bio d --stat` or `bio log --oneline` just work). "--" ends the flags;
 * what follows is taken as plain words. Returns when there is nothing to forward; the "--" itself is removed. */
static void flags_or_git(const char *cmd, const char *gitsub, char ***a, int *n) {
    char **o = *a;
    for (int i = 0; i < *n; i++) {
        if (!strcmp(o[i], "--")) { for (int j = i; j + 1 < *n; j++) o[j] = o[j + 1]; (*n)--; return; }
        if (o[i][0] != '-' || !o[i][1]) continue;
        if (!isdir(".git") || !have_git()) die("unknown option '%s' for %s (see: bio help)", o[i], cmd);
        sync_export();
        if (chdir(origcwd)) die("cannot go back to your folder");
        Buf b = {0}; bf(&b, "git %s", gitsub);
        for (int k = 0; k < *n; k++) { char *q = shq(o[k]); bf(&b, " %s", q); }
        int rc = run("%s", b.d);
        if (chdir(root)) die("cannot enter %s", root);
        sync_import(); exit(rc);
    }
}
static int cmd_status(char **a, int n) {
    int quiet = 0, porcelain = 0;
    for (int i = 0; i < n; i++) {
        if (!strcmp(a[i], "-q") || !strcmp(a[i], "--quiet")) quiet = 1;
        else if (!strcmp(a[i], "--porcelain")) porcelain = 1;
        else if (a[i][0] == '-') die("unknown option '%s' for status", a[i]);
    }
    char *b = cur_branch(); Man h = {0}, w = {0}; Chg *c;
    mload(head_commit(), &h); scan_all(&w, 0); int nc = mdiff(&h, &w, &c);
    if (porcelain) {
        for (int i = 0; i < nc; i++) printf("%c %s\n", c[i].c, c[i].p);
        return nc ? 1 : 0;
    }
    if (!quiet) {
        if (b) printf("branch: %s\n", b); else { char *hc = head_commit(); printf("viewing old version %.8s (detached). Return with: bio sw <branch>\n", hc ? hc : "none"); }
        if (exists(".bio/MERGE_HEAD")) puts("merge in progress: fix the conflicts, then run: bio save");
        if (!nc) puts(tr("everything saved"));
        for (int i = 0; i < nc; i++) printf("  %c  %s\n", c[i].c, c[i].p);
    }
    return nc ? 1 : 0;
}
static char *tmpwrite(const char *d, size_t n) {
    const char *td = getenv("TMPDIR"); if (!td || !*td) td = "/tmp";   /* Termux/Android has no /tmp */
    char *t = fmt("%s/bio_XXXXXX", td); int fd = mkstemp(t); if (fd < 0) die("cannot make temp file in %s (set TMPDIR)", td);
    if (n && write(fd, d, n) != (ssize_t)n) die("temp write failed");
    close(fd); return t;
}
static void fmtdate(long ts, char *out, size_t n) {
    time_t t = ts; struct tm tm;
    if (!localtime_r(&t, &tm)) { snprintf(out, n, "%s", "(bad date)      "); return; }   /* a damaged timestamp must not crash a listing */
    strftime(out, n, "%Y-%m-%d %H:%M", &tm);
}
/* the first w characters of s (UTF-8 code points, not bytes), padded with spaces to w characters. Never cuts a character in half;
 * a broken byte sequence is shown as '?'. Used to keep columns straight for names in any script (Arabic, Chinese, ...). */
static void pad_cp(const char *s, int w, char *out, size_t on) {
    size_t o = 0; int cp = 0;
    while (*s && cp < w) {
        unsigned char c = (unsigned char)*s; int l = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0, ok = l > 0;
        for (int i = 1; ok && i < l; i++) if (((unsigned char)s[i] & 0xC0) != 0x80) ok = 0;   /* also stops at the end of the string */
        if (!ok) { if (o + 2 > on) break; out[o++] = '?'; s++; cp++; continue; }
        if (o + l + 1 > on) break;
        memcpy(out + o, s, l); o += l; s += l; cp++;
    }
    while (cp < w && o + 1 < on) { out[o++] = ' '; cp++; }
    out[o] = 0;
}
static char *rel_to_root(const char *p);
/* color + pager for tty output */
static int use_color(void) { return isatty(1) && !getenv("NO_COLOR"); }
static FILE *pager_start(void) {
    if (!isatty(1)) return stdout;
    const char *p = getenv("BIO_PAGER"); if (!p || !*p) p = "less -R";
    FILE *f = popen(p, "w"); return f ? f : stdout;
}
static void pager_end(FILE *f) { if (f && f != stdout) pclose(f); }
/* bio d            unsaved changes
 * bio d <a>        version a  ->  your files now
 * bio d <a> <b>    version a  ->  version b
 * bio d --stat / bio d <file> */
/* size of a stored version (stored whole, so the file size is the content size); -1 if it is not there */
static long long obj_size(const char *id) { char op[200]; obj_path(id, op); struct stat s; return stat(op, &s) == 0 ? (long long)s.st_size : -1; }
static int cmd_diff(char **av, int ac) {
    int want_stat = 0; char **args = av; int nac = ac;
    for (int i = 0; i < nac; ) {
        if (!strcmp(args[i], "--stat")) { want_stat = 1; for (int j = i; j + 1 < nac; j++) args[j] = args[j + 1]; nac--; continue; }
        i++;
    }
    Man h = {0}, w = {0}; Chg *c; char t[65]; int wv = 0;
    char *only[8]; int nonly = 0;   /* bio d [a] [b] <file>...: names that are not versions limit the diff to those files */
    while (nac > 0 && nonly < 8) { char tt[65]; if (resolve(args[nac - 1], tt)) break; only[nonly++] = rel_to_root(args[nac - 1]); nac--; }
    if (nac >= 1) { if (!resolve(args[0], t)) die("cannot find '%s'", args[0]); mload(t, &h); } else mload(head_commit(), &h);
    if (nac >= 2) { if (!resolve(args[1], t)) die("cannot find '%s'", args[1]); mload(t, &w); wv = 1; } else scan_all(&w, 0);
    int n = mdiff(&h, &w, &c);
    for (int k = 0; k < nonly; k++) { struct stat fs0; if (!mfind(&h, only[k]) && !mfind(&w, only[k]) && stat(only[k], &fs0)) die("cannot find '%s' (not a version, not a file)", only[k]); }
    if (nonly) { int kept = 0; for (int i = 0; i < n; i++) { int keep = 0; for (int k = 0; k < nonly; k++) { size_t l = strlen(only[k]); if (!strcmp(c[i].p, only[k]) || (!strncmp(c[i].p, only[k], l) && c[i].p[l] == '/')) keep = 1; } if (keep) c[kept++] = c[i]; } n = kept; }
    if (!n) { puts(tr("no changes")); return 0; }
    if (want_stat) {
        for (int i = 0; i < n; i++) printf(" %c  %s\n", c[i].c, c[i].p);
        printf(" %d file%s changed\n", n, n == 1 ? "" : "s");
        return 0;
    }
    FILE *out = pager_start();
    int col = use_color();
    for (int i = 0; i < n; i++) {
        Ent *e = mfind(&h, c[i].p), *x = mfind(&w, c[i].p);
        if ((e && e->mode == 160000) || (x && x->mode == 160000)) { fprintf(out, "submodule %s changed\n", c[i].p); continue; }
        { /* big files are never loaded into memory or fed to diff: just say so */
          long long so = e ? obj_size(e->h) : 0, sn = 0;
          if (x) { if (wv) sn = obj_size(x->h); else { struct stat fs; sn = stat(c[i].p, &fs) == 0 ? (long long)fs.st_size : 0; } }
          if (so > (long long)BIG_FILE || sn > (long long)BIG_FILE) {
              fprintf(out, "big file %s: %s (%lld -> %lld bytes)\n", c[i].c == 'A' ? "added" : c[i].c == 'D' ? "deleted" : "changed", c[i].p, so, sn); fflush(out); continue; } }
        char *la = fmt("a/%s", c[i].p), *lb = fmt("b/%s", c[i].p), *qa = shq(la), *qb = shq(lb); char *old = NULL, *nw = NULL;
        if (e) { size_t l; char *d = get(e->h, &l); old = tmpwrite(d, l); }
        char *q = NULL;
        if (wv) { if (x) { size_t l; char *d = get(x->h, &l); nw = tmpwrite(d, l); } q = nw ? shq(nw) : xs("/dev/null"); }
        else q = shq(c[i].p);
        char *qo = old ? shq(old) : xs("/dev/null");
        char *diffcmd = NULL;
        if (c[i].c == 'A') diffcmd = fmt("diff -u --label /dev/null --label %s -- /dev/null %s", qb, q);
        else if (c[i].c == 'D') diffcmd = fmt("diff -u --label %s --label /dev/null -- %s /dev/null", qa, qo);
        else diffcmd = fmt("diff -u --label %s --label %s -- %s %s", qa, qb, qo, q);
        FILE *dp = popen(diffcmd, "r");
        if (dp) {
            char line[4096];
            while (fgets(line, sizeof line, dp)) {
                if (col) {
                    if (line[0] == '+') fprintf(out, "\033[32m%s\033[0m", line);
                    else if (line[0] == '-') fprintf(out, "\033[31m%s\033[0m", line);
                    else if (line[0] == '@') fprintf(out, "\033[36m%s\033[0m", line);
                    else fputs(line, out);
                } else fputs(line, out);
            }
            pclose(dp);
        }
        free(diffcmd);
        if (old) unlink(old);
        if (nw) unlink(nw);
    }
    pager_end(out);
    return 0;
}
/* a path typed by the user (relative to the folder they are in) -> relative to the bio folder */
static char *rel_to_root(const char *p) {
    if (p[0] == '/') { size_t rl = strlen(root); if (!strncmp(p, root, rl) && p[rl] == '/') return xs(p + rl + 1); return xs(p); }
    while (!strncmp(p, "./", 2)) p += 2;
    size_t rl = strlen(root), ol = strlen(origcwd);
    if (ol > rl && !strncmp(origcwd, root, rl) && origcwd[rl] == '/') return fmt("%s/%s", origcwd + rl + 1, p);
    return xs(p);
}
static int cmd_show(char **a, int n) {
    int patch = 0;
    for (int i = 0; i < n; ) {
        if (!strcmp(a[i], "-p") || !strcmp(a[i], "--patch")) { patch = 1; for (int j = i; j + 1 < n; j++) a[j] = a[j + 1]; n--; }
        else i++;
    }
    char t[65];
    if (n) { if (!resolve(a[0], t)) die("cannot find '%s'", a[0]); }
    else { char *hc = head_commit(); if (!hc) die("nothing saved yet"); strcpy(t, hc); }
    Cm c; rcm(t, &c); char d[40]; fmtdate(c.ts, d, sizeof d);
    char au[200]; snprintf(au, sizeof au, "%s", c.author ? c.author : ""); { char *gt = strrchr(au, '>'); if (gt) gt[1] = 0; }
    printf("version %s\nby      %s\ndate    %s\n\n    %s\n\n", t, au, d, c.msg ? c.msg : "");
    Man cur = {0}, par = {0}; Chg *ch; mload(t, &cur); if (c.np) mload(c.par[0], &par);
    int k = mdiff(&par, &cur, &ch);
    for (int i = 0; i < k; i++) printf("  %c  %s\n", ch[i].c, ch[i].p);
    printf("%d file%s changed\n", k, k == 1 ? "" : "s");
    if (patch && k) {
        char *av2[3] = { t, c.np ? c.par[0] : NULL, NULL };
        /* show patch of this version vs its first parent (or empty) */
        if (c.np) { char *args[2] = { c.par[0], t }; cmd_diff(args, 2); }
        else { char *args[1] = { t }; cmd_diff(args, 1); }
        (void)av2;
    }
    return 0;
}
static void undo_push(const char *id);
/* keep everything that is not saved yet on the undo stack (so a command that overwrites files can be taken back) */
static void backup_unsaved(void) {
    Man h = {0}, w = {0}; Chg *c; char *hc = head_commit(); mload(hc, &h); scan_all(&w, 1);
    if (mdiff(&h, &w, &c)) {
        Buf tb = {0}; mser(&w, &tb); char bt[65], bk[65]; put(tb.d, tb.n, bt);
        char *par[1] = {hc}; mkcommit(bt, par, hc ? 1 : 0, "backup before restore", bk); undo_push(bk);
        printf("your unsaved work is backed up as %.8s (get a file back with: bio restore %.8s <file>)\n", bk, bk);
    }
}
static int cmd_restore(char **a, int n) {
    if (n < 2) die("usage: bio restore <version> <file>...   (get files back from an older version)");
    char t[65]; if (!resolve(a[0], t)) die("cannot find '%s'", a[0]);
    Man m = {0}; mload(t, &m); int bad = 0;
    backup_unsaved();   /* restore overwrites files: first keep everything that is not saved yet, like bio undo does */
    for (int i = 1; i < n; i++) {
        char *p = rel_to_root(a[i]); size_t l = strlen(p); while (l > 1 && p[l - 1] == '/') p[--l] = 0; int hit = 0;
        if (!safe_rel(p)) { fprintf(stderr, "bio: not touching '%s'\n", a[i]); bad = 1; continue; }
        for (int k = 0; k < m.n; k++)
            if (!strcmp(m.e[k].path, p) || (!strncmp(m.e[k].path, p, l) && m.e[k].path[l] == '/')) { write_ent(&m.e[k]); hit = 1; printf("restored %s\n", m.e[k].path); }
        if (!hit) { fprintf(stderr, "bio: '%s' is not in version %.8s\n", a[i], t); bad = 1; }
    }
    if (!bad) puts("(these are now unsaved changes: bio save keeps them, bio undo drops them)");
    return bad;
}
/* bio tidy: delete saved data that no branch, undo step or merge needs any more (and is older than 14 days) */
/* bio reflog [n|all]: every move of a branch or of HEAD, newest first */
static int cmd_reflog(char **a, int n) {
    long lim = 30; if (n && !strcmp(a[0], "all")) lim = -1; else if (n && atol(a[0]) > 0) lim = atol(a[0]);
    char *d = rd(".bio/reflog", NULL); if (!d || !*d) { puts(tr("nothing logged yet")); return 0; }
    long cnt = 0; char **ls = NULL; size_t nl = 0;
    for (char *l = d; *l; ) { char *e = strchr(l, '\n'); if (e) *e = 0; if (*l) { ls = realloc(ls, (nl + 1) * sizeof *ls); if (!ls) die("out of memory"); ls[nl++] = l; } if (!e) break; l = e + 1; }
    for (size_t i = nl; i-- > 0 && (lim < 0 || cnt < lim); cnt++) {
        char *l = xs(ls[i]), *f[5] = {0}; int k = 0; char *sv;
        for (char *t = strtok_r(l, " ", &sv); t && k < 5; t = strtok_r(NULL, " ", &sv)) f[k++] = t;
        if (k < 5) { free(l); continue; }
        time_t tt = (time_t)atol(f[0]); struct tm *tm = localtime(&tt); char ts[32] = "?";
        if (tm) strftime(ts, sizeof ts, "%Y-%m-%d %H:%M", tm);
        printf("%s  %-10s %-12s %.8s -> %.8s\n", ts, f[1], f[2], f[3], f[4]);
        free(l);
    }
    free(ls); return 0;
}
static long clean_stale(int rm);
static int cmd_tidy(char **a, int n) {
    int yes = n && (!strcmp(a[0], "-y") || !strcmp(a[0], "--yes"));
    { long st = clean_stale(yes); if (st) printf(yes ? "removed %ld stale temporary file%s\n" : "%ld stale temporary file%s can be removed (bio tidy -y)\n", st, st == 1 ? "" : "s"); }
    Set roots = {0}, commits = {0}, keep = {0};
    load_refs(); for (int i = 0; i < nrefs; i++) sadd(&roots, refs[i].h);
    char *hc = head_commit(); if (hc) sadd(&roots, hc);
    static const char *one[] = {".bio/MERGE_HEAD", ".bio/LAST_SAVE", NULL};
    for (int i = 0; one[i]; i++) { char *r = readline(one[i]); if (r && is_id(r)) sadd(&roots, r); }
    { char *rl = rd(".bio/reflog", NULL), *sv; time_t lim = time(NULL) - 90 * 86400;   /* the reflog keeps old versions alive for 90 days */
      if (rl) for (char *l = strtok_r(rl, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) {
          char *f[5] = {0}, *sv2; int k = 0; for (char *t = strtok_r(l, " ", &sv2); t && k < 5; t = strtok_r(NULL, " ", &sv2)) f[k++] = t;
          if (k == 5 && (time_t)atol(f[0]) >= lim) { if (is_id(f[3])) sadd(&roots, f[3]); if (is_id(f[4])) sadd(&roots, f[4]); } } }
    { char *u = rd(".bio/UNDO", NULL), *sv; if (u) for (char *l = strtok_r(u, "\n", &sv); l; l = strtok_r(NULL, "\n", &sv)) if (is_id(l)) sadd(&roots, l); }
    for (int i = 0; i < roots.c; i++) if (roots.used[i]) { char p[200]; obj_path(roots.k[i], p); if (exists(p)) ancestors(roots.k[i], &commits); }
    for (int i = 0; i < commits.c; i++) if (commits.used[i]) {
        Cm c; rcm(commits.k[i], &c); sadd(&keep, commits.k[i]);
        if (!sadd(&keep, c.tree)) continue;   /* tree already visited: skip reloading its manifest */
        Man m = {0}; mload_tree(c.tree, &m); for (int k = 0; k < m.n; k++) sadd(&keep, m.e[k].h);
        mfree(&m);
    }
    DIR *D = opendir(".bio/obj"); if (!D) die("no objects folder");
    long drop = 0, young = 0, kept = 0; double bytes = 0; time_t now = time(NULL); struct dirent *e;
    while ((e = readdir(D))) {
        if (strlen(e->d_name) != 2 || e->d_name[0] == '.') continue;
        char *dp = fmt(".bio/obj/%s", e->d_name); DIR *E = opendir(dp); if (!E) { free(dp); continue; }
        struct dirent *f;
        while ((f = readdir(E))) {
            if (f->d_name[0] == '.') continue;
            char full[80]; snprintf(full, sizeof full, "%s%s", e->d_name, f->d_name);
            if (strlen(full) != 64 || shas(&keep, full)) { kept++; continue; }
            char *fp = fmt("%s/%s", dp, f->d_name); struct stat st;
            if (stat(fp, &st) != 0) { free(fp); continue; }
            if (now - st.st_mtime < 14 * 86400) { young++; free(fp); continue; }
            drop++; bytes += (double)st.st_size;
            if (yes) {
                char *mp = fmt(".bio/map/b2g/%s", full), *g = readline(mp);
                if (g && strlen(g) == 40) { char *gp = fmt(".bio/map/g2b/%s", g); unlink(gp); free(gp); }
                unlink(mp); free(mp); unlink(fp);
            }
            free(fp);
        }
        closedir(E); if (yes) rmdir(dp); free(dp);
    }
    closedir(D);
    if (yes) printf("removed %ld unused object%s, freed %.1f MB (%ld still needed, %ld too recent to remove)\n", drop, drop == 1 ? "" : "s", bytes / 1048576.0, kept, young);
    else printf("%ld unused object%s (%.1f MB) could be removed; %ld are needed, %ld are too recent.\n%s", drop, drop == 1 ? "" : "s", bytes / 1048576.0, kept, young,
                drop ? "Remove them with:  bio tidy -y\n" : "");
    return 0;
}
/* ---- stale temp files: .bio-tmp-* next to files, .bio/obj/.tmp-PID and .imp-PID. Removed once they are over an hour old
 * (and, for the PID ones, the process is gone). Run by tidy and verify. ---- */
static int pid_alive(long pid) { return pid > 0 && (kill((pid_t)pid, 0) == 0 || errno == EPERM); }
static long stale_n;
static void stale_walk(const char *dir, int rm) {
    DIR *D = opendir(dir[0] ? dir : "."); if (!D) return;
    struct dirent *e; time_t now = time(NULL);
    while ((e = readdir(D))) {
        const char *nm = e->d_name; if (!strcmp(nm, ".") || !strcmp(nm, "..") || !strcmp(nm, ".git")) continue;
        char *p = dir[0] ? fmt("%s/%s", dir, nm) : xs(nm); struct stat st;
        if (lstat(p, &st)) { free(p); continue; }
        if (S_ISDIR(st.st_mode)) stale_walk(p, rm);
        else if (now - st.st_mtime > 3600) {
            int stale = 0;
            if (!strncmp(nm, ".bio-tmp-", 9)) stale = 1;
            else if (!strncmp(dir, ".bio/obj", 8) && (!strncmp(nm, ".tmp-", 5) || !strncmp(nm, ".imp-", 5))) stale = !pid_alive(atol(nm + 5));
            if (stale) { stale_n++; if (rm) unlink(p); }
        }
        free(p);
    }
    closedir(D);
}
static long clean_stale(int rm) { stale_n = 0; stale_walk("", rm); return stale_n; }
static int repair_blob_from_git(const char *bio_id) {
    char g[41]; if (!map_get("b2g", bio_id, g)) return 0;
    char out[65]; if (!import_blob(g, out)) return 0;
    return !strcmp(out, bio_id);
}
static int cmd_verify(char **a, int n) {
    int repair = 0;
    for (int i = 0; i < n; i++) if (!strcmp(a[i], "--repair")) repair = 1;
    { long st = clean_stale(1); if (st) printf("removed %ld stale temporary file%s\n", st, st == 1 ? "" : "s"); }
    DIR *D = opendir(".bio/obj"); if (!D) die("no objects folder"); long ok = 0, bad = 0; struct dirent *e;
    while ((e = readdir(D))) {
        if (strlen(e->d_name) != 2 || e->d_name[0] == '.') continue;
        char *dp = fmt(".bio/obj/%s", e->d_name); DIR *E = opendir(dp);
        if (E) { struct dirent *f;
            while ((f = readdir(E))) {
                if (f->d_name[0] == '.') continue;
                char *fp = fmt("%s/%s", dp, f->d_name); char h[65];
                if (put_stream(fp, 0, h)) { char want[80]; snprintf(want, sizeof want, "%s%s", e->d_name, f->d_name);
                    if (strcmp(h, want)) { printf("damaged: %s\n", want); bad++; } else ok++; }
                else { printf("unreadable: %s\n", fp); bad++; }
                free(fp);
            }
            closedir(E);
        }
        free(dp);
    }
    closedir(D);
    /* walk every reachable commit: tree, parents, blobs must exist */
    Set roots = {0}, commits = {0};
    load_refs(); for (int i = 0; i < nrefs; i++) {
        char p[200]; obj_path(refs[i].h, p);
        if (!exists(p)) {
            printf("branch '%s' points to a missing version\n", refs[i].name); bad++;
            if (repair) { char gg[41]; if (map_get("b2g", refs[i].h, gg)) import_rev(gg); }
        } else sadd(&roots, refs[i].h);
    }
    char *hc = head_commit(); if (hc) sadd(&roots, hc);
    for (int i = 0; i < roots.c; i++) if (roots.used[i]) ancestors(roots.k[i], &commits);
    for (int i = 0; i < commits.c; i++) if (commits.used[i]) {
        char p[200]; obj_path(commits.k[i], p);
        if (!exists(p)) { printf("missing commit %.8s\n", commits.k[i]); bad++; continue; }
        Cm c; rcm(commits.k[i], &c);
        obj_path(c.tree, p); if (!exists(p)) { printf("missing tree %.8s (commit %.8s)\n", c.tree, commits.k[i]); bad++; }
        for (int j = 0; j < c.np; j++) { obj_path(c.par[j], p); if (!exists(p)) { printf("missing parent %.8s\n", c.par[j]); bad++; } }
        Man m = {0}; mload_tree(c.tree, &m);
        for (int k = 0; k < m.n; k++) {
            if (m.e[k].mode == 160000) continue;
            obj_path(m.e[k].h, p);
            if (!exists(p)) {
                printf("missing blob %.8s (%s)\n", m.e[k].h, m.e[k].path); bad++;
                if (repair && repair_blob_from_git(m.e[k].h)) { printf("  repaired %.8s from git\n", m.e[k].h); bad--; ok++; }
            }
        }
        mfree(&m);
    }
    printf("%ld object%s checked, %ld problem%s\n", ok + bad, ok + bad == 1 ? "" : "s", bad, bad == 1 ? "" : "s"); return bad ? 1 : 0;
}
static int cmd_log(char **a, int n) {
    int lim = 15, all = 0, graph = 0; const char *needle = NULL;
    for (int i = 0; i < n; i++) {
        if (!strcmp(a[i], "all") || !strcmp(a[i], "--all")) { all = 1; lim = 1 << 30; }
        else if (!strcmp(a[i], "--graph")) graph = 1;
        else if ((!strcmp(a[i], "-S") || !strcmp(a[i], "--grep") || !strcmp(a[i], "--author") || !strcmp(a[i], "--file")) && i + 1 < n) { needle = a[++i]; }
        else if (atoi(a[i]) > 0) lim = atoi(a[i]);
    }
    load_refs(); char *cb = cur_branch();
    Set seen = {0}; char **q = NULL; int qn = 0, qc = 0;
    if (all) { for (int i = 0; i < nrefs; i++) { q = xr(q, (++qc) * sizeof(char *)); q[qn++] = xs(refs[i].h); } }
    else { char *h = head_commit(); if (!h) { puts(tr("nothing saved yet")); return 0; } q = xm(sizeof(char *)); q[qn++] = xs(h); qc = 1; }
    int shown = 0;
    while (qn && shown < lim) {
        char *h = q[--qn];
        if (!sadd(&seen, h)) { free(h); continue; }
        Cm c; rcm(h, &c);
        char *first = xs(c.msg); char *nl = strchr(first, '\n'); if (nl) *nl = 0;
        int match = 1;
        if (needle) {
            match = 0;
            if (c.msg && strstr(c.msg, needle)) match = 1;
            if (c.author && strstr(c.author, needle)) match = 1;
            if (!match) { Man m = {0}; mload_tree(c.tree, &m); for (int k = 0; k < m.n; k++) if (strstr(m.e[k].path, needle)) { match = 1; break; } mfree(&m); }
        }
        if (match) {
            char d[32]; fmtdate(c.ts, d, sizeof d);
            char nm[256] = "", col[64]; if (c.author) { snprintf(nm, sizeof nm, "%s", c.author); char *lt = strstr(nm, " <"); if (lt) *lt = 0; }
            pad_cp(nm, 12, col, sizeof col);
            Buf dec = {0};
            for (int i = 0; i < nrefs; i++) if (!strcmp(refs[i].h, h)) { bs(&dec, dec.n ? ", " : " ("); bs(&dec, refs[i].name); if (cb && !strcmp(cb, refs[i].name)) bs(&dec, " *"); }
            if (dec.n) bs(&dec, ")");
            if (graph) printf("* ");
            printf("%.8s  %s  %s  %s%s\n", h, d, col, first, dec.d ? dec.d : "");
            if (graph && c.np > 1) for (int i = 1; i < c.np; i++) printf("|\\  parent %.8s\n", c.par[i]);
            shown++; free(dec.d);
        }
        free(first);
        for (int i = 0; i < c.np; i++) { if (qn == qc) { qc = qc ? qc * 2 : 16; q = xr(q, qc * sizeof(char *)); } q[qn++] = xs(c.par[i]); }
        free(h);
    }
    free(q);
    return 0;
}
static int cmd_branch(char **a, int n) {
    if (!n) { load_refs(); char *cb = cur_branch(); for (int i = 0; i < nrefs; i++) printf("%c %s\n", cb && !strcmp(cb, refs[i].name) ? '*' : ' ', refs[i].name); if (!nrefs) puts(tr("no branches yet (save something first)")); return 0; }
    if ((!strcmp(a[0], "-d") || !strcmp(a[0], "-D")) && n > 1) {
        int force = a[0][1] == 'D';
        char *cb = cur_branch(); if (cb && !strcmp(cb, a[1])) die("cannot delete the branch you are on");
        char *tip = ref_get(a[1]); if (!tip) die("no branch '%s'", a[1]);
        if (!force) {
            char *hc = head_commit();
            if (!hc || !is_anc(tip, hc)) die("branch '%s' has work that is not merged into the current branch. Merge it first, or delete it anyway with:  bio br -D %s", a[1], a[1]);
        }
        char *p = fmt(".bio/refs/%s", a[1]); unlink(p); free(p);
        if (isdir(".git") && have_git()) {   /* update-ref also removes it from packed-refs, so it cannot come back */
            char *q = shq(a[1]); run("git update-ref -d refs/heads/%s >/dev/null 2>&1", q); free(q);
        }
        p = fmt(".git/refs/heads/%s", a[1]); unlink(p); free(p);
        p = fmt(".bio/synced/%s", a[1]); unlink(p); free(p); div_clear(a[1]);
        reflog_add(a[1], tip, NULL);
        printf("deleted branch %s (it was at %.8s)\n", a[1], tip); return 0;
    }
    if ((!strcmp(a[0], "-m") || !strcmp(a[0], "--move") || !strcmp(a[0], "-M")) && n >= 3) {
        const char *old = a[1], *nw = a[2];
        if (!valid_name(nw)) die("bad branch name");
        char *tip = ref_get(old); if (!tip) die("no branch '%s'", old);
        if (ref_get(nw)) die("branch '%s' already exists", nw);
        ref_conflict_die(nw);
        ref_set(nw, tip);
        char *p = fmt(".bio/refs/%s", old); unlink(p); free(p);
        char *cb = cur_branch(); if (cb && !strcmp(cb, old)) set_head_branch(nw);
        if (isdir(".git") && have_git()) {
            char *qo = shq(old), *qn = shq(nw);
            run("git branch -m %s %s >/dev/null 2>&1", qo, qn); free(qo); free(qn);
        }
        p = fmt(".bio/synced/%s", old); char *s = readline(p); unlink(p); free(p);
        if (s) { p = fmt(".bio/synced/%s", nw); wrs(p, s); free(p); free(s); }
        div_clear(old); printf("renamed branch %s -> %s\n", old, nw); return 0;
    }
    if (!valid_name(a[0])) die("bad branch name");
    if (ref_get(a[0])) die("branch '%s' already exists", a[0]);
    ref_conflict_die(a[0]);
    char *h = head_commit();
    if (n >= 2) { char t[65]; if (!resolve(a[1], t)) die("cannot find start '%s'", a[1]); h = xs(t); }
    if (!h) die("save something first (bio save)");
    ref_set(a[0], h); printf("created branch %s (switch with: bio sw %s)\n", a[0], a[0]); return 0;
}
static void to_commit(const char *h) { Man m = {0}; mload(h, &m); restore_tree(&m); }
static int cmd_switch(char **a, int n) {
    take_force(&a, &n, 1);
    int create = 0; if (n && (!strcmp(a[0], "-c") || !strcmp(a[0], "-b"))) { create = 1; a++; n--; }
    if (!n) die("usage: bio sw [-c] <branch|id>");
    const char *name = a[0]; char *cb = cur_branch();
    if (create) {
        if (!valid_name(name)) die("bad branch name");
        if (ref_get(name)) die("branch '%s' already exists", name);
        ref_conflict_die(name);
        char *h = head_commit(); if (!h) die("save something first (bio save)");
        ref_set(name, h); set_head_branch(name); printf("on new branch %s\n", name); return 0;
    }
    char t[65];
    if (!resolve(name, t) && have_git() && isdir(".git") && valid_name(name)) {
        /* branch that exists only on a server: make a local copy, like git does */
        char *q = shq(name);
        char *o = cap(NULL, "git for-each-ref --format='%%(objectname)' \"refs/remotes/*/\"%s 2>/dev/null", q);
        char *nl = strchr(o, '\n'); if (nl) *nl = 0;
        char b[65];
        if (is_sha1(o) && import_rev(o) && map_get("g2b", o, b)) { ref_set(name, b); printf("created local branch %s from the server\n", name); }
    }
    if (!resolve(name, t)) die("no branch or version called '%s'", name);
    if (cb && !strcmp(cb, name)) { puts(tr("already there")); return 0; }
    autosave("autosave before switching");
    to_commit(t);
    char *r = ref_get(name);
    if (r) { set_head_branch(name); printf("on %s\n", name); } else { set_head_commit(t); printf("viewing %.8s (detached)\n", t); }
    return 0;
}
/* bio back            one version older
 * bio back ~N | -n N  N versions older
 * bio back <id|name>  that version (an id made only of digits, like 1234, is an id, not a count)
 * bio back N          (old habit) N versions older, but only when N is not the start of a real version id */
static int cmd_back(char **a, int n) {
    take_force(&a, &n, 1);
    char *h = head_commit(); if (!h) die("nothing saved yet");
    char t[65]; strcpy(t, h); int cnt = 0;
    const char *num = NULL;
    if (!n) cnt = 1;
    else if (!strcmp(a[0], "-n")) { if (n < 2) die("bio back -n needs a number"); num = a[1]; }
    else if (a[0][0] == '~' && a[0][1]) num = a[0] + 1;
    if (num) { char *e; long k = strtol(num, &e, 10); if (*e || k < 1 || k > 1000000) die("'%s' is not a number of versions", num); cnt = (int)k; }
    else if (n) {
        int digits = a[0][0] != 0; for (const char *p = a[0]; *p; p++) if (*p < '0' || *p > '9') digits = 0;
        if (resolve(a[0], t)) cnt = 0;
        else if (digits && strlen(a[0]) <= 4 && atoi(a[0]) > 0) cnt = atoi(a[0]);
        else die("cannot find '%s'", a[0]);
    }
    while (cnt-- > 0) { Cm c; rcm(t, &c); if (!c.np) die("no older version"); strcpy(t, c.par[0]); }
    autosave("autosave before going back");
    to_commit(t); set_head_commit(t);
    printf("now viewing %.8s. Return with: bio sw <branch>\n", t); return 0;
}
/* .bio/UNDO is a stack: one version id per line, newest last (keeps the last 20) */
static void undo_push(const char *id) {
    char *old = rd(".bio/UNDO", NULL); Buf b = {0}; int k = 0, keep = 19;
    if (old) { int lines = 0; for (char *p = old; *p; p++) if (*p == '\n') lines++; int skip = lines > keep ? lines - keep : 0;
        for (char *l = old; *l; ) { char *e = strchr(l, '\n'); if (!e) break; if (k++ >= skip) bp(&b, l, e - l + 1); l = e + 1; } }
    bs(&b, id); bs(&b, "\n"); wr(".bio/UNDO", b.d, b.n, 0644);
}
static char *undo_peek(void) {
    char *d = rd(".bio/UNDO", NULL); if (!d) return NULL; trim(d); if (!*d) return NULL;
    char *l = strrchr(d, '\n'); return l ? l + 1 : d;
}
static void undo_drop(void) {
    size_t n; char *d = rd(".bio/UNDO", &n); if (!d) return; while (n && d[n-1] == '\n') d[--n] = 0;
    char *l = strrchr(d, '\n'); if (l) { l[1] = 0; wr(".bio/UNDO", d, strlen(d), 0644); } else unlink(".bio/UNDO");
}
static int cmd_undo(char **a, int n) {
    Man h = {0}, w = {0}; Chg *c; char *hc = head_commit(); mload(hc, &h); scan_all(&w, 1);
    int nc = mdiff(&h, &w, &c);
    if (!nc && !exists(".bio/MERGE_HEAD")) { puts(tr("nothing to undo")); return 0; }
    Buf tb = {0}; mser(&w, &tb); char t[65], out[65]; put(tb.d, tb.n, t);
    char *par[1] = {hc}; mkcommit(t, par, hc ? 1 : 0, "undo backup", out); undo_push(out);
    if (!n) { restore_tree(&h); unlink(".bio/MERGE_HEAD"); }
    else for (int i = 0; i < n; i++) {
        char *p = rel_to_root(a[i]); size_t l = strlen(p); while (l > 1 && p[l-1] == '/') p[--l] = 0; int hit = 0;
        if (!safe_rel(p)) { fprintf(stderr, "bio: not touching '%s'\n", a[i]); continue; }
        for (int k = 0; k < h.n; k++) if (!strcmp(h.e[k].path, p) || (!strncmp(h.e[k].path, p, l) && h.e[k].path[l] == '/')) { write_ent(&h.e[k]); hit = 1; }
        if (!hit) { no_link_parents(p); unlink(p); rmpar(p); }
    }
    puts(tr("undone. Changed your mind?  bio redo")); return 0;
}
static int cmd_redo(void) {
    char *u = undo_peek(); if (!u) die("nothing to redo");
    if (is_dirty()) die("you have unsaved changes: save them or undo first");
    to_commit(u); undo_drop(); puts(tr("restored what undo threw away")); return 0;
}

static int sameent(Ent *a, Ent *b) { if (!a || !b) return !a && !b; return !strcmp(a->h, b->h) && a->mode == b->mode; }
static int pcmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static int cmd_merge(char **a, int n) {
    take_force(&a, &n, 1);
    if (!n) die("usage: bio merge <branch>");
    char th[65]; if (!resolve(a[0], th)) die("no branch '%s'", a[0]);
    if (exists(".bio/MERGE_HEAD")) die("finish the current merge first (bio save) or cancel it (bio undo)");
    if (!head_commit()) die("nothing saved yet");
    autosave("autosave before merge");
    char *oh = head_commit();
    if (!strcmp(oh, th)) { puts(tr("already up to date")); return 0; }
    char *base = merge_base(oh, th);
    if (base && !strcmp(base, th)) { puts(tr("already up to date")); return 0; }
    if (base && !strcmp(base, oh)) { to_commit(th); advance(th); printf("fast-forwarded to %.8s\n", th); return 0; }
    Man o = {0}, t = {0}, b = {0}; mload(oh, &o); mload(th, &t); if (base) mload(base, &b);
    int tot = o.n + t.n + b.n, np = 0; char **names = xm((tot + 1) * sizeof(char *));
    for (int i = 0; i < o.n; i++) names[np++] = o.e[i].path;
    for (int i = 0; i < t.n; i++) names[np++] = t.e[i].path;
    for (int i = 0; i < b.n; i++) names[np++] = b.e[i].path;
    qsort(names, np, sizeof(char *), pcmp);
    int conflicts = 0; Buf list = {0};
    for (int i = 0; i < np; i++) {
        if (i && !strcmp(names[i], names[i-1])) continue;
        const char *p = names[i]; Ent *eo = mfind(&o, p), *et = mfind(&t, p), *eb = mfind(&b, p);
        if (sameent(eo, et)) continue;
        if (sameent(eo, eb)) { if (et) write_ent(et); else { no_link_parents(p); unlink(p); rmpar(p); } continue; }
        if (sameent(et, eb)) continue;
        if ((eo && eo->mode == 160000) || (et && et->mode == 160000)) { conflicts++; bf(&list, "  %s (submodule; kept yours)\n", p); continue; }
        if (!eo && et) { write_ent(et); conflicts++; bf(&list, "  %s (deleted here, changed there; kept their version)\n", p); continue; }
        if (eo && !et) { conflicts++; bf(&list, "  %s (changed here, deleted there; kept yours)\n", p); continue; }
        if (obj_size(eo->h) > (long long)BIG_FILE || obj_size(et->h) > (long long)BIG_FILE || (eb && obj_size(eb->h) > (long long)BIG_FILE)) {
            conflicts++; bf(&list, "  %s (big file changed on both sides; kept yours)\n", p); continue; }
        size_t lo, lt, lb = 0; char *od = get(eo->h, &lo), *td = get(et->h, &lt), *bd = eb ? get(eb->h, &lb) : xs("");
        if (memchr(od, 0, lo) || memchr(td, 0, lt)) { conflicts++; bf(&list, "  %s (binary; kept yours)\n", p); continue; }
        int ok = 0;
        if (have_git()) {
            char *fo = tmpwrite(od, lo), *ft = tmpwrite(td, lt), *fb = tmpwrite(bd, lb);
            size_t ml; char *mg = cap(&ml, "git merge-file -p -L yours -L base -L theirs %s %s %s 2>/dev/null", fo, fb, ft);
            if (cap_rc >= 0 && cap_rc < 128) { no_link_parents(p); wr(p, mg, ml, wt_mode(eo->mode)); ok = 1; if (cap_rc > 0) { conflicts++; bf(&list, "  %s\n", p); } }
            unlink(fo); unlink(ft); unlink(fb);
        }
        if (!ok) {
            /* in-program line-based 3-way: conflict markers per changed region, not the whole file */
            Buf m = {0};
            /* split into lines */
            char **ol = NULL, **tl = NULL, **bl = NULL; int no = 0, nt = 0, nb = 0;
            { char *s = xm(lo + 1); memcpy(s, od, lo); s[lo] = 0;
              for (char *q = s; *q; ) { char *e = strchr(q, '\n'); if (e) *e = 0; ol = xr(ol, (no + 1) * sizeof(char *)); ol[no++] = q; if (!e) break; q = e + 1; } }
            { char *s = xm(lt + 1); memcpy(s, td, lt); s[lt] = 0;
              for (char *q = s; *q; ) { char *e = strchr(q, '\n'); if (e) *e = 0; tl = xr(tl, (nt + 1) * sizeof(char *)); tl[nt++] = q; if (!e) break; q = e + 1; } }
            { char *s = xm(lb + 1); memcpy(s, bd, lb); s[lb] = 0;
              for (char *q = s; *q; ) { char *e = strchr(q, '\n'); if (e) *e = 0; bl = xr(bl, (nb + 1) * sizeof(char *)); bl[nb++] = q; if (!e) break; q = e + 1; } }
            /* naive region walk: equal lines pass through; differing spans become one conflict block */
            int io = 0, it = 0, ib = 0, had = 0;
            while (io < no || it < nt) {
                if (io < no && it < nt && !strcmp(ol[io], tl[it])) {
                    bf(&m, "%s\n", ol[io]); io++; it++;
                    while (ib < nb && io > 0 && !strcmp(bl[ib], ol[io - 1])) ib++;
                    continue;
                }
                /* collect a conflict span */
                int so = io, st = it;
                while (io < no && (it >= nt || strcmp(ol[io], tl[it]))) io++;
                while (it < nt && (so >= no || (st < nt && strcmp(ol[so < no ? so : no - 1], tl[it])))) { /* advance theirs until match or end */
                    int matched = 0;
                    for (int k = so; k < no; k++) if (!strcmp(ol[k], tl[it])) { matched = 1; break; }
                    if (matched && it > st) break;
                    it++;
                }
                bs(&m, "<<<<<<< yours\n");
                for (int k = so; k < io; k++) bf(&m, "%s\n", ol[k]);
                bs(&m, "=======\n");
                for (int k = st; k < it; k++) bf(&m, "%s\n", tl[k]);
                bs(&m, ">>>>>>> theirs\n");
                had = 1;
            }
            free(ol); free(tl); free(bl);
            no_link_parents(p); wr(p, m.d, m.n, wt_mode(eo->mode));
            free(m.d);
            if (had) { conflicts++; bf(&list, "  %s\n", p); }
        }
    }
    if (conflicts) {
        char *s = fmt("%s\n", th); wrs(".bio/MERGE_HEAD", s);
        printf("merge needs your help in %d file%s:\n%s", conflicts, conflicts == 1 ? "" : "s", list.d);
        puts("fix them, then run: bio save     (or give up: bio undo)"); return 1;
    }
    Man w = {0}; scan_all(&w, 1); Buf tb = {0}; mser(&w, &tb); char tt[65], out[65]; put(tb.d, tb.n, tt);
    char *par[2] = {oh, th}; char *msg = fmt("merge %s", a[0]); mkcommit(tt, par, 2, msg, out); advance(out);
    printf("merged %s (%.8s)\n", a[0], out); return 0;
}

static int cmd_who(char **a, int n) {
    if (n < 2) { printf("you are: %s\n(set with: bio who <name> <email>)\n", ident()); return 0; }
    const char *h = home_dir(); char *name = clean_ident(join(a, n - 1)), *email = clean_ident(a[n-1]), *p = fmt("%s/.bioconfig", h ? h : ".");
    char *s = fmt("%s\n%s\n", name, email); wrs(p, s); printf("ok: %s <%s>\n", name, email); return 0;
}

/* ---- remotes ---- */
static char *first_remote(void) {
    char *r = cap(NULL, "git remote 2>/dev/null"); char *nl = strchr(r, '\n'); if (nl) *nl = 0;
    return *r ? r : NULL;
}
static int cmd_link(char **a, int n) {
    if (!n) die("usage: bio link <server-url>");
    if (a[0][0] == '-') die("bad address '%s'", a[0]);
    if (!have_git()) die("git is needed to talk to servers");
    sync_export();
    char *u = shq(a[0]);
    if (run("git remote get-url origin >/dev/null 2>&1") == 0) run("git remote set-url origin %s", u); else run("git remote add origin %s", u);
    printf("linked to %s\nNow: bio push\n", a[0]); return 0;
}
static int cmd_push(char **a, int n) {
    take_force(&a, &n, 0);
    if (!have_git()) die("git is needed to talk to servers");
    autosave("autosave before push");
    sync_export();
    char *rem = first_remote(); if (!rem) die("no server linked yet. Use:  bio link <url>");
    char *br = cur_branch(); if (!br) die("you are not on a branch");
    Buf cmd = {0};
    if (n) { bs(&cmd, "git push"); for (int i = 0; i < n; i++) { char *q = shq(a[i]); bf(&cmd, " %s", q); } }
    else if (run("git rev-parse --abbrev-ref --symbolic-full-name @{u} >/dev/null 2>&1") == 0) bs(&cmd, "git push");
    else { char *r = shq(rem), *b = shq(br); bf(&cmd, "git push -u %s %s", r, b); }
    return run("%s", cmd.d);
}
static int cmd_pull(char **a, int n) {
    take_force(&a, &n, 0);
    if (!have_git()) die("git is needed to talk to servers");
    autosave("autosave before pull");
    sync_export();
    Buf cmd = {0}; bs(&cmd, "git pull --no-rebase --no-edit");
    for (int i = 0; i < n; i++) { char *q = shq(a[i]); bf(&cmd, " %s", q); }
    int rc = run("%s", cmd.d); sync_import();
    if (rc) puts("if git reported conflicts: fix the files, then run  bio save");
    return rc;
}

/* ---- clone ---- */
static int ends(const char *s, const char *e) { size_t a = strlen(s), b = strlen(e); return a >= b && !strcasecmp(s + a - b, e); }
static int cmd_clone(char **a, int n) {
    if (!n) die("usage: bio clone <git url | .zip/.tar.gz url | video url | folder> [name]");
    const char *url = a[0]; char *dest;
    if (url[0] == '-') die("bad address '%s'", url);
    if (n > 1 && a[1][0] == '-') die("bad folder name '%s'", a[1]);
    if (n > 1) dest = xs(a[1]);
    else {
        char *u = xs(url); size_t l = strlen(u); while (l > 1 && u[l-1] == '/') u[--l] = 0;
        char *s = strrchr(u, '/'); if (!s) s = strrchr(u, ':'); char *b = s ? s + 1 : u; b = xs(b);
        char *q = strchr(b, '?'); if (q) *q = 0;
        const char *sx[] = {".git", ".zip", ".tar.gz", ".tgz"};
        for (int i = 0; i < 4; i++) if (ends(b, sx[i])) b[strlen(b) - strlen(sx[i])] = 0;
        dest = *b ? b : xs("bio-clone");
    }
    if (exists(dest)) die("'%s' already exists", dest);
    int video = strstr(url, "youtube.com") || strstr(url, "youtu.be") || strstr(url, "vimeo.com") || strstr(url, "tiktok.com") ||
                strstr(url, "twitter.com") || strstr(url, "x.com/") || ends(url, ".mp4") || ends(url, ".mkv") || ends(url, ".webm") || ends(url, ".mov");
    int web = !strncmp(url, "http://", 7) || !strncmp(url, "https://", 8);
    char *uq = shq(url), *dq = shq(dest); int rc = 0, gitclone = 0, archive = 0, folder = 0;
    if (video) {
        const char *tool = run("command -v yt-dlp >/dev/null 2>&1") == 0 ? "yt-dlp" : run("command -v youtube-dl >/dev/null 2>&1") == 0 ? "youtube-dl" : NULL;
        if (!tool) die("video download needs yt-dlp:  pip install yt-dlp");
        mkdir(dest, 0777);
        char *tpl = fmt("%s/%%(title)s.%%(ext)s", dest), *tq = shq(tpl);
        rc = run("%s -o %s -- %s", tool, tq, uq);
    } else if (ends(url, ".zip") || ends(url, ".tar.gz") || ends(url, ".tgz")) {
        char *tmp = tmpwrite("", 0), *tq = shq(tmp); int zip = ends(url, ".zip"); archive = 1;
        if (web) rc = run("curl -fL --proto '=http,https' --proto-redir '=http,https' --progress-bar -o %s -- %s || wget -O %s -- %s", tq, uq, tq, uq); else rc = run("cp -- %s %s", uq, tq);
        /* an archive is untrusted: refuse links and paths that leave the folder (a .git/.bio it carries is dropped below: a .git/config can run programs) */
        if (!rc) {
            int bad_path = zip ? run("unzip -Z1 %s | grep -Eq '(^/|(^|/)\\.\\.(/|$))'", tq) == 0 : run("tar tzf %s | grep -Eq '(^/|(^|/)\\.\\.(/|$))'", tq) == 0;
            if (bad_path) { unlink(tmp); die("the archive has paths that leave its folder; not extracting it"); }
            int has_link = zip ? run("unzip -Z %s | grep -q '^l'", tq) == 0 : run("tar tvzf %s | grep -q '^[lh]'", tq) == 0;
            if (has_link) { unlink(tmp); die("the archive contains links; extract it by hand if you trust it"); }
        }
        if (!rc) { mkdir(dest, 0777); rc = zip ? run("unzip -q -o %s -d %s", tq, dq) : run("tar xzf %s -C %s --no-same-owner --no-same-permissions", tq, dq); }
        unlink(tmp);
    } else if (isdir(url) && !isdir(fmt("%s/.git", url)) && !(exists(fmt("%s/HEAD", url)) && isdir(fmt("%s/objects", url)))) { rc = run("cp -a -- %s %s", uq, dq); folder = 1; }
    else { if (!have_git()) die("git is needed to clone git repositories"); rc = run("GIT_ALLOW_PROTOCOL=file:git:http:https:ssh git clone -- %s %s", uq, dq); gitclone = 1; }
    if (rc) die("download failed");
    if (chdir(dest)) die("cannot enter %s", dest);
    /* a git repository can ship a ".bio" folder (secrets-allow, nosync ...): that is never ours, so it goes before bio makes its own */
    if ((gitclone || archive) && exists(".bio")) { fprintf(stderr, "bio: the download contains a .bio folder; ignoring it\n"); run("rm -rf .bio"); }
    if (archive && exists(".git")) { fprintf(stderr, "bio: the archive contains a .git folder; ignoring it (use git clone to get the history)\n"); run("rm -rf .git"); }
    if (folder) {
        struct stat ls; if (lstat(".bio", &ls) == 0 && S_ISLNK(ls.st_mode)) run("rm -f .bio");
        if (isdir(".bio")) run("rm -rf .bio/secrets-allow .bio/nosync .bio/LOCK .bio/cache .bio/gitHEAD");
    }
    if (!isdir(".bio")) { make_dirs(); }
    if (!getcwd(root, sizeof root)) die("cannot read folder");
    load_ignore(); sync_import();
    if (!head_commit()) save_impl(fmt("first snapshot of %s", url), 1);
    sync_export();
    char *h = head_commit(); printf("cloned into %s (%.8s)\n", dest, h ? h : "-"); return 0;
}

static int cmd_sync(char **a, int n) {
    if (n && !strcmp(a[0], "off")) { wrs(".bio/nosync", "1\n"); puts(tr("git mirror off")); return 0; }
    if (n && !strcmp(a[0], "on")) { unlink(".bio/nosync"); sync_import(); sync_export(); puts(tr("git mirror on")); return 0; }
    int pb = n && !strcmp(a[0], "--prefer-bio"), pg = n && !strcmp(a[0], "--prefer-git");
    if (n && !pb && !pg) die("usage: bio sync [on|off|--prefer-bio [branch]|--prefer-git [branch]]");
    sync_import();
    if (pb || pg) {
        char *d = rd(".bio/diverged", NULL); int done = 0;
        for (char *l = d ? xs(d) : NULL, *sv = NULL, *ln = l ? strtok_r(l, "\n", &sv) : NULL; ln; ln = strtok_r(NULL, "\n", &sv)) {
            char *sp = strchr(ln, ' '); if (!sp) continue; *sp = 0; const char *name = ln, *rest = sp + 1;
            if (n > 1 && strcmp(a[1], name)) continue;
            const char *theirs = strrchr(rest, ' '); theirs = theirs ? theirs + 1 : rest;
            if (!valid_name(name)) continue;
            if (pg && is_id(theirs)) { ref_set(name, theirs);
                char *q = shq(name), *o = cap(NULL, "git rev-parse -q --verify refs/heads/%s 2>/dev/null", q); trim(o);
                if (is_sha1(o)) synced_set(name, theirs, o); free(o); free(q); }
            div_clear(name); done++;
            printf("%s: kept %s's version\n", name, pb ? "bio" : "git");
        }
        if (!done) puts(tr("nothing to settle"));
        nskips = 0;
    }
    sync_export(); puts(exists(".bio/nosync") ? "git mirror is off (bio sync on)" : "bio and .git are in sync"); return 0;
}
static int cmd_archive(char **a, int n) {
    if (!n) die("usage: bio archive <id> [out.zip|out.tar.gz]");
    char t[65]; if (!resolve(a[0], t)) die("cannot find '%s'", a[0]);
    const char *out = n > 1 ? a[1] : "archive.tar.gz";
    Man m = {0}; mload(t, &m);
    const char *td = getenv("TMPDIR"); if (!td || !*td) td = "/tmp";
    char *dir = fmt("%s/bio-arch-%ld", td, (long)getpid());
    run("mkdir -p %s", dir);
    for (int i = 0; i < m.n; i++) {
        if (m.e[i].mode == 160000) continue;
        char *dest = fmt("%s/%s", dir, m.e[i].path); mkpar(dest);
        size_t ln; char *d = get(m.e[i].h, &ln);
        if (m.e[i].mode == 120000) { symlink(d, dest); }
        else wr(dest, d, ln, wt_mode(m.e[i].mode));
        free(d); free(dest);
    }
    int rc;
    if (strstr(out, ".zip")) rc = run("cd %s && zip -qr %s .", dir, out[0] == '/' ? out : fmt("%s/%s", origcwd, out));
    else rc = run("cd %s && tar czf %s .", dir, out[0] == '/' ? out : fmt("%s/%s", origcwd, out));
    run("rm -rf %s", dir);
    if (rc) die("archive failed");
    printf("wrote %s from %.8s (%d files)\n", out, t, m.n);
    mfree(&m); return 0;
}
/* bio checkpoints                 list (1 = newest)
 * bio checkpoints <n>             the files in checkpoint n
 * bio checkpoints <n> <file>...   get files back from checkpoint n (your unsaved work is backed up first) */
static int cmd_checkpoints(char **a, int n) {
    DIR *D = opendir(".bio/checkpoints"); if (!D) { puts(tr("no checkpoints")); return 0; }
    struct dirent *e; char **names = NULL; int nn = 0;
    while ((e = readdir(D))) if (e->d_name[0] != '.' && strlen(e->d_name) > 65 && strchr(e->d_name, '-')) { names = xr(names, (nn + 1) * sizeof(char *)); names[nn++] = xs(e->d_name); }
    closedir(D);
    if (!nn) { puts(tr("no checkpoints")); return 0; }
    qsort(names, nn, sizeof(char *), (int(*)(const void*,const void*))strcmp);   /* oldest first: names start with the time */
    if (!n) {
        for (int i = nn - 1; i >= 0; i--) {
            time_t t = (time_t)atol(names[i]); char ds[32]; fmtdate(t, ds, sizeof ds);
            printf("%d  %s  %.8s\n", nn - i, ds, strchr(names[i], '-') + 1);
        }
        return 0;
    }
    int k = atoi(a[0]); if (k < 1 || k > nn) die("no checkpoint %s (see: bio checkpoints)", a[0]);
    const char *th = strchr(names[nn - k], '-') + 1; Man m = {0}; mload_tree(th, &m);
    if (n == 1) { for (int i = 0; i < m.n; i++) puts(m.e[i].path); return 0; }
    backup_unsaved(); int bad = 0;
    for (int i = 1; i < n; i++) {
        char *p = rel_to_root(a[i]); size_t l = strlen(p); while (l > 1 && p[l - 1] == '/') p[--l] = 0; int hit = 0;
        if (!safe_rel(p)) { fprintf(stderr, "bio: not touching '%s'\n", a[i]); bad = 1; continue; }
        for (int j = 0; j < m.n; j++)
            if (!strcmp(m.e[j].path, p) || (!strncmp(m.e[j].path, p, l) && m.e[j].path[l] == '/')) { write_ent(&m.e[j]); hit = 1; printf("restored %s\n", m.e[j].path); }
        if (!hit) { fprintf(stderr, "bio: '%s' is not in checkpoint %d\n", a[i], k); bad = 1; }
    }
    return bad ? 1 : 0;
}
static int cmd_watch(char **a, int n) {
    int sec = 300; if (n && atoi(a[0]) > 0) sec = atoi(a[0]);
    mkdir(".bio/checkpoints", 0700);
    printf("watching every %d s (Ctrl-C to stop). checkpoints in .bio/checkpoints/\n", sec);
    for (;;) {
        sleep((unsigned)sec);
        Man w = {0}; scan_all(&w, 1);
        if (!w.n) continue;
        Buf tb = {0}; mser(&w, &tb); char th[65]; put(tb.d, tb.n, th);
        static char lastth[65]; if (!lastth[0]) { /* newest checkpoint already on disk */
            DIR *LD = opendir(".bio/checkpoints"); long best = 0; if (LD) { struct dirent *le; while ((le = readdir(LD))) { long ts = atol(le->d_name); char *dash = strchr(le->d_name, '-'); if (ts > best && dash && strlen(dash + 1) == 64) { best = ts; strcpy(lastth, dash + 1); } } closedir(LD); } }
        if (!strcmp(lastth, th)) { mfree(&w); free(tb.d); continue; }   /* nothing changed since the last checkpoint */
        strcpy(lastth, th);
        time_t now = time(NULL); char *name = fmt("%ld-%s", (long)now, th); char *p = fmt(".bio/checkpoints/%s", name);
        char *s = fmt("%s\n", th); wrs(p, s); free(s); free(p);
        printf("checkpoint %s (%d files)\n", name, w.n); free(name); mfree(&w); free(tb.d);
        /* expire checkpoints older than 14 days (same window as tidy) */
        DIR *D = opendir(".bio/checkpoints"); if (D) {
            struct dirent *e; while ((e = readdir(D))) {
                if (e->d_name[0] == '.') continue;
                long ts = atol(e->d_name); if (ts > 0 && now - ts > 14 * 86400) {
                    char *fp = fmt(".bio/checkpoints/%s", e->d_name); unlink(fp); free(fp);
                }
            }
            closedir(D);
        }
    }
    return 0;
}
static int cmd_ignore(char **a, int n) {
    if (!n) die("usage: bio ignore <pattern>...");
    FILE *f = fopen(".biignore", "a"); if (!f) die("cannot write .biignore");
    for (int i = 0; i < n; i++) { fprintf(f, "%s\n", a[i]); printf("ignored %s\n", a[i]); }
    fclose(f); return 0;
}
static int cmd_grep(char **a, int n) {
    const char *usage = "usage: bio grep [-I] [-v <id>] [--] <text>";
    const char *ver = NULL;
    while (n && a[0][0] == '-' && a[0][1]) {   /* options: -I (binary files are always skipped, accepted for clarity), -v <id>, -- */
        if (!strcmp(a[0], "--")) { a++; n--; break; }
        if (!strcmp(a[0], "-I")) { a++; n--; }
        else if (!strcmp(a[0], "-v") && n >= 2) { ver = a[1]; a += 2; n -= 2; }
        else die("unknown option '%s'. %s", a[0], usage);
    }
    if (!n) die("%s", usage);
    if (ver) {
        char t[65]; if (!resolve(ver, t)) die("cannot find '%s'", ver);
        Man m = {0}; mload(t, &m);
        int hits = 0;
        for (int i = 0; i < m.n; i++) {
            if (m.e[i].mode == 160000 || m.e[i].mode == 120000) continue;
            size_t len; char *d = get(m.e[i].h, &len);
            if (memchr(d, 0, len < 8192 ? len : 8192)) { free(d); continue; } /* skip binary-ish */
            if (strstr(d, a[0])) { printf("%s\n", m.e[i].path); hits++; }
            free(d);
        }
        return hits ? 0 : 1;
    }
    if (chdir(origcwd)) die("cannot go back to your folder");
    Buf b = {0}; bs(&b, "grep -rnI --exclude-dir=.bio --exclude-dir=.git --");
    /* respect .biignore / .gitignore roughly via --exclude-from if present */
    if (exists(".biignore")) bs(&b, " --exclude-from=.biignore");
    if (exists(".gitignore")) bs(&b, " --exclude-from=.gitignore");
    for (int i = 0; i < n; i++) { char *q = shq(a[i]); bf(&b, " %s", q); }
    if (n == 1) bs(&b, " .");
    return run("%s", b.d);
}

static void help(void) {
    puts("bio " VERSION " - simple version control that also speaks git\n\n"
"START\n"
"  bio make                 start a bio folder here\n"
"  bio clone <url> [name]   download a git repo, .zip/.tar.gz, video link or folder\n"
"  bio who <name> <email>   say who you are\n\n"
"EVERYDAY\n"
"  bio save [message]       save everything (everything is tracked automatically; --amend rewrites the last one)\n"
"  bio s [-q|--porcelain]   what changed? (exit code 1 when something is unsaved)\n"
"  bio d [file] [a] [b]     show the changes (--stat for a summary; colors and a pager on a terminal)\n"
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

int main(int argc, char **argv) {
    if (!getcwd(origcwd, sizeof origcwd)) strcpy(origcwd, ".");
    if (argc < 2) { help(); return 0; }
    const char *c = argv[1]; char **a = argv + 2; int n = argc - 2;
    if (!strcmp(c, "help") || !strcmp(c, "-h") || !strcmp(c, "--help")) { help(); return 0; }
    if (!strcmp(c, "version") || !strcmp(c, "--version")) { puts("bio " VERSION); return 0; }
    if (!strcmp(c, "--plugin-header")) { fputs(PLUGIN_H, stdout); return 0; }
    if (!strcmp(c, "who")) return cmd_who(a, n);
    if (!strcmp(c, "config")) return cmd_config(a, n);
    if (!strcmp(c, "make") || !strcmp(c, "init")) return cmd_make();
    if (!strcmp(c, "clone")) return cmd_clone(a, n);
    require_repo(); lock_take(); load_ignore(); sync_import();
    rl_action = c; int rc = 0;
    if (!strcmp(c, "save") || !strcmp(c, "commit") || !strcmp(c, "c")) rc = cmd_save(a, n);
    else if (!strcmp(c, "s") || !strcmp(c, "status") || !strcmp(c, "st")) {
            int native = 0; for (int i = 0; i < n; i++) if (!strcmp(a[i], "-q") || !strcmp(a[i], "--quiet") || !strcmp(a[i], "--porcelain")) native = 1;
            if (!native) flags_or_git("status", "status", &a, &n);
            return cmd_status(a, n);
        }
    else if (!strcmp(c, "d") || !strcmp(c, "diff")) {
            /* native --stat: do not forward to git */
            int has_stat = 0; for (int i = 0; i < n; i++) if (!strcmp(a[i], "--stat")) has_stat = 1;
            if (!has_stat) flags_or_git("diff", "diff", &a, &n);
            cmd_diff(a, n); return 0;
        }
    else if (!strcmp(c, "show")) { cmd_show(a, n); return 0; }
    else if (!strcmp(c, "restore")) rc = cmd_restore(a, n);
    else if (!strcmp(c, "verify")) return cmd_verify(a, n);
    else if (!strcmp(c, "tidy")) return cmd_tidy(a, n);
    else if (!strcmp(c, "l") || !strcmp(c, "log")) {
            /* bio's own log options stay native; any other -flag goes to git (bio log --oneline) */
            int native = 1; for (int i = 0; i < n; i++) if (a[i][0] == '-' && a[i][1]) {
                static const char *own[] = {"--all", "--graph", "-S", "--grep", "--author", "--file", NULL}; int ok = 0;
                for (int k = 0; own[k]; k++) if (!strcmp(a[i], own[k])) ok = 1;
                if (!ok) native = 0; }
            if (!native) flags_or_git("log", "log", &a, &n);
            cmd_log(a, n); return 0; }
    else if (!strcmp(c, "br") || !strcmp(c, "branch")) rc = cmd_branch(a, n);
    else if (!strcmp(c, "sw") || !strcmp(c, "switch") || !strcmp(c, "checkout") || !strcmp(c, "co")) {
            /* E9: bio co <ver> -- <file>...  -> restore */
            int dd = -1; for (int i = 0; i < n; i++) if (!strcmp(a[i], "--")) { dd = i; break; }
            if (dd >= 0 && (!strcmp(c, "co") || !strcmp(c, "checkout")) && dd + 1 < n) {
                char *args[32]; int an = 0; args[an++] = a[0]; /* version */
                for (int i = dd + 1; i < n && an < 31; i++) args[an++] = a[i];
                return cmd_restore(args, an);
            }
            rc = cmd_switch(a, n);
        }
    else if (!strcmp(c, "archive")) return cmd_archive(a, n);
    else if (!strcmp(c, "watch")) return cmd_watch(a, n);
    else if (!strcmp(c, "checkpoints")) return cmd_checkpoints(a, n);
    else if (!strcmp(c, "back")) rc = cmd_back(a, n);
    else if (!strcmp(c, "undo")) rc = cmd_undo(a, n);
    else if (!strcmp(c, "redo")) rc = cmd_redo();
    else if (!strcmp(c, "merge")) rc = cmd_merge(a, n);
    else if (!strcmp(c, "link")) rc = cmd_link(a, n);
    else if (!strcmp(c, "push")) rc = cmd_push(a, n);
    else if (!strcmp(c, "pull")) rc = cmd_pull(a, n);
    else if (!strcmp(c, "sync")) return cmd_sync(a, n);
    else if (!strcmp(c, "reflog")) return cmd_reflog(a, n);
    else if (!strcmp(c, "plugin") || !strcmp(c, "plugins")) return cmd_plugin(a, n);
    else if (plug_exists(c)) return plug_run(c, n, a);
    else if (!strcmp(c, "grep")) return cmd_grep(a, n);
    else if (!strcmp(c, "ignore")) return cmd_ignore(a, n);
    else {
        if (!isdir(".git") || !have_git()) die("unknown command '%s' (see: bio help)", c);
        sync_export();
        if (chdir(origcwd)) die("cannot go back to your folder");
        Buf b = {0}; bs(&b, "git");
        for (int i = 1; i < argc; i++) { char *q = shq(argv[i]); bf(&b, " %s", q); }
        rc = run("%s", b.d);
        if (chdir(root)) die("cannot enter %s", root);
        sync_import(); return rc;
    }
    sync_export();
    return rc;
}
