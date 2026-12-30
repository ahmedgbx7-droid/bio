#include "bio.h"

/* ================= processes ================= */
char origcwd[PATH_MAX], root[PATH_MAX];
int cap_rc;
int have_git(void) {
    static int g = -1;
    if (g < 0)
        g = system("git --version >/dev/null 2>&1") == 0;
    return g;
}
PF(2, 3) char *cap(size_t *len, const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0)
        die("out of memory");
    va_end(a);
    FILE *p = popen(cmd, "r");
    Buf b = {0};
    if (p) {
        char t[65536];
        size_t n;
        while ((n = fread(t, 1, sizeof t, p)) > 0)
            bp(&b, t, n);
        int st = pclose(p);
        cap_rc = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
    } else
        cap_rc = -1;
    free(cmd);
    if (!b.d) {
        b.d = xm(1);
        b.d[0] = 0;
    }
    if (len)
        *len = b.n;
    return b.d;
}
PF(1, 2) int run(const char *f, ...) {
    va_list a;
    va_start(a, f);
    char *cmd = NULL;
    if (vasprintf(&cmd, f, a) < 0)
        die("out of memory");
    va_end(a);
    int st = system(cmd);
    free(cmd);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}
void trim(char *s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = 0;
}
