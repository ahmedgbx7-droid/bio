<p align="center"><img src="assets/logo.svg" alt="bio logo" width="160"></p>

# bio

A small version-control tool written in **C** that also speaks git.

bio keeps its own store (`.bio/`) with SHA-256 snapshots and short commands, and a built-in bridge keeps a normal `.git` next to it, so GitHub, GitLab or any git server works as usual.

- Everything is tracked automatically: no `add`, no staging area.
- Safety first: `bio save` refuses files that look like secrets (keys, `.env`, tokens).
- Plugins are single `.c` files that bio compiles for you.
- Works on Linux, macOS and Termux/Android. Windows is not supported. Building requires `make` and a C compiler; git is optional but recommended.

## Build

```sh
git clone https://github.com/ahmedgbx7-droid/bio
cd bio
make
```

`make` builds `bio` from `bio.c` and the `.c` files under `src/`. Put the `bio` binary somewhere on your `PATH`.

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
| | `bio clone <url> [name]` | download a git repo, .zip/.tar.gz, video link or folder |
| | `bio who <name> <email>` | say who you are |
| Everyday | `bio save [message]` | save everything (`-f` overrides secret/conflict checks, `-n` skips hooks, `--amend` rewrites the tip, `--no-plugins` skips plugins) |
| | `bio s [-q\|--porcelain]` | what changed? (exit 1 if dirty) |
| | `bio d [a] [b] [file...] [--stat]` | show the changes, all or only for the named files (native `--stat`, colors + pager on a tty) |
| | `bio show [-p] [id]` | what one version changed (`-p` includes the patch) |
| | `bio restore <id> <file>` / `bio co <id> -- <file>` | get a file back from an older version |
| | `bio verify [--repair]` | check objects, trees, parents, blobs; optional repair from git |
| | `bio tidy [-y]` | free unused objects older than 14 days |
| | `bio l [n\|all] [--graph] [-S text]` | history; use `all` or `--all` for all branches, `--graph` for a graph, and `-S` to search |
| | `bio ignore <pattern>` | append to `.biignore` |
| | `bio archive <id> [out.zip\|out.tar.gz]` | pack a version into an archive |
| | `bio watch [seconds]` | keep local checkpoints while you work (none twice for the same content, expire after 14 days) |
| | `bio checkpoints [n [file...]]` | list checkpoints (1 = newest) / list the files in one / get files back from it |
| Undo | `bio undo [files]` / `bio redo` | throw away unsaved changes / bring them back |
| | `bio back [~n\|-n N\|id]` | look at an older version |
| | `bio reflog [n\|all]` | list every branch or HEAD move (reflog entries are kept for 90 days by `bio tidy`) |
| Branches | `bio br [name [start]]` | list or make branches |
| | `bio br -d name` / `bio br -D name` | delete a branch (`-D` forces deletion) |
| | `bio br -m old new` | rename a branch |
| | `bio sw [-c] <name\|id>` | switch branch, optionally creating it |
| | `bio merge <branch>` | merge another branch |
| Servers | `bio link <url>`, `bio push`, `bio pull` | connect and sync with any git server |
| Other | `bio grep [-I] [-v id] <text>` | search files (respects ignore rules and skips binary files) |
| | `bio sync [on\|off]` | enable or disable the `.git` mirror |
| | `bio sync --prefer-bio\|--prefer-git` | settle a branch changed in both bio and git |

### Safety

- `bio save` refuses files that look like secrets (names such as `.env`, key files, known token formats, and long random-looking values in assignments). Override with `-f`. A line `path@sha256` in `.bio/secrets-allow` allows one exact content only, so a file is checked again as soon as it changes.
- The automatic save before `push`, `pull`, `sw`, `merge` and `back` runs the same checks and stops the command if something is refused (`-f` overrides; use `--force-save` for `push` and `pull`, where `-f` belongs to git).
- `bio save` runs your git hooks (`pre-commit`, `commit-msg`, `post-commit`); skip them with `-n`.
- `bio save` runs your plugins' before-save checks; skip them with `--no-plugins`.
- A file or folder bio cannot read stops the save instead of being recorded as deleted.
- `bio restore` and `bio undo` keep a backup of unsaved work; `bio undo` / `bio redo` can bring it back.
- `bio reflog` lists every move of a branch or HEAD. `bio tidy` keeps everything the last 90 days of the reflog point at.

### Git bridge

bio keeps a `.git` folder in step with `.bio`. For every branch it remembers the last (bio, git) pair they agreed on, in `.bio/synced/`:

- only git moved (reset, amend, rebase, a pull): bio follows git, even backwards;
- only bio moved: the change is exported to git;
- both moved and neither contains the other: bio reports it once, leaves both alone, and waits for `bio sync --prefer-bio` or `bio sync --prefer-git`.

### Merging

`bio merge` finds the closest common ancestor by commit time. With a criss-cross history (several equally good bases) it picks the newest one, and the lexicographically largest id on a tie, so the choice is stable. Text files are merged per changed region, with conflict markers only where both sides changed the same lines (git's `merge-file` when git is installed, a built-in three-way merge otherwise). Files over 4 MB are never loaded: if both sides changed one, your version is kept and the file is listed as a conflict. `bio save` refuses files that still contain conflict markers while a merge is open (`-f` overrides).

### Environment

| Variable | Effect |
|---|---|
| `BIO_LANG=ar` | Arabic status messages (English is the default) |
| `BIO_PAGER` | pager for `bio d` / `bio show` on a terminal (default `less -R`) |
| `NO_COLOR` | turn colors off |

Ignore rules come from `.biignore`, `.gitignore`, `.git/info/exclude`, `core.excludesFile` and `~/.config/git/ignore`.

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

Testing: `make && bash tests/run.sh` runs the whole suite (about 3 minutes on a phone); `BIO_ONLY="name1 name2" bash tests/run.sh` runs only the named tests. CI builds with `-Wall -Wextra -Werror` on Linux, macOS and MSYS2 and runs once with the address and undefined-behaviour sanitizers.

Building: use `make`. It builds bio with the plugin header taken from `bio_plugin.h`; `make check` verifies that the embedded plugin header matches `bio_plugin.h`.

## License

GPL-3.0. See [LICENSE](LICENSE).
