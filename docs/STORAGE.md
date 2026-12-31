# Bio Storage Format

Bio keeps its own version-control store in the `.bio` directory. The storage design is
content-addressed: object IDs are SHA-256 hashes of the exact bytes stored, and commits,
snapshots, branches, and HEAD refer to those objects by ID.

This document is based on:

- `src/store.c`: object storage and Bio/Git ID maps.
- `src/manifest.c`: snapshot manifests and manifest diffs.
- `src/commit.c`: commit objects and identities.
- `src/refs.c`: branches, HEAD, reflogs, and revision resolution.

The save path in `src/cmd/basic.c` and the working-tree scanner in `src/ignore.c` show how
these pieces are connected.

## Data model at a glance

The main flow when Bio saves a snapshot is:

1. Scan the working tree and store file contents and symbolic-link targets as objects.
2. Build a manifest containing each path, mode, and object ID.
3. Serialize the manifest and store it as a tree object.
4. Create a commit object that names the tree and zero or more parent commits.
5. Update the current branch ref, or HEAD directly in detached mode.

In short:

```text
file bytes -> blob object -> manifest entry -> tree object -> commit object -> ref/HEAD
```

## Objects

Implemented in `src/store.c`.

### IDs and paths

A Bio object ID is 64 hexadecimal characters: the SHA-256 hash of the object content.
`obj_path()` maps an ID to:

```text
.bio/obj/<first-two-hex-digits>/<remaining-hex-digits>
```

For example, the first two digits form the shard directory and the rest of the ID forms the
filename. A malformed ID is mapped to `.bio/obj/invalid-id`, so it does not become a path
outside the object store.

### Writing and reading objects

`put()` hashes a byte buffer, constructs the object path, and writes the bytes with mode
`0444` if that object does not already exist. Because the ID is derived from the content,
storing the same bytes again produces the same ID.

`get()` reads an object and hashes its contents again. It reports an error if the object is
missing or if the computed hash does not match the requested ID, so a damaged object is not
silently accepted.

### Streaming large files

`put_stream()` hashes and optionally stores a file without loading it all into memory. It
reads in 64 KiB chunks into a temporary object file, flushes and syncs that file, marks it
`0444`, and renames it to the final object path. If the object already exists, the temporary
file is discarded. The working-tree scanner uses this path for files larger than 4 MiB.

Regular file contents and symbolic-link targets are stored as objects. The manifest entry then
records the object ID and the path/mode metadata.

### Bio/Git ID maps

The git bridge uses two mapping directions under `.bio/map/`:

- `.bio/map/b2g/<bio-id>` contains the corresponding 40-character git ID.
- `.bio/map/g2b/<git-id>` contains the corresponding 64-character Bio ID.

`map_pair()` writes both directions. The map readers and writers validate the expected ID
lengths. During bulk import, an in-memory hash table can also cache git-to-Bio lookups.

## Manifests and tree objects

Implemented in `src/manifest.c`; the entry structures are in `src/bio.h`.

A manifest is a flat, path-sorted list of entries. Each entry contains:

- a repository-relative path;
- a mode; and
- an object ID, or a git ID for a gitlink entry.

A commit's `tree` object contains the serialized form of this manifest. Loading a tree reads
the object and passes its contents to the manifest parser.

### Entry validation

`safe_rel()` rejects repository paths that are absolute or that contain empty, `.`, or
`..` components. It also rejects components naming `.bio` or `.git` (case-insensitive)
and components beginning with `.bio-tmp-`. This keeps repository data from escaping the
working tree or modifying Bio's and git's own metadata.

`madd()` accepts these mode values:

| Mode | Meaning in the manifest |
| --- | --- |
| `100644` | regular file |
| `100755` | executable regular file |
| `120000` | symbolic link |
| `160000` | gitlink; the entry carries a 40-character git ID |

Other modes are rejected. Non-gitlink entries require a 64-character Bio ID; gitlink entries
require a 40-character git ID. Invalid entries are ignored with a warning.

### Serialization format

`msort()` sorts entries by path, and `mfind()` uses binary search on the sorted list.
`mser()` writes one entry per line:

```text
<mode> <hash> <path>\n
```

Within the path, a newline is escaped as `\n` and a backslash is escaped as
`\\`. For example, the logical form of a manifest is:

```text
100644 <blob-id> src/main.c
100755 <blob-id> bin/run
120000 <blob-id> latest
160000 <git-id> submodule
```

`mparse()` reads these lines, unescapes paths, validates them through `madd()`, and sorts
the resulting manifest.

### Manifest differences

`mdiff()` compares two sorted manifests by path and reports:

- `A`: path present only in the new manifest;
- `D`: path present only in the old manifest;
- `M`: same path, but the object ID or mode changed.

## Commit objects

Implemented in `src/commit.c`.

A commit is stored as text in the same content-addressed object store. `mkcommit()` writes
the following headers, followed by a blank line and the commit message:

```text
tree <tree-id>
parent <parent-id>
author <name> <email> <unix-time> <timezone>
committer <name> <email> <unix-time> <timezone>

<message>
```

There can be multiple `parent` lines, such as for a merge. The parser in `rcm()` reads up to
16 parents. It extracts the tree, parents, author, committer, timestamp, and message. Loading
a commit's snapshot follows its `tree` ID and parses that object as a manifest.

### Author and committer identities

`mkcommit()` gives author and committer the current timestamp and local timezone offset.
The identity is selected in this order:

1. `GIT_AUTHOR_NAME` and `GIT_AUTHOR_EMAIL` for the author, or
   `GIT_COMMITTER_NAME` and `GIT_COMMITTER_EMAIL` for the committer, when both are set.
2. The first two lines of `~/.bioconfig`, interpreted as name and email.
3. `git config user.name` and `git config user.email`, when git is available.
4. The fallback `bio user <bio@localhost>`.

`clean_ident()` removes characters below 32 and angle brackets from names and emails before
they are placed in commit headers.

## Refs and HEAD

Implemented in `src/refs.c`.

### Branch refs

A branch is a file under `.bio/refs/`. Its first line is a 64-character Bio commit ID:

```text
.bio/refs/main
.bio/refs/feature/example
```

`ref_set()` validates the branch name and commit ID, appends a reflog entry when the value
changes, and writes the new ID. `load_refs()` recursively loads branch files and sorts them
by name.

Branch names cannot conflict as files and directories: Bio cannot have both a branch named
`a` and branches below `a/`. During branch creation, `ref_conflict_die()` also rejects the
reserved names `HEAD`, `FETCH_HEAD`, `ORIG_HEAD`, and `MERGE_HEAD`. `valid_name()` applies
the general name restrictions, including length, forbidden characters, and unsafe path
patterns; it does not perform the reserved-name check.

### HEAD

`.bio/HEAD` contains either:

- `ref: <branch-name>` when attached to a branch; or
- a 64-character commit ID when detached.

`head_commit()` resolves an attached HEAD through its branch ref. `advance()` updates the
current branch ref, or writes HEAD directly when detached.

### Reflog

Branch and HEAD changes are appended to `.bio/reflog`. Each line has this form:

```text
<unix-time> <action> <branch-or-HEAD> <old-id-or-> <new-id-or->
```

The default action is `ref`. Reflog write failures do not stop the underlying ref update.

## Revision resolution

`resolve()` in `src/refs.c` supports:

- branch names stored under `.bio/refs/`;
- `<revision>~N`, which follows N first-parent links;
- git tags, resolved through git and translated through the Bio/Git ID map; and
- unique abbreviated commit IDs of 4 to 64 hexadecimal characters.

For an abbreviated ID, Bio scans the corresponding object shard and accepts a match only when
the object content is a commit (it begins with `tree `). Multiple matching commits make the
abbreviation ambiguous.

## Integrity and safety properties

The code provides these storage invariants:

- Object IDs are verified when objects are read.
- Objects are content-addressed and written read-only.
- Large files can be stored without being loaded wholly into memory.
- Manifest paths cannot escape into `.bio`, `.git`, absolute paths, or `..` traversal.
- Manifest entries are validated before being accepted.
- Branch updates and HEAD moves are recorded in an append-only reflog.
