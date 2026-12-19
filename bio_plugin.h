/* bio_plugin.h - everything a bio plugin can use.
 *
 * A plugin is ONE .c file in your extensions folder:  NAME.c   (see: bio config)
 * bio compiles it by itself the first time (and again whenever you edit it) and runs it:
 *
 *      bio NAME args...        runs  bio_run()
 *
 * Optional extras (define only what you need):
 *      const char *bio_help;                                   one line shown by  bio plugin list
 *      int  bio_before_save(const bio_api *bio, const char *message);   return non-zero to CANCEL a save
 *      void bio_after_save (const bio_api *bio, const char *id, const char *message);
 * A plugin that fails to compile CANCELS the save (its before-hook cannot run). Fix it or: bio plugin rm NAME
 *
 * The same plugins work in every bio folder.  Choose the folder:  bio config extensions <folder>
 * They live outside the repository, so a repository can't ship code to you.
 */
#ifndef BIO_PLUGIN_H
#define BIO_PLUGIN_H
#include <stddef.h>
#define BIO_API_VERSION 1

/* every plugin exports its API version, so bio can refuse a plugin built for a newer bio */
const int bio_plugin_api = BIO_API_VERSION;

typedef struct bio_api {
    int         version;                       /* BIO_API_VERSION */
    const char *root;                          /* the repository folder (also the current folder while you run) */
    const char *cwd;                           /* the folder the user typed the command in */
    const char *(*head)(void);                 /* id of the current version, NULL if nothing is saved yet */
    const char *(*branch)(void);               /* current branch name, NULL when looking at an old version */
    int   (*sh)(const char *fmt, ...);         /* run a shell command; returns its exit code */
    char *(*sh_out)(const char *fmt, ...);     /* run a shell command and return its output (free() it) */
    int   (*changes)(void (*cb)(char kind, const char *path, void *user), void *user); /* unsaved changes, kind = A/M/D; returns how many */
    char *(*file_at)(const char *rev, const char *path, size_t *len); /* a file as it was in a version/branch (free() it), NULL if absent */
    int   (*history)(int limit, void (*cb)(const char *id, const char *author, long time, const char *message, void *user), void *user);
    int   (*save)(const char *message);        /* save everything now; returns 1 if a version was made */
    void  (*fail)(const char *fmt, ...);       /* print "bio: ..." and stop */
    const char *extensions;                    /* the extensions folder (keep your plugin's own data there) */
} bio_api;

#endif
