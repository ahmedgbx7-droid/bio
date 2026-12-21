<p align="center"><img src="assets/logo.svg" alt="bio logo" width="160"></p>

# bio

A small version-control tool in **one C file** that also speaks git.

bio keeps its own store (`.bio/`) with SHA-256 snapshots and short commands, and a built-in bridge keeps a normal `.git` next to it, so GitHub, GitLab or any git server works as usual.

- Everything is tracked automatically: no `add`, no staging area.
- Safety first: `bio save` refuses files that look like secrets (keys, `.env`, tokens).
- Plugins are single `.c` files that bio compiles for you.
- Works on Linux and Termux/Android. No dependencies beyond a C compiler and `git`.

## Build

```sh
git clone https://github.com/ahmedgbx7-droid/bio
cd bio
make
```

or directly: `cc -O2 -o bio bio.c -ldl`. Put the `bio` binary somewhere on your `PATH`.

## Quick start

```sh
bio make                  # start a bio folder here
bio who "Your Name" you@example.com
bio save "first version"  # save everything
bio s                     # what changed?
bio l                     # history
```

## Commands

| Group | Command | What it does |
|---|---|---|
| Start | `bio make` | start a bio folder here |
| | `bio clone <url> [name]` | download a git repo, .zip/.tar.gz or folder |
| | `bio who <name> <email>` | say who you are |
| Everyday | `bio save [message]` | save everything (`-f` overrides secret/conflict checks, `-n` skips hooks, `--amend` rewrites the tip, `--no-plugins` skips plugins) |
| | `bio s [-q\|--porcelain]` | what changed? (exit 1 if dirty) |
| | `bio d [a] [b] [--stat]` | show the changes (native `--stat`, colors + pager on a tty) |
| | `bio show [-p] [id]` | what one version changed (`-p` includes the patch) |
| | `bio restore <id> <file>` / `bio co <id> -- <file>` | get a file back from an older version |
| | `bio verify [--repair]` | check objects, trees, parents, blobs; optional repair from git |
| | `bio tidy [-y]` | free unused objects older than 14 days |
| | `bio l [n\|all] [--graph] [-S text]` | history (all branches, graph, search) |
| | `bio ignore <pattern>` | append to `.biignore` |
| | `bio archive <id> [out.zip\|out.tar.gz]` | pack a version into an archive |
| | `bio watch [seconds]` / `bio checkpoints` | periodic local checkpoints (expire with tidy) |
| Undo | `bio undo [files]` / `bio redo` | throw away unsaved changes / bring them back |
| | `bio back [~n\|-n N\|id]` | look at an older version |
| Branches | `bio br [name [start]]`, `bio br -m old new`, `bio sw [-c] <name\|id>`, `bio merge <branch>` | list/make/rename, switch, merge |
| Servers | `bio link <url>`, `bio push`, `bio pull` | connect and sync with any git server |
| Other | `bio grep [-v id] <text>`, `bio sync [on\|off]` | search (respects ignore, skip binary); the `.git` mirror |

Set `BIO_LANG=ar` for a few Arabic status messages. Autosaves before push/pull/switch/merge also run the secrets guard. The git bridge remembers the last agreed (bio, git) pair per branch and follows resets/amends, or reports a real divergence once (`bio sync --prefer-bio` / `--prefer-git`). |

Anything else is passed straight to git (`bio rebase`, `bio stash`, `bio tag`, `bio blame`, ...). Run `bio help` for the full list.

## Plugins

A plugin is one `.c` file in your extensions folder (default `~/extensions`, change it with `bio config extensions <folder>`). bio compiles it the first time and whenever you edit it.

```sh
bio plugin new hello     # create hello.c from a template
bio hello                # run it
bio plugin list | build | rm <name> | path
```

Plugins can also hook into saving (`bio_before_save` can cancel a save, `bio_after_save` runs afterwards). See [`bio_plugin.h`](bio_plugin.h) for the API and [`examples/guard.c`](examples/guard.c) for a real plugin that blocks saves containing conflict markers, `NOCOMMIT` or leftover debug code.

Plugins live outside the repository, so a repository can never ship code that runs on your machine.

Security notes: paths coming from a repository that point into `.bio` or `.git` (or use `..`) are ignored, bio never writes through symbolic links, and git is kept out of the `.bio` folder (sparse checkout), so a repository can't plant files such as `.bio/secrets-allow`. Files bigger than 4 MB are hashed, saved, restored and exported to the git mirror in chunks, without loading them into memory.

Building: `make` builds bio with the plugin header taken from `bio_plugin.h`; `cc bio.c -ldl` works too (it uses the copy inside `bio.c`), and `make check` verifies that the two copies are the same.

## License

GPL-3.0. See [LICENSE](LICENSE).
