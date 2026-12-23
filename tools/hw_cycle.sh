#!/usr/bin/env bash
# hw_cycle.sh — Turok autonomous hardware cycle on the Old 3DS appliance.
#
# Modelled on MDK's mdk_3ds/tools/hw_cycle.sh (the proven loop that also runs Forsaken), per the
# runbook 20-runbooks/3ds-autonomous-hardware-profiling-loop.md. If this diverges from MDK's, MDK's
# wins — it is the one with months of hardware evidence behind it.
#
# The loop: build -> 3dslink push -> the game runs N seconds -> self-quit -> chain-load the
# netload stub -> pull boot.log. Nobody touches the console.
#
# ★ FOUR THINGS THIS DOES THAT THE FIRST VERSION DID NOT (each cost a real miss):
#   1. It REFUSES to run without Cole's hardware gate (tools/hw_guard.sh, fail-closed).
#   2. It wakes the ATM service loop with a DIRECTED `atmctl discover` BEFORE EVERY HTTP READ.
#      On this firmware the ATM thread parks on its discovery socket, so :8080 ACCEPTS a TCP
#      connection and then sends 0 bytes. A plain curl then reads nothing (or a stale body) and
#      a run that is fine looks dead. A reboot does NOT fix it; a directed discover does.
#   3. It PROVES the push with the device's own transfers.log. 3dslink's exit code is 0 even for a
#      stalled transfer, so its "success" is not evidence that bytes reached the card.
#   4. It RETRIES the push and reboots ONCE if the stub is not listening yet — the previous run's
#      chain-load relaunches the stub only after its teardown, and a refused push is expected.
#
# Completion is a POSITIVE signal: a NEW `hw_done.txt` tick fetched over HTTP (404 = absent, a
# clean discriminator), then a fresh boot.log whose md5 differs from the pre-run snapshot. A
# frozen log is STALE — data, not success. Do NOT raise the timeout on TIMEOUT; find what cannot
# happen.
#
# Usage:
#   tools/hw_cycle.sh                     # build (AUTOQUIT=90) + 1 cycle
#   tools/hw_cycle.sh --soak 10           # build + 10 cycles
#   tools/hw_cycle.sh --secs 60 --cycles 3
#   tools/hw_cycle.sh --no-build          # use the existing build_3ds_hw/turok2.3dsx
#   T2_HW_IP=192.168.4.167 tools/hw_cycle.sh --soak 10
#
# The SD card needs 3ds/turok2/baserom.us.z64, 3ds/turok2/turok2.o2r and 3ds/netload_stub.3dsx once; they are
# not pushed. Runtime settings are in 3ds/turok2/turok2.cfg (port/src/t2_config_3ds.c).
#
# Exit codes: 0 = every cycle FRESH; 1 = a cycle failed; 3 = hardware not authorised (guard).
set -uo pipefail
cd "$(dirname "$0")/.."

# ---- the hardware gate (FAILS CLOSED) --------------------------------------
# . tools/hw_guard.sh || exit 3   -- owner directive 2026-11-24: only Cole authorises hardware.
. tools/hw_guard.sh || exit 3

IP="${T2_HW_IP:-192.168.4.167}"
SECS="${T2_HW_SECS:-90}"
CYCLES=1
DO_BUILD=1
BUILD="${T2_HW_BUILD:-build_3ds_hw}"
DSX="$BUILD/turok2.3dsx"
WORK="${T2_HW_WORK:-/tmp/turok2_hw}"
LOGDIR="$WORK/logs"
HTTP_T="${T2_HW_HTTP_TIMEOUT:-180}"     # ~28 KB/s, up to 40 s to first byte
WAIT="${T2_HW_WAIT:-600}"              # completion budget, EXCLUDES the push
PUSH_TRIES="${T2_HW_PUSH_TRIES:-12}"
PUSH_GAP="${T2_HW_PUSH_GAP:-10}"
REBOOT_AFTER="${T2_HW_REBOOT_AFTER:-3}"
REBOOT_WAIT="${T2_HW_REBOOT_WAIT:-90}"
ATMCTL="/mnt/nas/Development/netload_stub/tools/atmctl.py"

while [ $# -gt 0 ]; do
  case "$1" in
    --ip)       IP="$2"; shift 2 ;;
    --secs)     SECS="$2"; shift 2 ;;
    --cycles|--soak) CYCLES="$2"; shift 2 ;;
    --no-build) DO_BUILD=0; shift ;;
    --build)    BUILD="$2"; DSX="$BUILD/turok2.3dsx"; shift 2 ;;
    -h|--help)  sed -n '2,40p' "$0"; exit 0 ;;
    *) echo "hw_cycle: unknown arg: $1" >&2; exit 2 ;;
  esac
done

hw_check_ip "$IP"

mkdir -p "$LOGDIR"
export PATH="/opt/devkitpro/devkitARM/bin:$PATH"
for t in 3dslink curl; do
  command -v "$t" >/dev/null 2>&1 || { echo "hw: missing tool: $t" >&2; exit 2; }
done

MARKER_URL="http://$IP:8080/3ds/turok2/hw_done.txt"
LOG_URL="http://$IP:8080/3ds/turok2/boot.log"

# ---- the ATM wake: before EVERY HTTP read -----------------------------------
# On this firmware the ATM loop parks on its discovery socket (socPoll(...,0) is wait-for-event),
# so :8080 accepts and then sends nothing. A DIRECTED discovery wakes it; a reboot does not.
# Best-effort and bounded — a failed wake is not a verdict, the read after it is.
wake() {
  [ "${T2_HW_WAKE:-1}" = "1" ] && [ -f "$ATMCTL" ] || return 0
  timeout 8 python3 "$ATMCTL" --ip "$IP" discover >/dev/null 2>&1 || true
}

# ---- build -----------------------------------------------------------------
# Its own build directory: T2_HW_AUTOQUIT makes the program quit by itself and must never ship.
if [ "$DO_BUILD" = 1 ]; then
  echo "hw: building the harness 3dsx (AUTOQUIT=$SECS, BUILD=$BUILD)..."
  { cmake -G Ninja -S port -B "$BUILD" -DT2_BUILD_3DS=ON -DT2_HW_AUTOQUIT="$SECS" \
      -DCMAKE_TOOLCHAIN_FILE="$PWD/port/cmake/toolchains/devkitarm-3ds.cmake" && ninja -C "$BUILD" turok2_3ds; } \
    >/tmp/turok2_hw_build.log 2>&1 || { echo "hw: BUILD FAILED (see /tmp/turok2_hw_build.log)"; exit 1; }
  # Verify the emitted code, not the source (runbook rule).
  arm-none-eabi-nm "$BUILD/turok2.elf" | grep -q ' T t2sys3dsHarnessDone$' || { echo "hw: the self-quit is not in $DSX" >&2; exit 1; }
  echo "hw: built $DSX ($(stat -c%s "$DSX") bytes)"
fi
[ -f "$DSX" ] || { echo "hw: no 3dsx at $DSX (build first)"; exit 1; }
SIZE=$(stat -c %s "$DSX")

# ---- preflight: never push into a dead listener ----------------------------
probe() { wake; [ "$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 "http://$IP:8080/luma/atm/status.txt")" != "000" ]; }
echo "hw: probing $IP:8080 ..."
if ! probe; then
  echo "hw: :8080 not answering; attempting recovery" >&2
  if ping -c 1 -W 2 "$IP" >/dev/null 2>&1; then
    [ -f "$ATMCTL" ] && python3 "$ATMCTL" --ip "$IP" cmd reboot >/dev/null 2>&1
    for i in $(seq 1 45); do probe && break; sleep 4; done
  else
    echo "hw: console ARP-dead (off or not at network init); waiting up to 300s" >&2
    for i in $(seq 1 60); do ping -c 1 -W 2 "$IP" >/dev/null 2>&1 && probe && break; sleep 5; done
  fi
  if ! probe; then echo "hw: console unavailable — not pushing" >&2; echo "VERDICT: UNREACHABLE"; exit 4; fi
  echo "hw: recovered — :8080 answers again"
fi

push_stub() {
  local attempt pushed=0 rebooted=0
  for attempt in $(seq 1 "$PUSH_TRIES"); do
    if 3dslink -a "$IP" "$DSX" >/dev/null 2>&1; then pushed=1; break; fi
    echo "hw: 3dslink refused (attempt $attempt/$PUSH_TRIES); the stub may still be relaunching" >&2
    if [ "$rebooted" = 0 ] && [ "$attempt" -ge "$REBOOT_AFTER" ]; then
      rebooted=1
      echo "hw: rebooting once so the console autoboots the stub (waiting ${REBOOT_WAIT}s)" >&2
      [ -f "$ATMCTL" ] && python3 "$ATMCTL" --ip "$IP" cmd reboot >/dev/null 2>&1
      sleep "$REBOOT_WAIT"
    fi
    [ "$attempt" -lt "$PUSH_TRIES" ] && { sleep "$PUSH_GAP"; wake; }
  done
  [ "$pushed" = 1 ]
}

verify_push() {
  local attempt last
  for attempt in 1 2 3 4 5; do
    wake
    if last=$(curl -s --fail --max-time "$HTTP_T" "http://$IP:8080/3ds/netload_stub/transfers.log" 2>/dev/null | tail -1) \
       && [ -n "$last" ]; then
      case "$last" in
        *status=ok*bytes_out=$SIZE*) return 0 ;;
      esac
    fi
    sleep 2
  done
  echo "hw: push UNVERIFIED — no status=ok line with bytes_out=$SIZE in transfers.log" >&2
  echo "    last: ${last:-<none>}" >&2
  return 1
}

printf '%-7s %-9s %-10s %s\n' CYCLE RESULT SECONDS LOG-MD5
pass=0; fail=0
prev_md5=""
for c in $(seq 1 "$CYCLES"); do
  T0=$(date +%s)
  # Snapshot the device's marker AND log BEFORE the push. A marker from an earlier
  # session must never read as this run's completion.
  wake
  snap=$(curl -s --max-time 15 "$MARKER_URL" 2>/dev/null || true)
  prev_log="$WORK/boot.prev"
  wake
  curl -s --fail --max-time "$HTTP_T" -o "$prev_log" "$LOG_URL" 2>/dev/null || : > "$prev_log"
  prev_md5=$(md5sum "$prev_log" | cut -d' ' -f1)

  if ! push_stub; then
    printf '%-7s %-9s\n' "$c" PUSH_FAIL; fail=$((fail+1)); break
  fi
  push_done=$(date +%s)
  if ! verify_push; then
    printf '%-7s %-9s\n' "$c" PUSH_FAIL; fail=$((fail+1)); break
  fi

  # ---- wait for a POSITIVE completion signal -------------------------------
  # A NEW hw_done.txt tick, not a settled md5: the log is unchanged between the
  # push and the game's first line, so two equal pulls mean "not started", not
  # "finished". The marker is the game's own statement that the run ended.
  closed=""
  while [ $(( $(date +%s) - push_done )) -lt "$WAIT" ]; do
    wake
    code=$(curl -s -o "$WORK/hw_done.c$c.txt" --max-time 20 -w '%{http_code}' "$MARKER_URL" 2>/dev/null || echo 000)
    if [ "$code" = "200" ] && [ "$(cat "$WORK/hw_done.c$c.txt" 2>/dev/null)" != "$snap" ]; then closed=1; break; fi
    sleep 3
  done
  elapsed=$(( $(date +%s) - T0 ))
  if [ -z "$closed" ]; then
    printf '%-7s %-9s %-10s %s\n' "$c" TIMEOUT "$elapsed" "-"
    echo "hw: no NEW done-marker within ${WAIT}s — do NOT raise the timeout; find what cannot happen (runbook)." >&2
    # Keep the last readable log: it is the only evidence of where it stopped.
    wake; curl -s --fail --max-time "$HTTP_T" -o "$LOGDIR/boot_cycle$c.timeout.log" "$LOG_URL" 2>/dev/null || true
    [ -s "$LOGDIR/boot_cycle$c.timeout.log" ] && { echo "hw: kept $LOGDIR/boot_cycle$c.timeout.log:" >&2; tail -5 "$LOGDIR/boot_cycle$c.timeout.log" >&2; }
    fail=$((fail+1)); break
  fi

  sleep 3
  out="$LOGDIR/boot_cycle$c.log"
  rm -f "$out"
  wake
  if ! curl -s --fail --max-time "$HTTP_T" -o "$out" "$LOG_URL" 2>/dev/null \
     || [ ! -s "$out" ] || [ "$(head -c 20 "$out")" = "file not found" ] \
     || ! grep -q 'T2 3DS: main entered' "$out"; then
    printf '%-7s %-9s %-10s %s\n' "$c" NO_LOG "$elapsed" "-"; fail=$((fail+1)); break
  fi
  md5=$(md5sum "$out" | cut -d' ' -f1)
  if [ -n "$prev_md5" ] && [ "$md5" = "$prev_md5" ]; then
    printf '%-7s %-9s %-10s %s\n' "$c" STALE "$elapsed" "$md5"
    echo "hw: boot.log unchanged — the run wrote nothing (a stale log is not data)" >&2
    fail=$((fail+1)); break
  fi
  prev_md5="$md5"
  printf '%-7s %-9s %-10s %s\n' "$c" FRESH "$elapsed" "$md5"
  grep -E '\[census\]|exiting after' "$out" | tail -3 | sed 's/^/    /' || true
  pass=$((pass+1))
done

echo "hw: $pass fresh, $fail failed (of $CYCLES requested); logs in $LOGDIR"
if [ "$fail" -eq 0 ]; then echo "VERDICT: SOAK_OK"; exit 0; else echo "VERDICT: SOAK_FAIL"; exit 1; fi
