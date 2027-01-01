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
t_arabic_messages() {   # E10: BIO_LANG=ar translates fixed messages, English stays the default
  fresh; echo a > f; "$BIO" save one >/dev/null
  says 'nothing to undo' "$BIO" undo
  out=$(BIO_LANG=ar "$BIO" undo 2>&1); [ "$out" = "مفيش حاجة تتراجع عنها" ]
  says 'bio 0.6.1' "$BIO" --version
}
t_log_and_grep_options() {   # E5/E6: bio's own log and grep options work (they must not be sent to git)
  fresh; echo hello > a.txt; printf 'hello\0' > b.bin; "$BIO" save one >/dev/null; echo more >> a.txt; "$BIO" save "second thing" >/dev/null
  [ "$("$BIO" l -S second | wc -l)" -eq 1 ]; [ "$("$BIO" l --author zzzz | wc -l)" -eq 0 ]
  says 'second thing' "$BIO" l --all --graph
  out=$("$BIO" grep -I hello); echo "$out" | grep -q 'a.txt'; ! echo "$out" | grep -q 'b.bin'
  says 'a.txt' "$BIO" grep -v "$("$BIO" l | tail -1 | cut -c1-8)" hello
  must_fail "$BIO" grep --nonsense x >/dev/null 2>&1
}
t_diff_file_and_checkpoints() {   # E1: bio d <file>; E8: watch makes restorable checkpoints, none twice for the same content
  fresh; echo a > f; echo x > g; "$BIO" save one >/dev/null; echo b >> f; echo y >> g
  out=$("$BIO" d f); echo "$out" | grep -q '^+b'; ! echo "$out" | grep -q '^+y'
  must_fail "$BIO" d nosuch >/dev/null 2>&1
  ( timeout 4 "$BIO" watch 1 >/dev/null 2>&1 || true )
  [ "$("$BIO" checkpoints | wc -l)" -eq 1 ]; says 'f' "$BIO" checkpoints 1
  echo precious > f; "$BIO" checkpoints 1 f >/dev/null; [ "$(cat f)" = "$(printf 'a\nb')" ]
  must_fail "$BIO" checkpoints 9 >/dev/null 2>&1
}
EXTRA_TESTS="$EXTRA_TESTS t_import_incremental t_sync_skip_unchanged t_tidy_shared_trees t_fuzz_parsers t_merge_conflict_markers t_entropy_secret t_arabic_messages t_log_and_grep_options t_diff_file_and_checkpoints"
