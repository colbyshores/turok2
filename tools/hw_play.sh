#!/usr/bin/env bash
# tools/hw_play.sh - push a PLAY build to the Old 3DS appliance and leave it running (no harness, no wait).
#
#   tools/hw_play.sh path/to/turok2.3dsx
#
# The appliance is the agent's own instrument (owner, 2026-12-17: "this is an appliance for YOUR use ... work
# autonomously"): never ask the owner to quit a game, press START or confirm a reboot.
#
# WHY A SCRIPT: a play build pushed by 3dslink keeps running, so the netload stub is no longer listening and the
# NEXT push is refused. Recovery is built in here: after REBOOT_AFTER refused pushes it reboots the console
# (atmctl cmd reboot -> config_autoboot netload brings the stub back, ~90 s) and keeps pushing. A transfers.log
# line "status=ok" proves the BYTES arrived, not that the game started: it says nothing about the launch.
# The pushed file is always sent under the name turok2.3dsx (the stub's expected name).
set -uo pipefail
cd "$(dirname "$0")/.."
. tools/hw_guard.sh || exit 3            # FAILS CLOSED: needs run-data/HARDWARE_ALLOWED (only the owner creates it)
IP="${T2_HW_IP:-192.168.4.167}"; hw_check_ip "$IP"
SRC="${1:?usage: hw_play.sh path/to/turok2.3dsx}"; [ -f "$SRC" ] || { echo "hw_play: no such file $SRC" >&2; exit 1; }
ATMCTL=/mnt/nas/Development/netload_stub/tools/atmctl.py
TRIES="${T2_HW_PUSH_TRIES:-20}"; REBOOT_AFTER="${T2_HW_REBOOT_AFTER:-3}"; REBOOT_WAIT="${T2_HW_REBOOT_WAIT:-100}"
STAGE=$(mktemp -d); trap 'rm -rf "$STAGE"' EXIT
cp "$SRC" "$STAGE/turok2.3dsx"; SIZE=$(stat -c %s "$STAGE/turok2.3dsx")
wake()  { timeout 8 python3 "$ATMCTL" --ip "$IP" discover >/dev/null 2>&1 || true; }   # directed discover before HTTP reads
probe() { wake; [ "$(curl -s -o /dev/null -w '%{http_code}' --max-time 20 "http://$IP:8080/luma/atm/status.txt")" != 000 ]; }

probe || { echo "hw_play: :8080 silent - rebooting"; python3 "$ATMCTL" --ip "$IP" cmd reboot >/dev/null 2>&1; sleep "$REBOOT_WAIT"; probe || { echo "VERDICT: UNREACHABLE"; exit 4; }; }
rebooted=0; pushed=0
for a in $(seq 1 "$TRIES"); do
  if 3dslink -a "$IP" "$STAGE/turok2.3dsx" >/dev/null 2>&1; then pushed=1; break; fi
  echo "hw_play: 3dslink refused ($a/$TRIES) - the stub is not listening (a game is running)"
  if [ "$rebooted" = 0 ] && [ "$a" -ge "$REBOOT_AFTER" ]; then
    rebooted=1; echo "hw_play: rebooting the appliance; autoboot returns it to the stub (~${REBOOT_WAIT}s)"
    python3 "$ATMCTL" --ip "$IP" cmd reboot >/dev/null 2>&1; sleep "$REBOOT_WAIT"
  else sleep 10; fi
  wake
done
[ "$pushed" = 1 ] || { echo "VERDICT: PUSH_FAIL"; exit 1; }
for a in 1 2 3 4 5; do
  wake; last=$(curl -s --fail --max-time 120 "http://$IP:8080/3ds/netload_stub/transfers.log" | tail -1)
  case "$last" in *status=ok*bytes_out=$SIZE*) echo "VERDICT: PUSHED  $last"; exit 0 ;; esac; sleep 2
done
echo "VERDICT: PUSH_UNVERIFIED  last=${last:-<none>}"; exit 1
