#!/usr/bin/env bash
# bio test suite.   usage:  tests/run.sh [path-to-bio]      (make test does this)
# Every security fix has a regression test here; the ones marked [sec] must keep failing for a vulnerable bio.
BIO=${1:-./bio}
BIO=$(cd "$(dirname "$BIO")" && pwd)/$(basename "$BIO")
[ -x "$BIO" ] || { echo "no bio binary at $BIO (run: make)"; exit 2; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
export HOME=$T/home TMPDIR=$T/tmp BIO_EXTENSIONS=$T/ext ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1
export GIT_CONFIG_GLOBAL=$T/gitconfig GIT_CONFIG_NOSYSTEM=1 GIT_TERMINAL_PROMPT=0
mkdir -p "$HOME" "$TMPDIR"
git config --global user.name Tester; git config --global user.email t@test.example
git config --global init.defaultBranch main

t() { local name=$1; shift; ( set -e; "$@" ) >"$T/out" 2>&1; local rc=$?
      if [ $rc = 0 ]; then echo "ok   $name"; else echo "FAIL $name (exit $rc)"; sed 's/^/     | /' "$T/out" | head -20; fi; }
# macOS has BSD tools: no timeout, no touch -d "40 days ago", no stat -c, and sed -i means something else.
command -v timeout >/dev/null 2>&1 || timeout() { perl -e 'alarm shift; exec @ARGV' "$@"; }
age() { local s=$1; shift; python3 -c 'import os,sys,time; t=time.time()-int(sys.argv[1]); [os.utime(p,(t,t)) for p in sys.argv[2:]]' "$s" "$@"; }
mode_of() { stat -c %a "$1" 2>/dev/null || stat -f %Lp "$1"; }
must_fail() { if "$@"; then echo "should have failed: $*"; return 1; fi; }
fresh() { cd "$(mktemp -d "$T/w.XXXXXX")"; "$BIO" make >/dev/null; "$BIO" who Tester t@test.example >/dev/null; }
# run a command and look for text in what it prints (stdout + stderr)
says() { local pat=$1; shift; local o; o=$("$@" 2>&1) || true; echo "$o" | grep -q -- "$pat" || { echo "expected '$pat' in: $o"; return 1; }; }

# ------------------------------------------------------------------ everyday use
t_basic() {
  fresh; echo one > a.txt; mkdir sub; echo two > sub/b.txt
  "$BIO" save first >/dev/null; says 'everything saved' "$BIO" s
  echo changed > a.txt; says 'M  a.txt' "$BIO" s
  "$BIO" save second >/dev/null; [ "$("$BIO" l | wc -l)" -eq 2 ]
  id=$("$BIO" l | tail -1 | cut -c1-8); "$BIO" restore "$id" a.txt >/dev/null; [ "$(cat a.txt)" = one ]
  says '0 problem' "$BIO" verify
}
t_undo_from_subfolder() {   # undo used to treat paths as relative to the repository root
  fresh; mkdir sub; echo x > sub/f; "$BIO" save a >/dev/null; echo changed > sub/f
  ( cd sub && "$BIO" undo f >/dev/null ); [ "$(cat sub/f)" = x ]
}
t_branches_and_merge() {
  fresh; printf 'a\nb\nc\n' > f; "$BIO" save base >/dev/null
  "$BIO" sw -c other >/dev/null; printf 'a\nB-other\nc\n' > f; "$BIO" save other >/dev/null
  "$BIO" sw main >/dev/null; printf 'a\nB-main\nc\n' > f; "$BIO" save main >/dev/null
  must_fail "$BIO" merge other >/dev/null; grep -q '<<<<<<<' f
  printf 'a\nfixed\nc\n' > f; "$BIO" save merged >/dev/null; says 'everything saved' "$BIO" s
}
t_merge_without_git() {       # the built-in fallback does a real 3-way merge
  fresh; mkdir "$T/nogit"; printf '#!/bin/sh\nexit 127\n' > "$T/nogit/git"; chmod +x "$T/nogit/git"
  export PATH="$T/nogit:$PATH"
  printf '1\n2\n3\n4\n5\n6\n7\n8\n' > f; printf 'a\nb\nc' > n; printf 'x\ny\nz\n' > c; "$BIO" save base >/dev/null
  "$BIO" sw -c other >/dev/null
  printf '1\n2\n3\n4\n5\n6\nSEVEN\n8\nnine\n' > f; printf 'a\nb\nC' > n; printf 'x\ntheirs\nz\n' > c; "$BIO" save other >/dev/null
  "$BIO" sw main >/dev/null
  printf '0\n1\nTWO\n3\n5\n6\n7\n8\n' > f; printf 'A\nb\nc' > n; printf 'x\nours\nz\n' > c; "$BIO" save main >/dev/null
  must_fail "$BIO" merge other >/dev/null
  printf '0\n1\nTWO\n3\n5\n6\nSEVEN\n8\nnine\n' | cmp - f
  printf 'A\nb\nC' | cmp - n
  printf 'x\n<<<<<<< yours\nours\n=======\ntheirs\n>>>>>>> theirs\nz\n' | cmp - c
}
t_merge_without_git_big() {   # tens of thousands of changed lines must not take minutes
  fresh; mkdir "$T/nogit-big"; printf '#!/bin/sh\nexit 127\n' > "$T/nogit-big/git"; chmod +x "$T/nogit-big/git"
  export PATH="$T/nogit-big:$PATH"
  gen() { python3 -c 'import sys
o,t=map(int,sys.argv[1:])
for i in range(40000): print(i, "ours" if o and i%4==0 else "theirs" if t and i%4==2 else "base")' "$@"; }
  gen 0 0 > f; "$BIO" save base >/dev/null
  "$BIO" sw -c other >/dev/null; gen 0 1 > f; "$BIO" save other >/dev/null
  "$BIO" sw main >/dev/null; gen 1 0 > f; "$BIO" save main >/dev/null
  timeout 60 "$BIO" merge other >/dev/null
  gen 1 1 | cmp - f
}
t_grep_with_ignore_files() { # the ignore files must stay options, not become the search text
  fresh; echo needle > a.txt; echo needle > x.log; echo '*.log' > .biignore
  says 'a.txt:1:needle' "$BIO" grep needle; [ "$("$BIO" grep needle | grep -c x.log)" = 0 ]
  mv .biignore .gitignore; says 'a.txt:1:needle' "$BIO" grep needle
  echo -x > d; says 'd:1:-x' "$BIO" grep -- -x
}
t_diff_odd_filename() {      # [sec] a file called -x must not be read as an option by diff
  fresh; echo a > ./-x; "$BIO" save one >/dev/null; echo b > ./-x; says '^+b' "$BIO" d
}
t_branch_names() {           # [sec] names that git or bio cannot handle are refused
  fresh; echo a > f; "$BIO" save one >/dev/null
  for bad in 'a..b' 'x.lock' 'a@{b' '.hidden' 'trailing.' '-opt' 'a//b'; do must_fail "$BIO" br "$bad" >/dev/null 2>&1; done
  "$BIO" br good/name >/dev/null
}
t_import_many_branches() {   # an import used to stop after the first new branch (nested strtok)
  mkdir src; cd src; git init -q; echo base > base.txt; git add -A; git commit -qm base
  for b in b1 b2 b3; do git checkout -q -b $b main; echo $b > $b.txt; git add -A; git commit -qm $b; done; git checkout -q main
  "$BIO" make >/dev/null; [ "$("$BIO" br | wc -l)" -eq 4 ]
}

# ------------------------------------------------------------------ secrets guard
t_secrets_name()  { fresh; echo 'KEY=1' > .env; must_fail "$BIO" save s >/dev/null 2>&1; "$BIO" save -f s >/dev/null; }
t_secrets_token() { fresh; echo 'eyJhbGciOiJIUzI1NiIsInR5cCI6.eyJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6.SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV' > t.txt; must_fail "$BIO" save j >/dev/null 2>&1; }
t_secrets_no_false_hit() {   # "task-" is not an "sk-" key
  fresh; echo 'see task-manager-configuration-handler-service-registry for details' > notes.txt; "$BIO" save ok >/dev/null
}

# ------------------------------------------------------------------ security regressions
mkzip() { python3 - "$@" <<'EOF'
import sys, zipfile, tarfile, io
kind, out = sys.argv[1], sys.argv[2]
if kind == 'gitconfig':          # a .git/config that runs a program when git touches the folder
    z = zipfile.ZipFile(out, 'w'); marker = sys.argv[3]
    z.writestr('hello.txt', 'hi\n'); z.writestr('.git/HEAD', 'ref: refs/heads/main\n')
    z.writestr('.git/config', '[core]\n\trepositoryformatversion = 0\n\tfsmonitor = touch ' + marker + '\n')
    z.writestr('.git/objects/info/.keep', ''); z.writestr('.git/refs/heads/.keep', '')
    z.writestr('.bio/secrets-allow', '*\n'); z.close()
elif kind == 'symlink':
    z = zipfile.ZipFile(out, 'w'); zi = zipfile.ZipInfo('link'); zi.external_attr = 0o120777 << 16
    z.writestr(zi, '/etc'); z.writestr('ok.txt', 'x'); z.close()
elif kind == 'traversal':
    z = zipfile.ZipFile(out, 'w'); z.writestr('../escaped.txt', 'x'); z.close()
elif kind == 'tartraversal':
    tf = tarfile.open(out, 'w:gz'); ti = tarfile.TarInfo('../escaped.txt'); ti.size = 1; tf.addfile(ti, io.BytesIO(b'x')); tf.close()
EOF
}
t_zip_cannot_run_programs() {  # [sec] bio clone of a .zip with a hostile .git/config must not run anything
  mkzip gitconfig evil.zip "$T/PWNED"; "$BIO" clone ./evil.zip out >/dev/null 2>&1
  [ ! -e "$T/PWNED" ]; [ ! -e out/.bio/secrets-allow ]; [ -f out/hello.txt ]
}
t_zip_links_refused()      { mkzip symlink l.zip; must_fail "$BIO" clone ./l.zip out >/dev/null 2>&1; [ ! -e out ]; }
t_zip_traversal_refused()  { mkdir deep; cd deep; mkzip traversal p.zip; must_fail "$BIO" clone ./p.zip out >/dev/null 2>&1; [ ! -e ../escaped.txt ]; }
t_tar_traversal_refused()  { mkdir deep; cd deep; mkzip tartraversal p.tar.gz; must_fail "$BIO" clone ./p.tar.gz out >/dev/null 2>&1; [ ! -e ../escaped.txt ]; }
t_clone_option_injection() {   # [sec] an address that looks like an option is refused
  must_fail "$BIO" clone '--upload-pack=touch PWNED2' >/dev/null 2>&1; [ ! -e PWNED2 ]
  fresh; echo a > f; "$BIO" save one >/dev/null; must_fail "$BIO" link '-oProxyCommand=touch PWNED3' >/dev/null 2>&1; [ ! -e PWNED3 ]
}
t_planted_temp_link() {        # [sec] a repository cannot ship a link named like bio's temp files (bio used to write through it)
  mkdir src; cd src; git init -q; echo victim > ../victim; ln -s "$PWD/../victim" .bio-tmp-1-file; echo hi > file
  git add -A; git commit -qm x; cd ..
  says 'ignoring unsafe path' "$BIO" clone ./src out
  ( cd out && echo more >> file && "$BIO" save more >/dev/null ); [ "$(cat victim)" = victim ]
}
mkstore() { python3 - <<'EOF'
import hashlib, os
def put(data):
    h = hashlib.sha256(data).hexdigest(); p = '.bio/obj/%s/%s' % (h[:2], h[2:])
    os.makedirs(os.path.dirname(p), exist_ok=True); open(p, 'wb').write(data); return h
tree = put(b"100644 " + b"a" * 200 + b" evil.txt\n100644 " + b"b" * 64 + b" ../../x\n160000 " + b"c" * 64 + b" sub\n")
c = put(("tree %s\nauthor T <t@t> 1 +0000\ncommitter T <t@t> 1 +0000\n\nevil\n" % tree).encode())
os.makedirs('.bio/refs', exist_ok=True); open('.bio/refs/main', 'w').write(c + "\n")
EOF
}
t_hostile_store() {            # [sec] a store with consistent hashes but hostile entries: no crash, entries ignored
  fresh; mkstore; says 'ignoring damaged entry' "$BIO" s; "$BIO" undo >/dev/null 2>&1 || true; [ ! -e ../x ]
}
t_tampered_object() {          # [sec] an object that no longer matches its name is refused
  fresh; echo data > f; "$BIO" save one >/dev/null
  c=$(cat .bio/refs/main); tr=$(grep '^tree ' ".bio/obj/${c:0:2}/${c:2}" | cut -c6-)
  chmod u+w ".bio/obj/${tr:0:2}/${tr:2}"; echo junk >> ".bio/obj/${tr:0:2}/${tr:2}"
  must_fail "$BIO" s >/dev/null 2>&1; says 'damaged' "$BIO" verify
}
t_identity_cannot_forge_headers() {  # [sec] a name with a line break must not add commit header lines
  fresh; "$BIO" who $'Evil\nauthor Z <z@z> 1 +0000' mail@x.y >/dev/null; echo a > f; "$BIO" save m >/dev/null
  c=$(cat .bio/refs/main); [ "$(grep -c '^author ' ".bio/obj/${c:0:2}/${c:2}")" -eq 1 ]
}
t_plugin_folder_permissions() {      # [sec] bio loads code from the extensions folder: it must be yours alone
  fresh; mkdir "$T/open-ext"; chmod 777 "$T/open-ext"
  BIO_EXTENSIONS=$T/open-ext must_fail "$BIO" plugin new hello >/dev/null 2>&1
}
t_hostile_gitignore_is_fast() {      # [sec] a pattern full of * must not freeze bio
  fresh; printf '%s\n' '*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b' > .gitignore; head -c 3000 /dev/zero | tr '\0' a > aaaa; echo x > ok
  timeout 20 "$BIO" save s >/dev/null
}
t_long_history_export() {            # [sec] exporting a long history used to recurse once per commit
  [ -n "$BIO_FAST" ] && return 0
  mkdir src; cd src; git init -q
  python3 - <<'EOF' | git fast-import --quiet
import sys
for i in range(1, 601):
    sys.stdout.write("commit refs/heads/main\nmark :%d\ncommitter T <t@t> %d +0000\ndata 2\nc\n" % (i, 1600000000 + i))
    if i > 1: sys.stdout.write("from :%d\n" % (i - 1))
    sys.stdout.write("M 100644 inline f\ndata %d\n%d\n\n" % (len(str(i)), i))
EOF
  git checkout -q -f main; "$BIO" make >/dev/null; rm -rf .git .bio/map/b2g .bio/map/g2b; mkdir -p .bio/map/b2g .bio/map/g2b
  ( ulimit -s 512; "$BIO" sync >/dev/null ); [ "$(git rev-list --count HEAD)" -eq 600 ]
}

# ------------------------------------------------------------------ group A (data loss and security)
t_autosave_secrets_guard() {   # [sec] A1: the automatic save before sw/back/merge/push/pull obeys the secrets guard
  fresh; echo base > f; "$BIO" save one >/dev/null; "$BIO" br other >/dev/null
  echo 'KEY=1' > .env
  must_fail "$BIO" sw other >/dev/null 2>&1; says 'possible secrets' "$BIO" sw other
  must_fail "$BIO" back >/dev/null 2>&1
  must_fail "$BIO" merge other >/dev/null 2>&1
  [ "$(cat .bio/refs/main)" = "$(cat .bio/refs/other)" ]            # nothing was saved behind our back
  git init -q --bare "$T/srv.git"; "$BIO" link "$T/srv.git" >/dev/null
  must_fail "$BIO" push >/dev/null 2>&1
  [ -z "$(git --git-dir="$T/srv.git" for-each-ref)" ]               # nothing reached the server
  "$BIO" sw -f other >/dev/null; "$BIO" sw main >/dev/null
}

t_unreadable_not_deleted() {   # A3: a file or folder bio cannot read stops the save instead of being saved as deleted
  [ "$(id -u)" = 0 ] && return 0
  fresh; echo a > f; mkdir d; echo b > d/g; mkdir e; echo c > e/h; "$BIO" save one >/dev/null
  before=$(cat .bio/refs/main)
  chmod 000 d/g; chmod 000 e
  must_fail "$BIO" save two >/dev/null 2>&1; says 'd/g' "$BIO" save two; says 'e' "$BIO" s
  [ "$(cat .bio/refs/main)" = "$before" ]
  chmod 755 e; chmod 644 d/g; says 'everything saved' "$BIO" s
}

t_restore_keeps_backup() {     # A4: restore must not destroy unsaved work (it is backed up and can be restored)
  fresh; echo v1 > f; "$BIO" save one >/dev/null; echo v2 > f; "$BIO" save two >/dev/null
  id1=$("$BIO" l | tail -1 | cut -c1-8)
  echo mine-unsaved > f
  o=$("$BIO" restore "$id1" f); [ "$(cat f)" = v1 ]
  bk=$(echo "$o" | sed -n 's/.*backed up as \([0-9a-f]*\).*/\1/p'); [ -n "$bk" ]
  "$BIO" restore "$bk" f >/dev/null; [ "$(cat f)" = mine-unsaved ]
  [ -s .bio/UNDO ]
}

t_branch_delete() {            # A5: -d refuses unmerged work, -D forces, and a deleted branch stays deleted even if git packed it
  fresh; echo a > f; "$BIO" save one >/dev/null
  "$BIO" sw -c u >/dev/null; echo b > g; "$BIO" save two >/dev/null; "$BIO" sw main >/dev/null
  must_fail "$BIO" br -d u >/dev/null 2>&1; "$BIO" br -D u >/dev/null; must_fail "$BIO" br -d u >/dev/null 2>&1
  mkdir "$T/pk" && cd "$T/pk"; git init -q; echo x > x; git add -A; git commit -qm base; git branch feat; git pack-refs --all
  "$BIO" make >/dev/null; "$BIO" br | grep -q feat; "$BIO" br -d feat >/dev/null
  must_fail git rev-parse --verify -q refs/heads/feat; "$BIO" s >/dev/null; ! "$BIO" br | grep -q feat
}

gitrepo() { mkdir -p "$1"; cd "$1"; git init -q; for i in 1 2 3; do echo $i > f; git add -A; git commit -qm "c$i"; done; "$BIO" make >/dev/null; "$BIO" who Tester t@test.example >/dev/null; }
t_sync_follows_git_reset() {   # A2: git reset --hard / amend are followed by bio and not undone by the export
  gitrepo "$T/s1"; git reset -q --hard HEAD~1
  says 'everything saved' "$BIO" s; [ "$("$BIO" l | wc -l)" -eq 2 ]; [ "$(git rev-parse HEAD)" = "$(git rev-parse HEAD)" ]
  "$BIO" sync >/dev/null; [ "$(git log --oneline | wc -l)" -eq 2 ]; [ "$(cat f)" = 2 ]
  git commit -q --amend -m rewritten; "$BIO" s >/dev/null; says 'rewritten' "$BIO" l; [ "$("$BIO" l | wc -l)" -eq 2 ]
  "$BIO" sync >/dev/null; [ "$(git log -1 --format=%s)" = rewritten ]
}
mkdiverge() {                  # both sides move: bio saves one file, git commits another
  gitrepo "$1"; "$BIO" sync >/dev/null; "$BIO" sync off >/dev/null; echo b > bf; "$BIO" save bio-side >/dev/null
  echo g > gf; git add gf; git commit -qm git-side
}
t_sync_divergence() {          # A2: a real divergence is reported once; --prefer-git / --prefer-bio settle it
  mkdiverge "$T/s2"; says 'changed in bio AND in git' "$BIO" sync on
  [ "$("$BIO" sync 2>&1 | grep -c 'changed in bio AND')" = 0 ]
  "$BIO" sync --prefer-git >/dev/null; [ "$("$BIO" l | head -1 | cut -c10-)" != "" ]; says 'git-side' "$BIO" l; [ ! -e .bio/diverged ]
  mkdiverge "$T/s3"; "$BIO" sync on >/dev/null 2>&1; "$BIO" sync --prefer-bio >/dev/null
  [ "$(git log -1 --format=%s)" = bio-side ]; [ ! -e .bio/diverged ]
}

# further tests live in tests/team2.sh and tests/team3.sh (they define t_* functions and add to EXTRA_TESTS), sourced here
[ -f "$(dirname "$0")/team2.sh" ] && . "$(dirname "$0")/team2.sh"
[ -f "$(dirname "$0")/team3.sh" ] && . "$(dirname "$0")/team3.sh"

t_reflog() {                   # A6: every ref move is logged, bio reflog shows it, tidy keeps what the last 90 days point at
  fresh; echo a > f; "$BIO" save one >/dev/null; echo b > f; "$BIO" save two >/dev/null
  "$BIO" sw -c tmp >/dev/null; echo c > f; "$BIO" save three >/dev/null; cid=$(cat .bio/refs/tmp)
  "$BIO" sw main >/dev/null; "$BIO" br -D tmp >/dev/null
  [ "$("$BIO" reflog all | grep -c ' save ')" -ge 3 ]; says 'ref:main -> ref:tmp' "$BIO" reflog
  grep -q " tmp $cid -" .bio/reflog          # the delete is logged with the old id
  age $((40*86400)) $(find .bio/obj -type f)
  "$BIO" tidy -y >/dev/null; [ -e ".bio/obj/${cid:0:2}/${cid:2}" ]
  rm -f .bio/LAST_SAVE .bio/UNDO; sed "s/^[0-9]* /1000000 /" .bio/reflog > ../reflog.new; cat ../reflog.new > .bio/reflog; "$BIO" tidy -y >/dev/null; [ ! -e ".bio/obj/${cid:0:2}/${cid:2}" ]
  says '0 problem' "$BIO" verify
}

t_hook_changes_in_commit() {   # B1: a pre-commit formatter's changes are part of the commit and nothing is left unsaved
  fresh; echo x > g; "$BIO" save first >/dev/null
  printf '#!/bin/sh\nsed "s/foo/FOO/" f > f.new && mv f.new f\n' > .git/hooks/pre-commit; chmod +x .git/hooks/pre-commit
  echo foo > f; "$BIO" save two >/dev/null; [ "$(cat f)" = FOO ]
  says 'everything saved' "$BIO" s
  rm f; "$BIO" undo f >/dev/null; [ "$(cat f)" = FOO ]
}

t_stale_temp_files() {         # B2: old temp files of dead processes are removed by tidy and verify; recent ones and live PIDs stay
  fresh; echo a > f; mkdir sub; "$BIO" save one >/dev/null
  grep -q '\.bio-tmp-\*' .git/info/exclude
  touch sub/.bio-tmp-old sub/.bio-tmp-new .bio/obj/.tmp-4194300 .bio/obj/.imp-4194300 ".bio/obj/.tmp-$$"
  age $((3*3600)) sub/.bio-tmp-old .bio/obj/.tmp-4194300 .bio/obj/.imp-4194300 ".bio/obj/.tmp-$$"
  says 'stale temporary' "$BIO" tidy; [ -e sub/.bio-tmp-old ]
  "$BIO" tidy -y >/dev/null
  [ ! -e sub/.bio-tmp-old ] && [ ! -e .bio/obj/.tmp-4194300 ] && [ ! -e .bio/obj/.imp-4194300 ]
  [ -e sub/.bio-tmp-new ] && [ -e ".bio/obj/.tmp-$$" ]
  age $((3*3600)) sub/.bio-tmp-new; "$BIO" verify >/dev/null; [ ! -e sub/.bio-tmp-new ]
}

t_plugin_umask_002() {         # B3: with umask 002 the new extensions folder is made 0700 instead of failing the permission check
  fresh; ( umask 002; BIO_EXTENSIONS=$T/new-ext "$BIO" plugin new hello >/dev/null )
  [ "$(mode_of "$T/new-ext")" = 700 ] && [ -f "$T/new-ext/hello.c" ]
}

t_file_modes_follow_umask() {  # B4: restored files get 0666/0777 minus umask; .bio itself is 0700
  fresh; echo a > f; echo '#!/bin/sh' > x.sh; chmod +x x.sh; "$BIO" save one >/dev/null
  [ "$(mode_of .bio)" = 700 ]
  id=$("$BIO" l | head -1 | cut -c1-8)
  for u in 022 002 077; do
    rm -f f x.sh; ( umask $u; "$BIO" restore "$id" f x.sh >/dev/null )
    case $u in 022) ef=644; ex=755;; 002) ef=664; ex=775;; 077) ef=600; ex=700;; esac
    [ "$(mode_of f)" = $ef ] && [ "$(mode_of x.sh)" = $ex ] || { echo "umask $u: f=$(mode_of f) x=$(mode_of x.sh)"; return 1; }
  done
}

t_big_files_diff_merge() {     # B5: diff and merge never load a file over BIG_FILE into memory
  fresh; head -c 5000000 /dev/zero | tr '\0' a > big; echo >> big; echo s > small; "$BIO" save one >/dev/null; "$BIO" br other >/dev/null
  echo yours >> big; echo more >> small; says 'big file changed: big' "$BIO" d; says '+more' "$BIO" d
  "$BIO" save two >/dev/null; "$BIO" sw other >/dev/null; echo theirs >> big; "$BIO" save three >/dev/null; "$BIO" sw main >/dev/null
  says 'big file changed on both sides' "$BIO" merge other
}

t_reserved_names() {   # a branch called HEAD made the git mirror ambiguous
  fresh; echo 1 > f; "$BIO" save one >/dev/null
  for n in HEAD FETCH_HEAD ORIG_HEAD MERGE_HEAD; do
    says 'reserved name' "$BIO" br "$n"; says 'reserved name' "$BIO" sw -c "$n"; says 'reserved name' "$BIO" br -m main "$n"
  done
}
t_watch_seconds() {   # a bad value used to start watching with the default
  fresh; for v in abc 5x 0 -1; do says 'usage: bio watch' timeout 5 "$BIO" watch "$v"; done
}
t_tilde() {
  fresh; echo 1 > f; "$BIO" save one >/dev/null; echo 2 > f; "$BIO" save two >/dev/null
  for id in '~1' 'HEAD~1' 'main~1'; do
    echo x > f; "$BIO" restore "$id" f >/dev/null; [ "$(cat f)" = 1 ]
  done
  says one "$BIO" show '~1'; echo 2 > f; says '+2' "$BIO" d '~1' f; "$BIO" archive '~1' out.tar.gz >/dev/null; [ -s out.tar.gz ]
  must_fail "$BIO" show '~9'; must_fail "$BIO" show '~x'
}

for f in t_reserved_names t_watch_seconds t_tilde t_basic t_undo_from_subfolder t_branches_and_merge t_merge_without_git t_merge_without_git_big t_grep_with_ignore_files t_diff_odd_filename t_branch_names t_import_many_branches \
         t_secrets_name t_secrets_token t_secrets_no_false_hit \
         t_zip_cannot_run_programs t_zip_links_refused t_zip_traversal_refused t_tar_traversal_refused t_clone_option_injection \
         t_planted_temp_link t_hostile_store t_tampered_object t_identity_cannot_forge_headers t_plugin_folder_permissions \
         t_hostile_gitignore_is_fast t_long_history_export \
         t_autosave_secrets_guard t_unreadable_not_deleted t_restore_keeps_backup t_branch_delete t_sync_follows_git_reset t_sync_divergence t_reflog t_hook_changes_in_commit t_stale_temp_files t_plugin_umask_002 t_file_modes_follow_umask t_big_files_diff_merge $EXTRA_TESTS; do
  [ -n "$BIO_ONLY" ] && case " $BIO_ONLY " in *" ${f#t_} "*) ;; *) continue;; esac   # BIO_ONLY="name1 name2" runs just those
  mkdir -p "$T/case-$f"; ( cd "$T/case-$f" && t "${f#t_}" "$f" )
done | tee "$T/results"
bad=$(grep -c '^FAIL' "$T/results"); n=$(grep -c -E '^(ok|FAIL)' "$T/results")
echo; echo "$((n - bad))/$n passed"; [ "$bad" = 0 ]
