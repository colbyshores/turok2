#!/usr/bin/env bash
# tools/hw_atm.sh — READ-ONLY appliance queries, through the hardware guard.
#
# WHY THIS EXISTS: hw_guard.sh forbids an agent from running atmctl by hand, but diagnosing a soak
# needs more than the log file (why a screenshot was refused, what the appliance actually saw). Rather
# than let each script re-implement a wake-and-read, this exposes ONLY the verbs that cannot change the
# console's state. Anything that deploys, launches, deletes, reboots or flashes stays in hw_cycle.sh or
# stays a human action.
#
#   tools/hw_atm.sh status        # appliance/console status
#   tools/hw_atm.sh journal       # appliance journal (why a screenshot was refused, etc.)
#   tools/hw_atm.sh artifacts     # what artifact sets the appliance holds
#   tools/hw_atm.sh discover      # wake the ATM service loop (harmless, idempotent)
#   tools/hw_atm.sh retrieve DIR  # download + ack pending artifacts into DIR
set -euo pipefail
cd "$(dirname "$0")/.."
source "$(dirname "$0")/hw_guard.sh"

IP="192.168.4.167"
ATMCTL="/mnt/nas/Development/netload_stub/tools/atmctl.py"

# Whitelist is the whole security property of this script — keep it read-only.
case "${1:-}" in
  status|journal|artifacts|discover) verb="${1}" ;;
  retrieve) verb="retrieve" ;;
  *) echo "hw_atm: allowed verbs: status|journal|artifacts|discover|retrieve DIR" >&2; exit 2 ;;
esac

hw_check_ip "$IP"
[ -f "$ATMCTL" ] || { echo "hw_atm: no atmctl at $ATMCTL" >&2; exit 2; }

# The ATM loop parks on its discovery socket and will accept-then-stall; a directed discovery wakes it.
timeout 8 python3 "$ATMCTL" --ip "$IP" discover >/dev/null 2>&1 || true

if [ "$verb" = "retrieve" ]; then
  mkdir -p "${2:?hw_atm: retrieve needs an output dir}"
  exec timeout 180 python3 "$ATMCTL" --ip "$IP" --timeout 90 retrieve "${2}"
fi
exec timeout 120 python3 "$ATMCTL" --ip "$IP" --timeout 60 "$verb"
