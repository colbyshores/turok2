#!/usr/bin/env bash
# check_no_gbi.sh [binary]: the game and the renderer build no display lists, and no interpreter is linked.
# Comments may name the N64 commands a draw came from; code may not use them. Exit 1 on any hit.
set -u
cd "$(dirname "$0")/.." || exit 2
rc=0
hits="$(find src/us include port \( -path port/gen -o -path port/gen-arm -o -path port/third_party \) -prune -o \
             -type f \( -name '*.c' -o -name '*.h' -o -name '*.cpp' -o -name '*.inc' \) -print0 |
  xargs -0 perl -0777 -ne '
    s{/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"}{my $c = $&; $c =~ /^"(gfx|gbi_t2)\.h"/ ? $c : ($c =~ s/[^\n]//gr)}gse;
    my $n = 0;
    for (split /\n/) { $n++;
      print "$ARGV:$n:$_\n" if /\bGfx\b|\bgDList\b|\bgs?(SP|DP)[A-Z]\w*\s*\(|\bGFX_(W|CMD|SIZE)\b|"(gfx|gbi_t2)\.h"/ }')"
[ -n "$hits" ] && { printf '%s\n' "$hits"; rc=1; }
if [ $# -ge 1 ]; then
  syms="$(nm -C "$1" | grep -E 'Fast::(Interpreter|GfxDebugger|Fast3d|GfxRenderingAPI|GfxWindowBackend|GfxExecStack|gfx_)|GfxSetFast3dWindow|gT2TestDL')"
  [ -n "$syms" ] && { printf '%s\n' "$syms" | sed "s|^|$1: |"; rc=1; }
fi
[ $rc -eq 0 ] && echo "check_no_gbi: clean"
exit $rc
