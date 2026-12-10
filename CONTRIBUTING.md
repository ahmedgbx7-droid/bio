# Contributing to bio

Thanks for your interest! bio aims to stay small, readable and dependency-free: one C file, no libraries beyond libc and `git`.

## Build

```bash
make
# or: cc -O2 -Wall -o bio bio.c -ldl
```

## Try your change

```bash
mkdir /tmp/bio-test && cd /tmp/bio-test
/path/to/bio make
/path/to/bio who "Test" test@example.com
echo hi > a.txt && /path/to/bio save "first"
/path/to/bio verify
```

## Guidelines

- Keep the single-file design and avoid new dependencies unless they are clearly worth it.
- Keep commands short and the output plain, so a beginner can read it.
- Code that touches the store (`.bio/`), the secret check in `bio save`, `bio clone`, or plugin loading needs extra care: describe the risk in your pull request.
- Quote user-supplied text before it goes into a shell command.
- Never write or run anything from inside a repository automatically: plugins stay outside the repo on purpose.
- New or changed commands: update the table in the README and the text of `bio help`.
- One focused change per pull request, with a short description of what and why.

## Security issues

Please do not open public issues for vulnerabilities. See [SECURITY.md](SECURITY.md).
