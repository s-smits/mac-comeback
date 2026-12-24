#!/bin/bash
# Builds everything here and puts it on the Macs of ~/.config/mac-comeback/hosts. Repeat it after every change.
#
#   install.sh [mac...]             all Macs, or only these, and the job on this Mac that looks after them
#   install.sh remove [mac...]      take it off again
#
#   MINUTES=10                      hung minutes in a row before a restart
#   KEEP="python train.py"          never restart a Mac while `python` runs with `train.py` in its arguments
set -eu
cd "$(dirname "$0")"
config=$HOME/.config/mac-comeback/hosts agent=$HOME/Library/LaunchAgents/mac-comeback.look.plist
all=$(sed 's/#.*//' "$config" | awk 'NF == 1 { print $1 }')
KEEP=${KEEP:-} remove=""
[ "${1:-}" != remove ] || { remove=yes; shift; }

on_the_mac() { # mac argument...: these files in a folder of their own there, and on-the-mac.sh as root
  local mac=$1
  shift
  tar -cf - -C build hang-guard near -C ../src password-works.py tailscale-up.sh on-the-mac.sh |
    ssh -o BatchMode=yes -o ConnectTimeout=15 "$mac" 'd=$(mktemp -d) && tar -xf - -C "$d" && {
      sudo -n /bin/bash "$d/on-the-mac.sh" '"$(printf '%q ' "$@")"'; code=$?; sudo -n rm -f "$d"/*; rmdir "$d"; exit $code; }'
}

make -s
for mac in ${*:-$all}; do
  echo "$mac:"
  if [ -n "$remove" ]; then
    on_the_mac "$mac" remove || echo "  not removed" >&2
  else
    program=${KEEP%% *} text=${KEEP#* }
    on_the_mac "$mac" "$mac" "${MINUTES:-10}" ${KEEP:+"$program" "$text"} || echo "  not installed" >&2
  fi
done

[ $# = 0 ] || exit 0
launchctl bootout "gui/$(id -u)/mac-comeback.look" 2>/dev/null || true
rm -f "$agent"
[ -z "$remove" ] || exit 0
# Not a Background job: macOS holds those back when this Mac is busy, which made one unlock take two minutes.
/usr/libexec/PlistBuddy -c "Add :Label string mac-comeback.look" -c "Add :RunAtLoad bool true" -c "Add :StartInterval integer 20" \
  -c "Add :ProcessType string Interactive" -c "Add :ProgramArguments array" -c "Add :ProgramArguments:0 string $PWD/comeback.sh" \
  "$agent" >/dev/null
launchctl bootstrap "gui/$(id -u)" "$agent"
echo "this Mac looks after them every 20 seconds. Next, for each one: ./comeback.sh set <mac>"
