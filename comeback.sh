#!/bin/bash
# Brings restarted Macs back with nobody at their screens: unlocks FileVault over SSH and starts Tailscale.
# Runs on one Mac that stays on. launchd starts it there every 20 seconds (install.sh).
#
#   comeback.sh                       look at every Mac once
#   comeback.sh set <mac>             type its account password once, into this Mac's login keychain; then `try`
#   comeback.sh try <mac>             try the stored password there; the guard may restart that Mac only
#                                     once it has worked
#   comeback.sh forget <mac>          take the password out again, and with it that permission
#   comeback.sh in <mac> [command]    SSH to a Mac without a network, over the radio link of another one near it
#
# The Macs stand in ~/.config/mac-comeback/hosts, see hosts.example.
#
# A Mac with FileVault that has restarted waits, locked, before its disk opens. From macOS 26 it then answers
# SSH on the local network with "This system is locked" and takes the account password, no key (`man
# apple_ssh_and_filevault`; with keys on, the attempts can run out before the password is asked). macOS 15 and
# older have no such door, so `set` refuses them. Leave the lid of a MacBook open a little: locked with a closed
# lid it falls asleep, because the setting that keeps it awake is on the locked disk.
#
# The password goes only to a Mac with the key that `ssh <mac>` knows, whatever address it is reached at, and
# never into an argument or a log. Any program of this account can ask the keychain for it. A refused password
# is not tried again before the next `set`.
set -u
self=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")
config=$HOME/.config/mac-comeback/hosts dir=$HOME/.local/state/mac-comeback item=mac-comeback
lib=/usr/local/libexec/mac-comeback log=$dir/comeback.log

# As ssh's own password prompt: answers for the one account being unlocked and for nothing else.
if [ -n "${COMEBACK_UNLOCK:-}" ]; then
  read -r host user <<<"$COMEBACK_UNLOCK"
  case "${1:-}" in *"$user@"*[Pp]assword*) exec security find-generic-password -s $item -a "$host" -w ;; esac
  exit 1
fi

usual_ssh=(-o BatchMode=yes -o ConnectTimeout=4 -o ServerAliveInterval=3 -o ServerAliveCountMax=2)
near_ssh=(-o ConnectTimeout=4 -o StrictHostKeyChecking=yes -o ControlMaster=no -o ControlPath=none
  -o ServerAliveInterval=3 -o ServerAliveCountMax=2)
user_of() { ssh -G "$1" | awk '/^user / { print $2; exit }'; }
known_as() { ssh -G "$1" | awk '/^hostname / { name = $2 } /^hostkeyalias / { alias = $2 } END { print alias ? alias : name }'; }
stored() { security find-generic-password -s $item -a "$1" >/dev/null 2>&1; }
say() { echo "$(date '+%F %T') $*" >>"$log"; }
# Each piece of news once, until the Mac is well again.
tell() { # mac news
  [ "$(cat "$dir/$1.told" 2>/dev/null)" = "$2" ] && return
  echo "$2" >"$dir/$1.told"
  say "$1: $2"
  osascript -e 'on run argv' -e 'display notification (item 2 of argv) with title (item 1 of argv)' -e 'end run' \
    "$1" "$2" >/dev/null 2>&1
}

try_password() { # mac: does the stored password work there? Only then may the guard restart it.
  local host=$1 user
  user=$(user_of "$host")
  stored "$host" || { echo "no password is stored for $host: comeback.sh set $host" >&2; return 1; }
  echo "Trying it on $host ..."
  security find-generic-password -s $item -a "$host" -w |
    ssh "${usual_ssh[@]}" "$host" "/usr/bin/python3 -I $lib/password-works.py $user" >/dev/null 2>&1
  case $? in
    0)
      ssh "${usual_ssh[@]}" "$host" "sudo -n touch $lib/returns" </dev/null || return 1
      rm -f "$dir/$host.refused" "$dir/$host.told"
      echo "$host accepts it. After a restart it is unlocked within a few minutes, and the guard may restart it."
      ;;
    3)
      ssh "${usual_ssh[@]}" "$host" "sudo -n rm -f $lib/returns" </dev/null
      security delete-generic-password -s $item -a "$host" >/dev/null 2>&1
      echo "$host refused it, so nothing is kept. Again: comeback.sh set $host" >&2
      return 1
      ;;
    *)
      echo "$host gave no answer. The password is kept; once the Mac answers: comeback.sh try $host" >&2
      return 1
      ;;
  esac
}

unlock() { # mac, then the way in
  local host=$1 user out
  shift
  user=$(user_of "$host")
  [ -f "$dir/$host.refused" ] && return
  stored "$host" || { tell "$host" "restarted and locked, and no password is stored: comeback.sh set $host"; return; }
  out=$(COMEBACK_UNLOCK="$host $user" SSH_ASKPASS=$self SSH_ASKPASS_REQUIRE=force ssh -o PubkeyAuthentication=no \
    -o PreferredAuthentications=keyboard-interactive,password -o NumberOfPasswordPrompts=1 \
    "${near_ssh[@]}" -o "HostKeyAlias=$(known_as "$host")" "$@" "$host" true 2>&1 </dev/null)
  case "$out" in
    *"successfully unlocked"*) tell "$host" "had restarted; its disk is unlocked" ;;
    *"Permission denied"*)
      touch "$dir/$host.refused"
      tell "$host" "restarted and locked, and refused the stored password: comeback.sh set $host"
      ;;
    *) say "$host: the unlock gave no answer, next look tries again: $(tail -1 <<<"$out")" ;;
  esac
}

# Kill a background subshell and its direct ssh/near children cleanly by exact PID.
stop_bg() {
  local pid=$1 kids
  kids=$(pgrep -P "$pid" 2>/dev/null || true)
  [ -n "$kids" ] && kill $kids 2>/dev/null || true
  kill "$pid" 2>/dev/null || true
}

# An absent Mac is asked over LAN/cable first so healthy Macs do not spin up AWDL on short blips
# or FileVault unlocks. Radio fallback starts only when LAN/cable does not reach it.
keep_looking() { # mac via
  local until=$((SECONDS + ${COMEBACK_LOOK_SECONDS:-20})) way radio=""
  if way=$(way_in "$1" "$2"); then
    enter "$1" $way && return
    while :; do
      sleep 1
      way=$(way_in "$1" "$2") && enter "$1" $way && return
      ((SECONDS < until)) || break
    done
  fi
  over_radio "$1" true >/dev/null 2>&1 </dev/null &
  radio=$!
  while :; do
    if way=$(way_in "$1" "$2") && enter "$1" $way; then
      stop_bg "$radio"
      return
    fi
    ((SECONDS < until)) || break
    sleep 1
  done
  if wait "$radio"; then
    tell "$1" "has no network, but answers over the radio link: comeback.sh in $1"
    return
  fi
  [ -f "$dir/$1.missed" ] || touch "$dir/$1.missed"
  # When no Mac answers at all, it is this one that is offline.
  [ -z "$2" ] || [ -z "$(find "$dir/$1.missed" -mmin +3)" ] ||
    tell "$1" "answers neither the usual way, nor on the local network, nor over the radio link"
}

# This way in needs no router: from radio to radio on 5 GHz (src/near.c), through the first Mac of the list that
# is up and reaches it. A Mac offers it after 10 seconds without a network.
over_radio() { # mac command...: 255 when no other Mac reaches it
  local host=$1 jump code
  shift
  for jump in ${up[@]+"${up[@]}"}; do
    [ "$jump" != "$host" ] || continue
    ssh -o ConnectTimeout=10 "${near_ssh[@]}" -o BatchMode=yes -o "HostKeyAlias=$(known_as "$host")" \
      -o "ProxyCommand=ssh -o BatchMode=yes -o ConnectTimeout=5 $jump $lib/near connect $host" "$host" "$@"
    code=$?
    [ $code = 255 ] || return $code
  done
  return 255
}

way_in() { # mac via: an address and the route to it, where port 22 opens now: from here, else from another host
  local addr jump all
  all="$(cat "$dir/$1.ip" 2>/dev/null) $1.local"
  for addr in $all; do
    nc -z -G 1 -w 1 "$addr" 22 >/dev/null 2>&1 && { echo "$addr ProxyCommand=none"; return; }
  done
  for jump in $2 $cables; do
    addr=$(ssh -o ConnectTimeout=4 "${usual_ssh[@]}" "$jump" "[ \$(uname) = Darwin ] && quick='-G 1'
      for a in $all; do nc -z \${quick:-} -w 1 \$a 22 >/dev/null 2>&1 && echo \$a && break; done" 2>/dev/null </dev/null)
    [ -n "$addr" ] && { echo "$addr ProxyJump=$jump"; return; }
  done
  return 1
}

enter() { # mac address route: true once nothing is left to do there
  local host=$1 out
  out=$(ssh -o BatchMode=yes "${near_ssh[@]}" -o "HostKeyAlias=$(known_as "$host")" -o "$3" -o "HostName=$2" "$host" \
    "echo mac-is-up; sudo -n /bin/bash $lib/tailscale-up.sh --recover 2>/dev/null || bash $lib/tailscale-up.sh --recover" 2>&1 </dev/null)
  case "$out" in
    # A locked Mac does not always say so, but it takes no key and offers a password.
    *"system is locked"* | *"Permission denied ("*password*")"*) unlock "$host" -o "$3" -o "HostName=$2" ;;
    *wifi-reset*) say "$host: outbound Wi-Fi wedged; reset requested"; return 0 ;;
    *tailscale-is-up*) say "$host: Tailscale was stopped and is started"; return 0 ;;
    *mac-is-up*)
      # Recheck direct SSH once before alerting so short 4 s blips do not spam the log.
      if ssh -o ConnectTimeout=3 "${usual_ssh[@]}" "$host" true >/dev/null 2>&1 </dev/null; then
        return 0
      fi
      tell "$host" "answers on the local network only"
      return 0
      ;;
    *"request failed on channel"*)
      tell "$host" "lets SSH in but starts no program, so it is probably full: its guard restarts it, else hold its power button"
      return 0
      ;;
  esac
  return 1
}

look() {
  local host facts hang via="" away=()
  up=()
  for host in $hosts; do
    (ssh -o ConnectTimeout=4 "${usual_ssh[@]}" "$host" 'echo mac-is-up
      ifconfig | awk "/^[a-z]/ { en = /^en/ } en && \$1 == \"inet\" { printf \"%s \", \$2 } END { print \"\" }"
      grep HUNG /var/log/mac-comeback-guard.log 2>/dev/null | tail -1' </dev/null >"$dir/$host.facts" 2>/dev/null) &
  done
  wait
  for host in $hosts; do
    facts=$(cat "$dir/$host.facts")
    [ "$(sed -n 1p <<<"$facts")" = mac-is-up ] || { away+=("$host"); continue; }
    via=${via:-$host} up+=("$host")
    [ -z "$(sed -n 2p <<<"$facts")" ] || sed -n 2p <<<"$facts" >"$dir/$host.ip"
    hang=$(sed -n 3p <<<"$facts")
    if [ -n "$hang" ] && [ "$hang" != "$(cat "$dir/$host.hang" 2>/dev/null)" ]; then
      echo "$hang" >"$dir/$host.hang"
      tell "$host" "$hang"
    fi
    if [ -f "$dir/$host.refused" ]; then
      ssh "${usual_ssh[@]}" "$host" "sudo -n rm -f $lib/returns" </dev/null
    elif [ -f "$dir/$host.told" ]; then
      [ "$(cat "$dir/$host.told")" = "$hang" ] || say "$host: is back"
      rm -f "$dir/$host.told"
    fi
    rm -f "$dir/$host.missed"
  done
  for host in ${away[@]+"${away[@]}"}; do keep_looking "$host" "$via" & done
  wait
}

mkdir -p "$dir"
hosts=$(sed 's/#.*//' "$config" 2>/dev/null | awk 'NF == 1 { print $1 }')
cables=$(sed 's/#.*//' "$config" 2>/dev/null | awk '$1 == "cable" { print $2 }')
[ -n "$hosts" ] || { echo "no Mac in $config" >&2; exit 1; }
host=${2:-}
case "${1:-look}" in
  look) look; exit ;;
  set | try | forget | in) grep -qx -- "$host" <<<"$hosts" || { echo "usage: comeback.sh $1 <mac of $config>" >&2; exit 2; } ;;
  *) echo "usage: comeback.sh [look | set <mac> | try <mac> | forget <mac> | in <mac> [command]]" >&2; exit 2 ;;
esac
case "$1" in
  set)
    user=$(user_of "$host")
    major=$(ssh "${usual_ssh[@]}" "$host" 'sw_vers -productVersion' </dev/null | cut -d. -f1)
    [ "${major:-0}" -ge 26 ] || { echo "$host runs macOS ${major:-?}: only macOS 26 or later unlocks over SSH" >&2; exit 1; }
    echo "The password of the account $user on $host, asked by macOS itself:"
    security add-generic-password -U -s $item -a "$host" -l "$item $host" -T /usr/bin/security -w && try_password "$host"
    ;;
  try) try_password "$host" ;;
  in)
    if way=$(way_in "$host" ""); then
      read -r addr route <<<"$way"
      exec ssh "${near_ssh[@]}" -o "HostKeyAlias=$(known_as "$host")" -o "$route" -o "HostName=$addr" "$host" "${@:3}"
    fi
    up=($hosts); over_radio "$host" "${@:3}"
    ;;
  forget)
    ssh "${usual_ssh[@]}" "$host" "sudo -n rm -f $lib/returns" </dev/null || echo "$host does not answer: it keeps $lib/returns" >&2
    security delete-generic-password -s $item -a "$host" >/dev/null 2>&1 && echo "forgotten"
    ;;
esac
