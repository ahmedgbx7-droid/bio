#include "src/bio.h"

int main(int argc, char **argv) {
    if (!getcwd(origcwd, sizeof origcwd))
        strcpy(origcwd, ".");
    if (argc < 2) {
        help();
        return 0;
    }
    const char *c = argv[1];
    char **a = argv + 2;
    int n = argc - 2;
    if (!strcmp(c, "help") || !strcmp(c, "-h") || !strcmp(c, "--help")) {
        help();
        return 0;
    }
    if (!strcmp(c, "version") || !strcmp(c, "--version")) {
        puts("bio " VERSION);
        return 0;
    }
    if (!strcmp(c, "--plugin-header")) {
        fputs(PLUGIN_H, stdout);
        return 0;
    }
    if (!strcmp(c, "who"))
        return cmd_who(a, n);
    if (!strcmp(c, "config"))
        return cmd_config(a, n);
    if (!strcmp(c, "make") || !strcmp(c, "init"))
        return cmd_make();
    if (!strcmp(c, "clone"))
        return cmd_clone(a, n);
    require_repo();
    lock_take();
    load_ignore();
    sync_import();
    rl_action = c;
    int rc = 0;
    if (!strcmp(c, "save") || !strcmp(c, "commit") || !strcmp(c, "c"))
        rc = cmd_save(a, n);
    else if (!strcmp(c, "s") || !strcmp(c, "status") || !strcmp(c, "st")) {
        int native = 0;
        for (int i = 0; i < n; i++)
            if (!strcmp(a[i], "-q") || !strcmp(a[i], "--quiet") || !strcmp(a[i], "--porcelain"))
                native = 1;
        if (!native)
            flags_or_git("status", "status", &a, &n);
        return cmd_status(a, n);
    } else if (!strcmp(c, "d") || !strcmp(c, "diff")) {
        /* native --stat: do not forward to git */
        int has_stat = 0;
        for (int i = 0; i < n; i++)
            if (!strcmp(a[i], "--stat"))
                has_stat = 1;
        if (!has_stat)
            flags_or_git("diff", "diff", &a, &n);
        cmd_diff(a, n);
        return 0;
    } else if (!strcmp(c, "show")) {
        cmd_show(a, n);
        return 0;
    } else if (!strcmp(c, "restore"))
        rc = cmd_restore(a, n);
    else if (!strcmp(c, "verify"))
        return cmd_verify(a, n);
    else if (!strcmp(c, "tidy"))
        return cmd_tidy(a, n);
    else if (!strcmp(c, "l") || !strcmp(c, "log")) {
        /* bio's own log options stay native; any other -flag goes to git (bio log --oneline) */
        int native = 1;
        for (int i = 0; i < n; i++)
            if (a[i][0] == '-' && a[i][1]) {
                static const char *own[] = {"--all", "--graph", "-S", "--grep", "--author", "--file", NULL};
                int ok = 0;
                for (int k = 0; own[k]; k++)
                    if (!strcmp(a[i], own[k]))
                        ok = 1;
                if (!ok)
                    native = 0;
            }
        if (!native)
            flags_or_git("log", "log", &a, &n);
        cmd_log(a, n);
        return 0;
    } else if (!strcmp(c, "br") || !strcmp(c, "branch"))
        rc = cmd_branch(a, n);
    else if (!strcmp(c, "sw") || !strcmp(c, "switch") || !strcmp(c, "checkout") || !strcmp(c, "co")) {
        /* E9: bio co <ver> -- <file>...  -> restore */
        int dd = -1;
        for (int i = 0; i < n; i++)
            if (!strcmp(a[i], "--")) {
                dd = i;
                break;
            }
        if (dd >= 0 && (!strcmp(c, "co") || !strcmp(c, "checkout")) && dd + 1 < n) {
            char *args[32];
            int an = 0;
            args[an++] = a[0]; /* version */
            for (int i = dd + 1; i < n && an < 31; i++)
                args[an++] = a[i];
            return cmd_restore(args, an);
        }
        rc = cmd_switch(a, n);
    } else if (!strcmp(c, "archive"))
        return cmd_archive(a, n);
    else if (!strcmp(c, "watch"))
        return cmd_watch(a, n);
    else if (!strcmp(c, "checkpoints"))
        return cmd_checkpoints(a, n);
    else if (!strcmp(c, "back"))
        rc = cmd_back(a, n);
    else if (!strcmp(c, "undo"))
        rc = cmd_undo(a, n);
    else if (!strcmp(c, "redo"))
        rc = cmd_redo();
    else if (!strcmp(c, "merge"))
        rc = cmd_merge(a, n);
    else if (!strcmp(c, "link"))
        rc = cmd_link(a, n);
    else if (!strcmp(c, "push"))
        rc = cmd_push(a, n);
    else if (!strcmp(c, "pull"))
        rc = cmd_pull(a, n);
    else if (!strcmp(c, "sync"))
        return cmd_sync(a, n);
    else if (!strcmp(c, "reflog"))
        return cmd_reflog(a, n);
    else if (!strcmp(c, "plugin") || !strcmp(c, "plugins"))
        return cmd_plugin(a, n);
    else if (plug_exists(c))
        return plug_run(c, n, a);
    else if (!strcmp(c, "grep"))
        return cmd_grep(a, n);
    else if (!strcmp(c, "ignore"))
        return cmd_ignore(a, n);
    else {
        if (!isdir(".git") || !have_git())
            die("unknown command '%s' (see: bio help)", c);
        sync_export();
        if (chdir(origcwd))
            die("cannot go back to your folder");
        Buf b = {0};
        bs(&b, "git");
        for (int i = 1; i < argc; i++) {
            char *q = shq(argv[i]);
            bf(&b, " %s", q);
        }
        rc = run("%s", b.d);
        if (chdir(root))
            die("cannot enter %s", root);
        sync_import();
        return rc;
    }
    sync_export();
    return rc;
}
