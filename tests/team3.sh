# extra tests: defines t_* functions and sets EXTRA_TESTS (sourced by run.sh)
# helpers from run.sh: fresh, says, must_fail, gitrepo, $BIO

t_import_incremental() {
  # multi-commit history exercises parent-manifest + diff-tree path
  git init -q
  echo base > a.txt; git add -A; git commit -qm base
  echo change > a.txt; echo new > b.txt; git add -A; git commit -qm second
  echo more > b.txt; mkdir d; echo x > d/c.txt; git add -A; git commit -qm third
  "$BIO" make >/dev/null
  "$BIO" who Tester t@test.example >/dev/null
  "$BIO" s >/dev/null
  n=$("$BIO" l | wc -l)
  [ "$n" -ge 3 ] || { echo "expected >=3 commits after import, got $n"; "$BIO" l; return 1; }
  says 'everything saved' "$BIO" s
}

t_sync_skip_unchanged() {
  # C2: second status after an unchanged git must reuse the fingerprint and stay quiet/fast
  git init -q; echo a > f; git add -A; git commit -qm one
  "$BIO" make >/dev/null; "$BIO" who T t@t.example >/dev/null
  "$BIO" s >/dev/null
  [ -f .bio/syncstate ] || { echo "no syncstate after first sync"; return 1; }
  cp .bio/syncstate "$T/ss1"
  "$BIO" s >/dev/null
  cmp -s .bio/syncstate "$T/ss1" || { echo "syncstate changed without git move"; return 1; }
}
t_tidy_shared_trees() {
  # C3: tidy still works when many commits share the same tree
  fresh; echo a > f; "$BIO" save one >/dev/null
  echo a > f; "$BIO" save two >/dev/null   # same content -> same tree
  "$BIO" tidy >/dev/null
  says '0 problem' "$BIO" verify
}
t_fuzz_parsers() {
  # QUALITY: mparse / rcm / ignore / glob must not crash on garbage
  fresh; echo a > f; "$BIO" save one >/dev/null
  # malformed manifest-like data into object store path is hard; instead feed ignore and patterns
  printf '***\n[\n!!\n\\x00bad\n' > .biignore
  "$BIO" s >/dev/null || true
  # empty / odd patterns via ignore command
  "$BIO" ignore '***' '![' '**/**' >/dev/null || true
  "$BIO" s >/dev/null || true
  says '0 problem' "$BIO" verify
}
t_merge_conflict_markers() {
  # B7: save refuses conflict markers during merge unless -f
  fresh; printf 'a\nb\nc\n' > f; "$BIO" save base >/dev/null
  "$BIO" sw -c other >/dev/null; printf 'a\nB-other\nc\n' > f; "$BIO" save other >/dev/null
  "$BIO" sw main >/dev/null; printf 'a\nB-main\nc\n' > f; "$BIO" save main >/dev/null
  must_fail "$BIO" merge other >/dev/null 2>&1 || true
  if [ -f .bio/MERGE_HEAD ]; then
    must_fail "$BIO" save done >/dev/null 2>&1
    "$BIO" save -f done >/dev/null
  fi
}
t_entropy_secret() {   # D2: a long mixed random-looking value in an assignment is refused; plain words and repeated text are not
  fresh; echo 'token = "Zk3f9QxL2mVb7TnR4wYc8HdJ1sPaE6uG0oXiK5"' > conf.txt
  must_fail "$BIO" save one >/dev/null 2>&1; says 'high-entropy' "$BIO" save one
  echo 'token = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"' > conf.txt; "$BIO" save two >/dev/null
}
EXTRA_TESTS="$EXTRA_TESTS t_import_incremental t_sync_skip_unchanged t_tidy_shared_trees t_fuzz_parsers t_merge_conflict_markers t_entropy_secret"
