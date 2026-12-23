#!/usr/bin/env bash
# check_no_switches.sh: the renderer reads no environment variable that is not listed here. The list holds read-only
# instruments (logs, censuses, captures, selftests) and window or test-harness settings: no switch that changes what is
# drawn (docs/migration-switches.md). It covers the game source and the renderer; the debug aids in the rest of
# port/game steer the player and the log. It cannot see #ifdef switches, environ, a helper in port/game that reads the
# variable, or a listed name put to another use: review those. Exit 1 on an unknown name, or on a listed one that is gone.
set -u
cd "$(dirname "$0")/.." || exit 2
allowed='
T2_CCMENSUS T2_DEC_CENSUS T2_GEO_FORCE_RELOAD T2_RMCENSUS
TUROK_CAPONCE_CHECK TUROK_CLIPCENSUS TUROK_DRAWSTATS TUROK_MEMW TUROK_NATIVE_DYNFRAME TUROK_NATIVE_DYNLOG
TUROK_NATIVE_MESHLOG TUROK_NATIVE_MESHLOG_FRAME TUROK_NATIVE_WATCH TUROK_NATIVE_WATCH_ALL TUROK_NATIVE_WATCH_FRAME
TUROK_NATIVE_WATCH_SIZE TUROK_P1VERIFY TUROK_SELFTEST TUROK_STAGEHASH TUROK_STATETRACE TUROK_STATETRACE_MAXLINES
TUROK_TEX_CENSUS
T2_DEBUG_GL T2_NO_SWAP T2_START_WARP T2_TELEPORT T2_WINDOW_X T2_WINDOW_Y TUROK_CAPTURE_DEPTH '
# gfx_sdl2.cpp and gfx_egl.cpp are the imported originals; no target compiles them.
found="$(find src/us include port/game/t2native_render.c port/game/t2tex.c port/include port/src port/fast3d port/native -type f \
             \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.inc' \) ! -name gfx_sdl2.cpp ! -name gfx_egl.cpp -print0 |
  xargs -0 perl -0777 -ne 's{("(?:\\.|[^"\\\n])*")|/\*.*?\*/|//[^\n]*}{$1 // ""}gse;
    print "$1\n" while /\bgetenv\s*\(\s*"([^"]*)"/g;
    print "DYNAMIC:$ARGV\n" while /\bgetenv\s*\(\s*(?!")(?!s_names\[)/g;
    print "SPELLING:$ARGV\n" while /\w+getenv\w*|\bgetenv\w+|\bgetenv\b(?!\s*\(\s*(?:"|s_names\[))/gi;
    if ($ARGV =~ /turok_env\.c$/) { print "$1\n" while /=\s*"(\w+)"/g }' | sort -u)"
rc=0
for n in $found; do grep -qw -- "$n" <<<"$allowed" || { echo "check_no_switches: $n is read but not listed"; rc=1; }; done
for n in $allowed; do grep -qx -- "$n" <<<"$found" || { echo "check_no_switches: $n is listed but not read"; rc=1; }; done
[ $rc -eq 0 ] && echo "check_no_switches: clean ($(wc -w <<<"$allowed") names)"
exit $rc
