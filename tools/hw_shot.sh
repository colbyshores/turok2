#!/usr/bin/env bash
# tools/hw_shot.sh — one-shot screenshot from the Old 3DS appliance, through the hardware guard.
#
# WHY THIS EXISTS: the appliance already exposes `atmctl screenshot`, but tools/hw_guard.sh forbids
# an agent from running atmctl by hand ("...or run 3dslink / atmctl by hand instead"). Every path
# that can reach the console must source the guard, so the screenshot leg needs its own wrapper the
# same way hw_cycle.sh has one. This is the READ half of the loop: it captures what the console is
# showing right now, without pushing anything.
#
#   tools/hw_shot.sh                      # -> run-data/shots/<utc>/
#   tools/hw_shot.sh --out DIR            # explicit output dir
#   tools/hw_shot.sh --label w0           # label stamped on the shot set
#
# Judge a shot by its BODY, never by exit status alone: the ATM server answers missing files with
# 200/"file not found" (see AGENTS.md traps), so an empty/short file is an ABSENCE, not a capture.
set -euo pipefail
cd "$(dirname "$0")/.."
source "$(dirname "$0")/hw_guard.sh"

IP="192.168.4.167"
OUT="run-data/shots/$(date -u +%Y%m%dT%H%M%SZ)"
LABEL="turok2"
TIMEOUT=90

while [ $# -gt 0 ]; do
  case "$1" in
    --ip)      IP="$2"; shift 2 ;;
    --out)     OUT="$2"; shift 2 ;;
    --label)   LABEL="$2"; shift 2 ;;
    --timeout) TIMEOUT="$2"; shift 2 ;;
    -h|--help) sed -n '2,17p' "$0"; exit 0 ;;
    *) echo "hw_shot: unknown arg: $1" >&2; exit 2 ;;
  esac
done

hw_check_ip "$IP"

ATMCTL="/mnt/nas/Development/netload_stub/tools/atmctl.py"
[ -f "$ATMCTL" ] || { echo "hw_shot: no atmctl at $ATMCTL" >&2; exit 2; }
mkdir -p "$OUT"

# The ATM service loop parks on its discovery socket, so :8080 can accept and then send nothing.
# A DIRECTED discovery wakes it. Best-effort: the read after it is the verdict, not this.
timeout 8 python3 "$ATMCTL" --ip "$IP" discover >/dev/null 2>&1 || true

echo "hw_shot: screenshot from $IP (label=$LABEL, timeout=${TIMEOUT}s) -> $OUT"
timeout "$((TIMEOUT + 60))" python3 "$ATMCTL" --ip "$IP" --timeout "$TIMEOUT" screenshot --label "$LABEL" --retrieve-to "$OUT"

# Judge by body: report what actually landed and its size, and fail if nothing real did.
found=0
while IFS= read -r f; do
  sz=$(stat -c%s "$f" 2>/dev/null || echo 0)
  echo "hw_shot:   $(basename "$f")  ${sz} bytes"
  [ "$sz" -gt 512 ] && found=$((found + 1))
done < <(find "$OUT" -maxdepth 1 -type f | sort)

if [ "$found" -eq 0 ]; then
  echo "hw_shot: NO SHOT (nothing over 512 bytes landed) — treat as absence, not a capture" >&2
  exit 1
fi
echo "hw_shot: $found image(s) in $OUT"
