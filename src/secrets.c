#include "bio.h"

static int name_is_secret(const char *rel);
static const char *secret_content(const char *d);
static int in_allow(const char *allow, const char *path, const char *content_hash);

/* ================= safety nets, git hooks, plugins ================= */
int opt_force, opt_nohook, opt_noplug, explicit_save, save_rc;
int guard_mode, save_blocked;
/* ---- secrets guard ---- */
static int name_is_secret(const char *rel) {
    const char *b = strrchr(rel, '/');
    b = b ? b + 1 : rel;
    static const char *bad[] = {".env",
                                ".env.*",
                                "*.pem",
                                "*.key",
                                "*.p12",
                                "*.pfx",
                                "*.jks",
                                "*.keystore",
                                "id_rsa",
                                "id_dsa",
                                "id_ecdsa",
                                "id_ed25519",
                                "credentials.json",
                                "service-account*.json",
                                ".netrc",
                                ".pgpass",
                                "*.kdbx",
                                ".npmrc",
                                ".pypirc",
                                ".git-credentials",
                                ".htpasswd",
                                "*.ovpn",
                                "*.tfstate",
                                "*.p8",
                                "kubeconfig",
                                "secrets.yml",
                                "secrets.yaml",
                                ".dockercfg",
                                "*.tfvars",
                                "wallet.dat",
                                "*.wallet",
                                NULL};
    static const char *safe[] = {"*.example", "*.sample", "*.template", "*.dist", "*.pub", NULL};
    for (int i = 0; safe[i]; i++)
        if (gm(safe[i], b))
            return 0;
    for (int i = 0; bad[i]; i++)
        if (gm(bad[i], b))
            return 1;
    return 0;
}
static const char *secret_content(const char *d) {
    static const struct {
        const char *re, *what;
        int icase;
    } rx[] = {
        {"-----BEGIN ([A-Z]+ )?PRIVATE KEY", "private key", 0},
        {"AKIA[0-9A-Z]{16}", "AWS access key", 0},
        {"gh[pousr]_[A-Za-z0-9]{36,}", "GitHub token", 0},
        {"xox[abprs]-[A-Za-z0-9-]{10,}", "Slack token", 0},
        {"AIza[0-9A-Za-z_-]{35}", "Google API key", 0},
        {"sk_live_[0-9a-zA-Z]{24,}", "Stripe live key", 0},
        {"[0-9]{8,10}:AA[A-Za-z0-9_-]{33}", "Telegram bot token", 0},
        {"(^|[^A-Za-z0-9])sk-(ant-|proj-)?[A-Za-z0-9_-]{32,}", "OpenAI/Anthropic API key", 0},
        {"glpat-[A-Za-z0-9_-]{20,}", "GitLab token", 0},
        {"npm_[A-Za-z0-9]{36}", "npm token", 0},
        {"hf_[A-Za-z0-9]{34,}", "Hugging Face token", 0},
        {"SG\\.[A-Za-z0-9_-]{22}\\.[A-Za-z0-9_-]{43}", "SendGrid key", 0},
        {"ya29\\.[0-9A-Za-z_-]{20,}", "Google OAuth token", 0},
        {"eyJ[A-Za-z0-9_-]{10,}\\.eyJ[A-Za-z0-9_-]{10,}\\.[A-Za-z0-9_-]{10,}", "JWT", 0},
        {"-----BEGIN PGP PRIVATE KEY BLOCK", "PGP private key", 0},
        {"(password|passwd|api_?key|secret)[[:space:]]*[=:][[:space:]]*[\"'][A-Za-z0-9_/+=.@!#$%^&*-]{8,}[\"']",
         "hard-coded password/key", 1},
        {"[MN][A-Za-z0-9]{23}\\.[A-Za-z0-9_-]{6}\\.[A-Za-z0-9_-]{27}", "Discord token", 0},
        {"SK[0-9a-fA-F]{32}", "Twilio API key", 0},
        {"key-[0-9a-zA-Z]{32}", "Mailgun key", 0},
        {"dop_v1_[a-f0-9]{64}", "DigitalOcean token", 0},
        {"DefaultEndpointsProtocol=https;AccountName=[^;]+;AccountKey=[A-Za-z0-9+/=]{40,}",
         "Azure storage key", 0},
        {NULL, NULL, 0}};
    static regex_t compiled[48];
    static const char *whats[48];
    static int ncomp, ready;
    if (!ready) {
        ncomp = 0;
        for (int i = 0; rx[i].re && ncomp < 48; i++) {
            if (regcomp(&compiled[ncomp], rx[i].re,
                        REG_EXTENDED | REG_NOSUB | (rx[i].icase ? REG_ICASE : 0)) == 0) {
                whats[ncomp] = rx[i].what;
                ncomp++;
            }
        }
        ready = 1;
    }
    for (int i = 0; i < ncomp; i++)
        if (regexec(&compiled[i], d, 0, NULL, 0) == 0)
            return whats[i];
    /* high-entropy values in assignments (key = "...", key: ...): a long run of letters, digits and + / _ - that mixes upper case,
     * lower case and digits and uses many different characters. Plain words, hashes and repeated text do not qualify. */
    for (const char *p = d; *p; p++) {
        if (*p != '=' && *p != ':')
            continue;
        const char *q = p + 1;
        while (*q == ' ' || *q == '\t' || *q == '"' || *q == '\'')
            q++;
        int seen[256] = {0}, distinct = 0, up = 0, lo = 0, dg = 0, len = 0;
        for (; (*q >= 'A' && *q <= 'Z') || (*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9') ||
               *q == '+' || *q == '/' || *q == '_' || *q == '-';
             q++, len++) {
            unsigned char ch = (unsigned char)*q;
            if (!seen[ch]++)
                distinct++;
            if (ch >= 'A' && ch <= 'Z')
                up = 1;
            else if (ch >= 'a' && ch <= 'z')
                lo = 1;
            else if (ch >= '0' && ch <= '9')
                dg = 1;
        }
        int need = (len < 64 ? len : 64) * 45 / 100;
        if (need < 18)
            need = 18;
        if (len >= 32 && len <= 512 && up && lo && dg && distinct >= need)
            return "high-entropy secret-looking value";
        if (q > p)
            p = q - 1;
    }
    return NULL;
}
/* allow lines: plain path (any content) or path@sha256hex (only that exact content) */
static int in_allow(const char *allow, const char *path, const char *content_hash) {
    if (!allow)
        return 0;
    size_t pl = strlen(path);
    const char *l = allow;
    while (*l) {
        const char *e = strchr(l, '\n');
        size_t n = e ? (size_t)(e - l) : strlen(l);
        while (n && (l[n - 1] == '\r' || l[n - 1] == ' '))
            n--;
        if (n == pl && !strncmp(l, path, n))
            return 1;
        if (n > pl + 1 && l[pl] == '@' && !strncmp(l, path, pl) && content_hash && n == pl + 1 + 64 &&
            !strncmp(l + pl + 1, content_hash, 64))
            return 1;
        if (!e)
            break;
        l = e + 1;
    }
    return 0;
}
int secrets_ok(Man *w, Chg *c, int nc) {
    char *allow = rd(".bio/secrets-allow", NULL);
    Buf rep = {0};
    int bad = 0;
    for (int i = 0; i < nc; i++) {
        if (c[i].c == 'D')
            continue;
        Ent *e = mfind(w, c[i].p);
        if (!e || e->mode == 160000 || e->mode == 120000)
            continue;
        if (in_allow(allow, c[i].p, e->h))
            continue;
        const char *why = NULL;
        if (name_is_secret(c[i].p))
            why = "secret-looking file name";
        else {
            char op[200];
            struct stat os;
            obj_path(e->h, op);
            if (stat(op, &os) == 0 && os.st_size < (2 << 20)) {
                size_t n;
                char *d = get(e->h, &n);
                if (!memchr(d, 0, n))
                    why = secret_content(d);
                free(d);
            }
        }
        if (why) {
            bf(&rep, "  %s  (%s)\n", c[i].p, why);
            bad++;
        }
    }
    if (!bad)
        return 1;
    fprintf(stderr, "bio: not saved - possible secrets in this save:\n%s", rep.d);
    fprintf(
        stderr,
        "Keep them out: add the file to .gitignore.   They are fine: bio save -f   (or list the path in .bio/secrets-allow)\n");
    return 0;
}
/* ---- Git LFS: bio can't store those files properly yet, so refuse instead of corrupting them ---- */
int lfs_ok(Chg *c, int nc) {
    char *ga = rd(".gitattributes", NULL);
    if (!ga || !strstr(ga, "filter=lfs"))
        return 1;
    int bad = 0;
    char *l = ga;
    while (*l) {
        char *e = strchr(l, '\n');
        if (e)
            *e = 0;
        if (strstr(l, "filter=lfs")) {
            char *pat = xs(l);
            char *sp = strpbrk(pat, " \t");
            if (sp)
                *sp = 0;
            const char *pp = pat[0] == '/' ? pat + 1 : pat;
            for (int i = 0; i < nc; i++) {
                if (c[i].c == 'D')
                    continue;
                const char *b = strrchr(c[i].p, '/');
                b = b ? b + 1 : c[i].p;
                if (strchr(pp, '/') ? gm(pp, c[i].p) : gm(pp, b)) {
                    if (!bad)
                        fprintf(stderr,
                                "bio: these files are tracked by Git LFS, which bio can't store yet:\n");
                    fprintf(stderr, "  %s\n", c[i].p);
                    bad++;
                }
            }
            free(pat);
        }
        if (!e)
            break;
        l = e + 1;
    }
    if (bad)
        fprintf(
            stderr,
            "Commit them with git instead:  git add <file> && git commit   (bio will pick the commit up)\n");
    return !bad;
}
/* ---- git hooks (pre-commit, commit-msg, post-commit; honours core.hooksPath) ---- */
int run_hook(const char *name, const char *arg) {
    if (!isdir(".git") || !have_git())
        return 0;
    char *o = cap(NULL, "git config --get core.hooksPath 2>/dev/null");
    trim(o);
    char *dir = *o ? (o[0] == '/' ? xs(o) : fmt("%s/%s", root, o)) : fmt("%s/.git/hooks", root);
    char *p = fmt("%s/%s", dir, name);
    if (access(p, X_OK))
        return 0;
    char *q = shq(p), *a = arg ? shq(arg) : xs("");
    return run("%s %s", q, a);
}
