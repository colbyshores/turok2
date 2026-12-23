#!/usr/bin/env bash
# gates.sh <ninja build dir> [archive.o2r] [rom.z64]: every check a renderer change must pass on the PC, in about ten seconds.
#   Builds first. Then: no display lists and no interpreter (check_no_gbi.sh), no picture-changing switch (check_no_switches.sh), the alignment of
#   the data image (check_align.py), the self-tests, and the golden pictures of docs/STATUS.md.
# Runs on Xvfb displays of its own (never on a real one). Exit 0 only if everything passes. The goldens hold for Mesa's
# software renderer; on another GL driver the pictures may differ without being wrong.
set -u
[ $# -ge 1 ] || { sed -n '2,6p' "$0"; exit 2; }
B="$(realpath "$1")"; A="$(realpath "${2:-/tmp/t2out/turok2.o2r}")"; R="${3:+$(realpath "$3")}"; cd "$(dirname "$0")/../.." || exit 2
R="${R:-$(realpath baserom.us.z64)}"; BIN="$B/app/turok2"; W="$B/gates"; NEW="START@4400 A@4500 A@4700 A@4800"
for f in "$BIN" "$A" "$R"; do [ -f "$f" ] || { echo "gates: no such file: $f" >&2; exit 2; }; done
mkdir -p "$W"; find "$W" -maxdepth 1 -type f \( -name 'g*' -o -name 'r?' -o -name '*.log' \) -delete   # an older run's results
grep -qx "CMAKE_HOME_DIRECTORY:INTERNAL=$PWD/port" "$B/CMakeCache.txt" || { echo "gates: $B is not a build of $PWD" >&2; exit 2; }
ninja -C "$B" turok2 > "$W/build.log" 2>&1 || { echo "FAIL  the build ($W/build.log)"; exit 1; }     # never test an old binary
miss="$(ldd "$BIN" | grep "not found")"; [ -z "$miss" ] || { echo "FAIL  the game cannot start, set LD_LIBRARY_PATH:"; echo "$miss"; exit 1; }
export SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 T2_NO_SWAP=1; unset WAYLAND_DISPLAY

xrun() {    # xrun <log> <args...>: the game on a display that Xvfb picks itself
  local log="$1" x d; shift
  exec {fd}<> <(:); Xvfb -displayfd $fd -screen 0 1280x960x24 -nolisten tcp >/dev/null 2>&1 & x=$!
  read -r -t 20 -u $fd d || { echo "no Xvfb" > "$log"; kill $x; return 1; }
  (cd "$W" && DISPLAY=":$d" timeout -k 5 150 "$BIN" --archive "$A" --rom "$R" --game --draw --no-window --pak-blank --skip-pak-check "$@") > "$log" 2>&1
  local rc=$?; kill $x; wait $x 2>/dev/null; return $rc
}
say() { if [ "$1" = 0 ]; then echo "PASS  $2"; else echo "FAIL  $2"; fi; }
golden() {  # golden <frame in the table> <input> <row text>: compare with docs/STATUS.md
  local f="$1" out="$W/g$3" want got
  want="$(grep -F "$4" docs/STATUS.md | grep -oE '`[0-9a-f]{16}`' | head -1 | tr -d '`')"
  T2_SHOT="$out" T2_SHOT_EVERY="$f" T2_DRAW_FROM=$((f - 3)) xrun "$out.log" ${2:+--input "$2"} --frames $((f + 4)); local rc=$?
  got="$(sha256sum "$out".*.ppm 2>/dev/null | head -1 | cut -c1-16)"
  [ $rc = 0 ] && [ -n "$want" ] && [ "$got" = "$want" ]; say $? "golden $3: ${got:-no picture} (want ${want:-?})"
}
selftests() {
  TUROK_SELFTEST=clip,frame,owner,rendermodes,dcr,tex,vp,decoder,skinmesh,lit,recipes xrun "$W/self.log" --frames 3
  [ $? = 0 ] && ! grep -q FAIL "$W/self.log" && [ "$(grep -c PASS "$W/self.log")" -ge 11 ]
  say $? "self-tests: $(grep -c PASS "$W/self.log") pass, $(grep -c FAIL "$W/self.log") fail"
}
{ out="$(tools/check_no_gbi.sh "$BIN" 2>&1)"; say $? "$(tail -1 <<<"$out")"
  out="$(tools/check_no_switches.sh 2>&1)"; say $? "$(tail -1 <<<"$out")"
  out="$(python3 tools/port/check_align.py "$B" "$BIN" 2>&1)"; say $? "$(tail -1 <<<"$out")"; } > "$W/r0" &
{ golden 13201 "$NEW" game '| 13201 | `START'; } > "$W/r1" &
{ golden 13201 "$NEW L@13100" map '| 13201 with the map'; } > "$W/r2" &
{ selftests; golden 1201 "" 1201 '| 1201 | none'; golden 1801 "" 1801 '| 1801 | none'; golden 2101 "" 2101 '| 2101 | none'; } > "$W/r3" &
wait
cat "$W"/r?
if grep -q '^FAIL' "$W"/r? || [ "$(cat "$W"/r? | grep -c '^PASS')" != 9 ]; then echo "GATES: FAIL (logs in $W)"; exit 1; fi
echo "GATES: PASS"
