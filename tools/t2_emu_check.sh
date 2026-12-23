#!/usr/bin/env bash
# t2_emu_check.sh — boot the Turok 2 3DS target in Mandarine OFFSCREEN and print a verdict
# (todo-25c). Port of ../turok/tools/ralph_emu_check.sh (itself a port of perfect_dark's
# tools/emurun.sh); the hard-won Mandarine gotchas are carried over unchanged:
#   * NEVER launch on the user's :1 (or a co-tenant's display). We start our OWN Xvfb on a free
#     high display number and only ever touch processes/mounts on THAT display.
#   * Private XDG_CONFIG_HOME and XDG_DATA_HOME (under ~/.local/share/emurun-t2 or --data) so we never edit the shared
#     ~/.config/mandarine-emu/qt-config.ini a co-tenant uses. Audio forced off every launch.
#   * Software GL (llvmpipe) so we never contend for the user's GPU. SDL audio dummy.
#   * boot.log is APPEND-mode in the guest: delete it and PROVE it is gone before launching, or a
#     failed launch reads the PREVIOUS run's log as if it were fresh.
#   * The AppImage forks an AppRun.wrapped child; teardown kills our own process group and reclaims
#     only DEAD /tmp/.mount_mandar* endpoints (never one a live process executes from).
#   * Poll with short sleeps; a bare long sleep is blocked by the agent harness.
#   * Mandarine r1.2.1 is the KNOWN GOOD build (vault mandarine-emulator-location-and-version-
#     pinning.md); r1.3.0 segfaults. Do not point MANDARINE= at the 2026-04 build for acceptance.
#
# BOOT_OK semantics (plan §6, measured on T1's log): the guest boot.log contains NO literal
# "BOOT_OK" — BOOT_OK is THIS script's verdict label for finding the guest's marker line. T2's
# marker (port/src/t2_main3ds.c) is "A: T2 3DS game loop live (first gfx task received)".
#
# Verdict (printed on the last line, exit code in parens):
#   BOOT_OK   (0)  marker found -> game loop live (first gfx task staged+received)
#   CRASH     (6)  mandarine_log.txt shows an unmapped access / unhandled exception at a PC
#   HANG      (5)  booted partway then stalled; last boot.log line is where it stopped
#   NO_LOG    (4)  emulator produced no boot.log (launch failed / wedged)
#   CAPTURE_FAIL (7) --capture-out requested but the guest never wrote frame_capture.ppm
#   LAUNCH_FAIL (2) could not start Xvfb or the emulator
#
# Usage:
#   tools/t2_emu_check.sh                          # boot build_3ds/turok2.3dsx, default 90s
#   tools/t2_emu_check.sh --secs 120 --capture-out /tmp/t2_frame.ppm
#   tools/t2_emu_check.sh --dsx /path/to/x.3dsx --display 61 --capture-frame 300
set -u

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DSX="${T2_3DSX:-/tmp/phase9_impl/build_3ds/turok2.3dsx}"
ROM="${T2_ROM:-$REPO/baserom.us.z64}"
ARCHIVE="${T2_ARCHIVE:-/tmp/t2out/turok2.o2r}"     # tools/assets/mkarchive.py
APPIMAGE="${MANDARINE:-/mnt/nas/Development/mandarine.AppImage}"
# Private data home: its own sdmc and its own mandarine_log.txt. The shared log is rewritten by every
# Mandarine on this machine, so a co-tenant's crash line could become our verdict. Parallel runs need
# their own --data (and get their own lock with it).
SHARED_DATA="${XDG_DATA_HOME:-$HOME/.local/share}/mandarine-emu"
DATAHOME="${EMURUN_DATA:-$HOME/.local/share/emurun-t2}"
SECS=90
SHOT=""
CFG_LINES=""
MORE=""
CAPTURE_OUT=""
CAPTURE_FRAME=300
DISPLAY_NUM=""
STALL=15
NEW3DS=true
MARKER="game loop live"

while [ $# -gt 0 ]; do
  case "$1" in
    --secs) SECS="$2"; shift 2 ;;
    --shot) SHOT="$2"; shift 2 ;;
    --capture-out) CAPTURE_OUT="$2"; shift 2 ;;
    --capture-frame) CAPTURE_FRAME="$2"; shift 2 ;;
    --dsx) DSX="$2"; shift 2 ;;
    --rom) ROM="$2"; shift 2 ;;
    --display) DISPLAY_NUM="$2"; shift 2 ;;
    --capture-more) MORE="$MORE $2"; CFG_LINES="${CFG_LINES}capture_more $2"$'\n'; shift 2 ;;   # with --capture-out, ascending
    --cfg) CFG_LINES="$CFG_LINES$2"$'\n'; shift 2 ;;   # one turok2.cfg line, repeatable: --cfg "skip_pak 1"
    --data) DATAHOME="$2"; shift 2 ;;
    --stall) STALL="$2"; shift 2 ;;       # HANG after this many seconds without new boot.log output
    --old3ds) NEW3DS=false; shift ;;      # the emulated console is an Old 3DS (its application memory: 64 MB)
    -h|--help) sed -n '2,33p' "$0"; exit 0 ;;
    *) echo "unknown arg: $1" >&2; exit 2 ;;
  esac
done

die() { echo "emu: $1" >&2; echo "VERDICT: $2"; exit "${3:-2}"; }

mkdir -p "$DATAHOME/mandarine-emu" || die "cannot create $DATAHOME" "LAUNCH_FAIL" 2
SD="$DATAHOME/mandarine-emu/sdmc/3ds/turok2"
CFGHOME="${EMURUN_CFG:-$DATAHOME/config}"
LOCK="${EMURUN_LOCK:-$DATAHOME/.lock}"
for d in sysdata nand; do     # keys and system files, copied once
  [ -d "$SHARED_DATA/$d" ] && [ ! -d "$DATAHOME/mandarine-emu/$d" ] && cp -r "$SHARED_DATA/$d" "$DATAHOME/mandarine-emu/$d"
done
exec 9>"$LOCK"
flock -w 300 9 || die "another t2 emu run holds $LOCK" "LAUNCH_FAIL" 2

# A free display number. An existing socket is skipped whoever owns it; the only one reclaimed is a
# dead server's: its lock file names a pid that no longer exists.
free_display() {
  local n p
  for n in $(seq 340 400); do
    if [ -e "/tmp/.X11-unix/X$n" ] || [ -e "/tmp/.X$n-lock" ]; then
      p="$(tr -dc 0-9 < "/tmp/.X$n-lock" 2>/dev/null)"
      { [ -n "$p" ] && [ ! -e "/proc/$p" ]; } || continue
      rm -f "/tmp/.X11-unix/X$n" "/tmp/.X$n-lock"
    fi
    echo "$n"; return 0
  done
  return 1
}
# Starts our own Xvfb on $DISPLAY_NUM, or on a free number. Picking the number and starting the server
# is one step under a lock: two parallel runs (--data) would otherwise pick the same one.
start_display() {
  exec 8>/tmp/t2_emu_display.lock
  flock -w 30 8 || die "another run is stuck starting its display" "LAUNCH_FAIL" 2
  [ -n "$DISPLAY_NUM" ] || DISPLAY_NUM="$(free_display)" || die "no free Xvfb display" "LAUNCH_FAIL" 2
  [ -e "/tmp/.X11-unix/X$DISPLAY_NUM" ] && die "display :$DISPLAY_NUM already in use" "LAUNCH_FAIL" 2
  nohup Xvfb ":$DISPLAY_NUM" -screen 0 1280x960x24 -nolisten tcp >"$DATAHOME/xvfb.log" 2>&1 8>&- 9>&- &
  XVFB_PID=$!
  local _
  for _ in $(seq 1 50); do
    DISPLAY=":$DISPLAY_NUM" xdpyinfo >/dev/null 2>&1 && { exec 8>&-; return 0; }
    sleep 0.2
  done
  tail -3 "$DATAHOME/xvfb.log" >&2
  die "Xvfb :$DISPLAY_NUM did not come up" "LAUNCH_FAIL" 2
}

[ -f "$DSX" ]  || die "no 3dsx at $DSX" "LAUNCH_FAIL" 2
[ -f "$ROM" ]  || die "no ROM at $ROM (set T2_ROM=)" "LAUNCH_FAIL" 2
[ -f "$ARCHIVE" ] || die "no game archive at $ARCHIVE (set T2_ARCHIVE=)" "LAUNCH_FAIL" 2
[ -f "$APPIMAGE" ] || die "no Mandarine at $APPIMAGE (set MANDARINE=)" "LAUNCH_FAIL" 2

# ---- stage the 3dsx + ROM + cfg into the guest sdmc (T2's OWN dir; T1's 3ds/turok is untouched)
mkdir -p "$SD" || die "cannot create $SD" "LAUNCH_FAIL" 2
cp -f "$DSX" "$SD/turok2.3dsx" || die "cannot stage 3dsx to $SD" "LAUNCH_FAIL" 2
for f in "$ROM:baserom.us.z64" "$ARCHIVE:turok2.o2r"; do
  cmp -s "${f%:*}" "$SD/${f##*:}" || cp -f "${f%:*}" "$SD/${f##*:}" || die "cannot stage ${f%:*} to $SD" "LAUNCH_FAIL" 2
done
# The guest cfg: capture at the requested frame (the frame-locked PPM trigger, plan G5 — NOT the
# CMDDUMP capture_frame knob). debug stays at its built-in default 1; arena default 8 MB.
printf '# t2_emu_check.sh staged cfg\ncapture %s\n%s' "$CAPTURE_FRAME" "$CFG_LINES" > "$SD/turok2.cfg" || die "cannot write cfg" "LAUNCH_FAIL" 2

# ---- fresh boot.log (append-mode trap) ----------------------------------------------------------
rm -f "$SD/boot.log" "$SD/stderr.log"
[ -f "$SD/boot.log" ] && die "could not remove boot.log (stale log)" "NO_LOG" 3
if [ -n "$CAPTURE_OUT" ]; then
  rm -f "$SD"/frame_capture.*.ppm "$SD"/frame_capture.*.ppm.tmp "$SD/frame_capture.ppm" "$SD/frame_capture.ppm.tmp" \
        "$SD/frame_capture_bottom.ppm" "$SD/frame_capture_bottom.ppm.tmp"
  { [ -e "$SD/frame_capture.ppm" ] || [ -e "$SD/frame_capture.ppm.tmp" ]; } && \
    die "could not remove stale frame_capture.ppm(.tmp)" "CAPTURE_FAIL" 7
fi
ML="$DATAHOME/mandarine-emu/log/mandarine_log.txt"
rm -f "$ML"      # ours alone: whatever it holds after the run is this run's
ML_BEFORE=0

# ---- private config (seed once, force audio off every launch) ---------------------------------
mkdir -p "$CFGHOME/mandarine-emu"
[ -f "$CFGHOME/mandarine-emu/qt-config.ini" ] || \
  cp "$HOME/.config/mandarine-emu/qt-config.ini" "$CFGHOME/mandarine-emu/qt-config.ini" 2>/dev/null || true
_cfg="$CFGHOME/mandarine-emu/qt-config.ini"
set_cfg() {
  if grep -q "^$1=" "$_cfg" 2>/dev/null; then sed -i "s|^$1=.*|$1=$2|" "$_cfg"; else printf '%s=%s\n' "$1" "$2" >>"$_cfg"; fi
  grep -q "^$1\\\\default=" "$_cfg" 2>/dev/null && sed -i "s|^$1\\\\default=.*|$1\\\\default=false|" "$_cfg"
}
set_cfg volume 0; set_cfg output_engine null; set_cfg output_type 0; set_cfg enable_realtime_audio false
set_cfg is_new_3ds "$NEW3DS"
set_cfg factor_3d 0      # the 3-D slider: the user's own config may have it up, and captures then show the left eye's parallax

# ---- isolated offscreen display (OURS — never reuse an existing one) ----------------------------
# ---- teardown: our process group + dead mounts only ---------------------------------------------
# setsid makes the emulator the leader of its own session: everything it forks (AppRun.wrapped) is in it.
own_pids() { [ -n "${EMUPID:-}" ] && { echo "$EMUPID"; ps -o pid= -s "$EMUPID" 2>/dev/null; }; }
cleanup() {
  local p m
  for p in $(own_pids); do kill -9 "$p" 2>/dev/null || true; done
  if [ -n "${XVFB_PID:-}" ]; then
    kill "$XVFB_PID" 2>/dev/null || true      # TERM: it removes its own socket and lock
    wait "$XVFB_PID" 2>/dev/null || true
  fi
  sleep 1
  for m in $(awk '$2 ~ /mount_mandar/ {print $2}' /proc/mounts 2>/dev/null); do
    local used=0 q
    for q in $(pgrep -f 'mandarine\.AppImage|AppRun\.wrapped' 2>/dev/null); do
      case "$(readlink "/proc/$q/exe" 2>/dev/null || true)" in "$m"/*) used=1; break ;; esac
    done
    [ "$used" -eq 1 ] && continue
    timeout 3 stat "$m" >/dev/null 2>&1 && continue
    fusermount -uz "$m" 2>/dev/null || true; rmdir "$m" 2>/dev/null || true
  done
}
trap cleanup EXIT
start_display

foreign="$(pgrep -fc 'mandarine\.AppImage|AppRun\.wrapped' 2>/dev/null)"; foreign="${foreign:-0}"
echo "emu: display :$DISPLAY_NUM  co-tenant mandarine procs on other displays: $(( foreign > 0 ? foreign : 0 ))"

# ---- launch -------------------------------------------------------------------------------------
attempt=1
max_attempts=2
while : ; do
  : > "$DATAHOME/run.log"
  DISPLAY=":$DISPLAY_NUM" XDG_CONFIG_HOME="$CFGHOME" XDG_DATA_HOME="$DATAHOME" LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe \
    SDL_AUDIODRIVER=dummy ALSA_CARD=null AUDIODEV=null \
    setsid nohup "$APPIMAGE" "$SD/turok2.3dsx" >"$DATAHOME/run.log" 2>&1 8>&- 9>&- &
  EMUPID=$!

  READY=0; LAST_SIZE=0; QUIET=0
  for _ in $(seq 1 "$SECS"); do
    if [ -f "$SD/boot.log" ] && grep -q "$MARKER" "$SD/boot.log" 2>/dev/null; then READY=1; break; fi
    kill -0 "$EMUPID" 2>/dev/null || break
    SIZE="$(stat -c%s "$SD/boot.log" 2>/dev/null || echo 0)"
    if [ "$SIZE" -gt 0 ] && [ "$SIZE" -eq "$LAST_SIZE" ]; then QUIET=$((QUIET+1)); else QUIET=0; fi
    LAST_SIZE="$SIZE"
    [ "$QUIET" -ge "$STALL" ] && { echo "emu: boot.log silent for ${STALL}s"; break; }
    sleep 1
  done
  [ "$READY" -eq 1 ] && sleep 3

  if [ "$READY" -eq 0 ] && [ ! -f "$SD/boot.log" ] && [ "$attempt" -lt "$max_attempts" ]; then
    echo "emu: launch produced no boot.log (window/display class) — retrying on a different display" >&2
    tail -2 "$DATAHOME/run.log" >&2 || true
    cleanup
    attempt=$((attempt+1))
    DISPLAY_NUM=""; start_display
    rm -f "$SD/boot.log"
    continue
  fi
  break
done

# ---- frame-locked guest capture: wait for the file ----------------------------------------------
capfile() {
  local n
  for n in $MORE; do [ -s "$SD/frame_capture.$n.ppm" ] || return 1; done
  if [ -s "$SD/frame_capture.ppm" ]; then printf '%s' "$SD/frame_capture.ppm"; return 0; fi
  return 1
}
CAP_OK=1
if [ -n "$CAPTURE_OUT" ] && [ "$READY" -eq 1 ]; then
  for _ in $(seq 1 "$SECS"); do
    capfile >/dev/null && break
    kill -0 "$EMUPID" 2>/dev/null || break
    sleep 1
  done
  for n in $MORE; do
    [ -s "$SD/frame_capture.$n.ppm" ] && cp -f "$SD/frame_capture.$n.ppm" "${CAPTURE_OUT%.ppm}.$n.ppm"
  done
  if CAPF="$(capfile)"; then
    cp -f "$CAPF" "$CAPTURE_OUT" && echo "emu: frame-locked capture -> $CAPTURE_OUT" || CAP_OK=0
    if [ -s "$SD/frame_capture_bottom.ppm" ]; then
      cp -f "$SD/frame_capture_bottom.ppm" "${CAPTURE_OUT%.ppm}_bottom.ppm" && \
        echo "emu: bottom capture -> ${CAPTURE_OUT%.ppm}_bottom.ppm (stride NOT_TESTED)"
    fi
  else
    CAP_OK=0
  fi
fi

# ---- optional screenshot (top screen = left half of the dual-screen window) ---------------------
if [ -n "$SHOT" ]; then
  if DISPLAY=":$DISPLAY_NUM" import -window root "$SHOT" 2>/dev/null; then
    echo "emu: screenshot -> $SHOT"
  elif DISPLAY=":$DISPLAY_NUM" xwd -root -silent 2>/dev/null | convert xwd:- "$SHOT" 2>/dev/null; then
    echo "emu: screenshot -> $SHOT (xwd)"
  else
    echo "emu: screenshot failed (no import/convert)" >&2
  fi
fi

# ---- verdict ------------------------------------------------------------------------------------
LOG="$SD/boot.log"
if [ ! -f "$LOG" ]; then
  echo "emu: no boot.log produced"; echo "VERDICT: NO_LOG"; exit 4
fi
LAST="$(grep -v '^[[:space:]]*$' "$LOG" | tail -1)"
echo "emu: boot.log last line: $LAST"
[ "$READY" -eq 1 ] || { echo "emu: stderr.log tail:"; tail -12 "$SD/stderr.log" 2>/dev/null; }
if [ -f "$ML" ] && [ "$(wc -l < "$ML" 2>/dev/null || echo 0)" -gt "$ML_BEFORE" ]; then
  CRASH="$(tail -n +"$((ML_BEFORE+1))" "$ML" 2>/dev/null | grep -iE 'unmapped (Read|Write)|Unhandled|segmentation|abort|assert' | tail -1)"
  [ -n "$CRASH" ] && { echo "emu: crash: $CRASH"; echo "VERDICT: CRASH"; exit 6; }
fi
if [ "$READY" -eq 1 ]; then
  if [ -n "$CAPTURE_OUT" ] && [ "$CAP_OK" -ne 1 ]; then
    echo "emu: reached game loop but no frame-locked capture appeared" >&2
    echo "VERDICT: CAPTURE_FAIL"; exit 7
  fi
  echo "emu: reached game loop"; echo "VERDICT: BOOT_OK"; exit 0
fi
kill -0 "$EMUPID" 2>/dev/null || { echo "emu: emulator exited before boot"; echo "VERDICT: NO_LOG"; exit 4; }
echo "emu: did not reach game loop (limit ${SECS}s, stall ${STALL}s)"; echo "VERDICT: HANG"; exit 5
