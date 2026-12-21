# Tests for the second half of the work. Sourced by run.sh: define t_* functions and add them to EXTRA_TESTS.
EXTRA_TESTS="$EXTRA_TESTS t_flags_strict t_flags_forward_git"

t_flags_strict() {           # B8: an unknown flag is an error instead of being silently dropped; -- ends the flags
  fresh; echo a > f
  must_fail "$BIO" save --bogus msg >/dev/null 2>&1
  says "unknown option '--bogus'" "$BIO" save --bogus msg
  [ "$("$BIO" l | wc -l)" -eq 0 ] || [ "$("$BIO" l)" = "nothing saved yet" ]       # nothing was saved by the failed attempts
  "$BIO" save -- -starts-with-dash >/dev/null; says 'starts-with-dash' "$BIO" l
  echo b >> f; "$BIO" save -m "with -m" >/dev/null; says 'with -m' "$BIO" l
  fresh                      # no .git yet (bio creates it on the first save), so nothing can be forwarded
  says "unknown option '--nope' for diff" "$BIO" d --nope
  says "unknown option '-z' for status" "$BIO" s -z
  says "unknown option '--oneline' for log" "$BIO" l --oneline
}
t_flags_forward_git() {      # B8: in a git folder, unknown flags of status/diff/log go to git
  gitrepo "$T/fwd"; echo a > f; "$BIO" save one >/dev/null
  echo more >> f
  says 'f' "$BIO" d --stat
  says 'one' "$BIO" l --oneline
  says 'f' "$BIO" s --short
}

t_log_utf8_names() {         # B9: bio log pads and cuts names by characters, never in the middle of a UTF-8 letter
  fresh; "$BIO" who "ااااااااااااااا" a@b.example >/dev/null; echo x > f; "$BIO" save longname >/dev/null
  twelve=$(printf 'ا%.0s' 1 2 3 4 5 6 7 8 9 10 11 12)
  "$BIO" l | head -1 | grep -qF "  ${twelve}  longname"
  "$BIO" who Ab a@b.example >/dev/null; echo y > f; "$BIO" save shortname >/dev/null
  "$BIO" l | head -1 | grep -qF "  Ab            shortname"       # Ab + 10 spaces, then the 2-space gap
}
EXTRA_TESTS="$EXTRA_TESTS t_log_utf8_names"

t_back_digit_ids() {         # B10: an id that happens to be all digits (1234) is an id, not "go back 1234 versions"; ~N and -n N are counts
  fresh; echo 0 > f; "$BIO" save v0 >/dev/null; first=$(cat .bio/refs/main)
  i=1; id=
  while [ $i -le 200 ]; do
    echo $i > f; "$BIO" save "v$i" >/dev/null; c=$(cat .bio/refs/main); p=${c:0:4}
    case $p in *[!0-9]*|0000) ;; *) id=$c; break;; esac
    i=$((i+1))
  done
  [ -n "$id" ] || { echo "no all-digit id in 200 saves (extremely unlikely)"; return 1; }
  echo changed > f
  says "now viewing ${id:0:8}" "$BIO" back "${id:0:4}"
  "$BIO" sw main >/dev/null; k=$(( $("$BIO" l all | wc -l) - 1 ))     # the unsaved edit was saved first, so count again
  says "now viewing ${first:0:8}" "$BIO" back "~$k"
  "$BIO" sw main >/dev/null; says "now viewing ${first:0:8}" "$BIO" back -n "$k"
  "$BIO" sw main >/dev/null; must_fail "$BIO" back ~x >/dev/null 2>&1; must_fail "$BIO" back -n 0 >/dev/null 2>&1
}
EXTRA_TESTS="$EXTRA_TESTS t_back_digit_ids"

t_plugin_reserved_names() {  # B11: a plugin cannot take the name of a bio command or a common git command
  fresh
  for nm in save status grep rebase stash log; do
    must_fail "$BIO" plugin new $nm >/dev/null 2>&1
    says "already a command" "$BIO" plugin new $nm
    [ ! -e "$BIO_EXTENSIONS/$nm.c" ]
  done
  "$BIO" plugin new hello-world >/dev/null; [ -e "$BIO_EXTENSIONS/hello-world.c" ]
}
EXTRA_TESTS="$EXTRA_TESTS t_plugin_reserved_names"

t_lock_flock_and_stale() {   # B12: a dead owner never blocks (no stale lock); a live flock holder makes bio wait; many commands in parallel all finish
  fresh; echo a > f; "$BIO" save one >/dev/null
  echo 999999 > .bio/LOCK; says 'everything saved' "$BIO" s            # a leftover pid file from an old run
  rm -f .bio/LOCK; "$BIO" s >/dev/null
  for i in 1 2 3 4 5 6; do ( "$BIO" s >/dev/null 2>&1 || echo "parallel $i failed" ) & done > "$T/par.out"; wait
  [ ! -s "$T/par.out" ] || { cat "$T/par.out"; return 1; }
  command -v python3 >/dev/null || return 0                            # the holder below needs python3
  [ -z "$BIO_NO_FLOCK_BUILD" ] || return 0                             # a build made with -DBIO_NO_FLOCK uses the pid file, which a flock holder does not touch
  python3 -c 'import fcntl,time,sys; f=open(".bio/LOCK","a+"); fcntl.flock(f, fcntl.LOCK_EX); sys.stdout.write("held\n"); sys.stdout.flush(); time.sleep(2)' > "$T/held" &
  while [ ! -s "$T/held" ]; do sleep 0.1; done
  s0=$(date +%s); says 'everything saved' "$BIO" s; s1=$(date +%s); wait
  [ $((s1 - s0)) -ge 1 ]                                               # it really waited for the holder
}
EXTRA_TESTS="$EXTRA_TESTS t_lock_flock_and_stale"

t_branch_name_clashes() {    # B13: DEL in a name, and a branch called a next to a/b, are refused with a clear message before anything is written
  fresh; echo a > f; "$BIO" save one >/dev/null
  must_fail "$BIO" br "$(printf 'bad\177name')" >/dev/null 2>&1; says 'bad branch name' "$BIO" br "$(printf 'bad\177name')"
  "$BIO" br a >/dev/null; must_fail "$BIO" br a/b >/dev/null 2>&1; says "'a' is already a branch name in the way" "$BIO" br a/b
  must_fail "$BIO" sw -c a/b >/dev/null 2>&1
  "$BIO" br x/y >/dev/null; must_fail "$BIO" br x >/dev/null 2>&1; says "'x/...'" "$BIO" br x
  "$BIO" br x/z >/dev/null; "$BIO" sw -c q/r >/dev/null            # unrelated nested names still work
  [ ! -e .bio/refs/a/b ]; says '0 problem' "$BIO" verify
}
EXTRA_TESTS="$EXTRA_TESTS t_branch_name_clashes"
