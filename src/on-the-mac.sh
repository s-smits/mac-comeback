#!/bin/bash
# The part of install.sh that runs on each Mac, as root, from a folder with everything it needs.
#   on-the-mac.sh NAME MINUTES ['program text']    install or bring up to date
#   on-the-mac.sh remove                           take everything off again
set -eu
here=$(cd "$(dirname "$0")" && pwd)
lib=/usr/local/libexec/mac-comeback daemons=/Library/LaunchDaemons
firewall=/usr/libexec/ApplicationFirewall/socketfilterfw

if [ "$1" = remove ]; then
  for job in guard near; do
    launchctl bootout "system/mac-comeback.$job" 2>/dev/null || true
    rm -f "$daemons/mac-comeback.$job.plist" "/var/log/mac-comeback-$job.log"
  done
  "$firewall" --remove "$lib/near" >/dev/null || true
  rm -f "$lib/hang-guard" "$lib/near" "$lib/password-works.py" "$lib/tailscale-up.sh" "$lib/returns" "$lib/keep" /var/db/mac-comeback/restarted /var/db/mac-comeback/bt-paused
  rmdir "$lib" /var/db/mac-comeback 2>/dev/null || true
  echo "removed; sleep with the lid closed stays off until: sudo pmset -a disablesleep 0"
  exit
fi

name=$1 minutes=$2 keep=${3:-}
install -d -o root -g wheel -m 755 "$lib"
install -o root -g wheel -m 644 "$here/password-works.py" "$here/tailscale-up.sh" "$lib/"
if [ -n "$keep" ]; then echo "$keep" >"$lib/keep"; else rm -f "$lib/keep"; fi

job() { # name program argument...: a LaunchDaemon that always runs
  local label=mac-comeback.$1 log=/var/log/mac-comeback-$1.log program=$2 new=$here/$1.plist i=1 word
  shift 2
  local add=(-c "Add :Label string $label" -c "Add :RunAtLoad bool true" -c "Add :KeepAlive bool true"
    -c "Add :ProcessType string Interactive" -c "Add :StandardOutPath string $log" -c "Add :StandardErrorPath string $log"
    -c "Add :ProgramArguments array" -c "Add :ProgramArguments:0 string $lib/$program")
  for word in "$@"; do
    add+=(-c "Add :ProgramArguments:$i string $word")
    i=$((i + 1))
  done
  /usr/libexec/PlistBuddy "${add[@]}" "$new" >/dev/null
  if ! cmp -s "$here/$program" "$lib/$program" || ! cmp -s "$new" "$daemons/$label.plist"; then
    launchctl bootout "system/$label" 2>/dev/null && sleep 2
    install -o root -g wheel -m 755 "$here/$program" "$lib/$program"
    install -o root -g wheel -m 644 "$new" "$daemons/$label.plist"
    # The firewall knows a program by its contents, so a new version has to be let in again.
    if [ "$program" = near ]; then
      for step in --remove --add --unblockapp; do "$firewall" $step "$lib/near" >/dev/null; done
    fi
    echo "installed $label"
  fi
  launchctl print "system/$label" >/dev/null 2>&1 || launchctl bootstrap system "$daemons/$label.plist"
}
job guard hang-guard "$minutes"
job near near serve "$name"
