# Security Policy

bio runs on your machine with your user's permissions. It saves files, runs your git hooks, downloads and unpacks archives (`bio clone`), and compiles and runs plugins you write.

## Reporting a vulnerability

Please report security problems privately, not in a public issue:

1. Open the **Security** tab of this repository and choose **Report a vulnerability**.
2. Include the version (`bio version`), your platform (Termux or Linux), and steps to reproduce.

**Never include real tokens, passwords or private keys in a report.** If you pasted one anywhere public, revoke it first.

## Supported versions

Only the latest release on `main` receives fixes.

## In scope

- `bio clone` writing outside the target folder (path traversal in archives or repositories).
- A repository making bio run code without you choosing to (plugins are meant to live outside the repository, so this should never happen).
- Corruption or loss of saved data that `bio verify` does not catch.
- An automatic save (before push, pull, switch, merge or back) letting a refused secret or file through, or a sync that overwrites work on either side without a report.

## Out of scope

- The secret check in `bio save` missing a particular kind of secret: it is a seatbelt, not a guarantee.
- Plugins you wrote or installed yourself: they run with your full privileges.
- Git hooks in a repository you chose to trust: `bio save` runs them like git does (skip with `bio save -n`).
