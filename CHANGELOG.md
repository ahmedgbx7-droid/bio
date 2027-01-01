# Changelog

## 0.6.1

- Fixed `bio grep` failing when a `.biignore` or `.gitignore` file exists.

## 0.6

- The source is split into files under `src/` and formatted with clang-format; build with `make`.
- `~N`, `HEAD~N` and `branch~N` work wherever a version is expected.
- A branch named `HEAD` and invalid `bio watch` intervals are refused.
- A symlink that cannot be created is reported.
- Fixed the gcc build on Ubuntu; tests adjusted for macOS tools.
- Windows support is postponed: Linux, macOS and Termux only.
- Added a built-in three-way merge that works without git.
- Added `docs/STORAGE.md` describing Bio objects, manifests, commits, and refs.
- Updated `README.md` for the `make` build, current `bio help` commands, and CI platforms.
- Added macOS coverage to the CI workflow.

## 0.5

- Help text and documentation brought in line with every command and option.
- More Arabic messages with `BIO_LANG=ar`.
- `bio d <file>` shows the changes of the named files only.
- `bio checkpoints <n> [file...]` lists and restores from a checkpoint; `bio watch` no longer saves the same content twice.
- `bio log --all|--graph|-S` and `bio grep -I|-v` are handled by bio itself instead of being forwarded to git or rejected.
- A branch that changed on both sides of the git bridge stays untouched across commands until you choose `bio sync --prefer-bio` or `--prefer-git`.
- Secret detection of long random-looking values now needs mixed case, digits and many different characters, so ordinary words and repeated text are not refused.

## 0.4

Safety and data protection
- The automatic save before push, pull, switch, merge and back runs the secrets, LFS and plugin checks (`-f` overrides; `--force-save` for push and pull).
- Unreadable files or folders stop a save instead of being recorded as deleted.
- `bio restore` backs up unsaved work first.
- `bio br -d` refuses unmerged branches (`-D` forces) and deletes through git.
- New `.bio/reflog` and `bio reflog`; `bio tidy` keeps what the last 90 days of the reflog point at.
- More secret patterns, entropy-based detection in assignments, allow-list by content hash (`path@sha256`).

Git bridge
- Remembers the last agreed state per branch; follows git resets and amends; reports real divergence once; `bio sync --prefer-bio|--prefer-git`.
- Faster import (batched git reads) and sync (skipped when git is unchanged).

Correctness
- Formatter hooks are included in the commit; stale temporary files are cleaned; file modes follow umask; `.bio` is created 0700.
- Big files are never loaded by diff or merge; `bio save` refuses leftover conflict markers during a merge.
- Stricter options, UTF-8-safe log, safer `bio back`, lock without stale files, clearer name errors, better merge base and a built-in three-way merge.

New
- `bio show -p`, `bio d <file>` and `--stat`, colors and a pager, `bio save --amend`, `bio br <name> <start>` and `-m`, `bio s -q|--porcelain`, `bio ignore`, `bio grep` options, `bio log --all`/`--graph`/`-S`, `bio archive`, `bio watch` and `bio checkpoints`, `bio co <id> -- <file>`, `BIO_LANG=ar`.
- CI workflow and a larger test suite.

## 0.3 and earlier

See the git history.
