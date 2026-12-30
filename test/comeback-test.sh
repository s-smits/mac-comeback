#!/bin/bash
# Tries comeback.sh with stand-ins for every program that reaches outside. Nothing real is touched.
set -u
here=$(cd "$(dirname "$0")" && pwd)
S=$(mktemp -d "${TMPDIR:-/tmp}/comeback-test.XXXXXX"); bad=0
mkdir -p "$S"/{bin,home/.config/mac-comeback}
stub() { cat >"$S/bin/$1"; chmod 755 "$S/bin/$1"; }
check() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: want [$2] got [$3]"; bad=1; fi; }
export COMEBACK_LOOK_SECONDS=1

# A pretend ssh plays each Mac's state from $S/state/<mac>.
mkdir -p "$S/state"; export S
H=$S/home; cp "$here/../comeback.sh" "$H/comeback.sh"
printf 'air5
air4
air3
air2
cable linux
' >"$H/.config/mac-comeback/hosts"
stub osascript <<<'exit 0'
stub nc <<'EOF'
h=$(grep -oE 'air[0-9]' <<<"$*" | head -1); [ -n "$h" ] || exit 1
case "$(cat "$S/state/$h" 2>/dev/null || echo up)" in dead | radio | far-locked | cable-locked) exit 1 ;; *) exit 0 ;; esac
EOF
stub security <<'EOF'
[ -f "$S/state/pw.${5:-}" ] || exit 44
[ "${6:-}" = -w ] && cat "$S/state/pw.$5"
exit 0
EOF
stub ssh <<'EOF'
all="$*"; host=$(grep -oE '(^| )(air[0-9]|linux)( |$)' <<<"$all" | head -1 | tr -d ' ')
case "$all" in *"near connect "*) host=$(grep -oE "near connect air[0-9]" <<<"$all" | grep -oE "air[0-9]") ;; esac
[ "$1" = -G ] && { printf 'user user-%s\nhostname 10.0.0.1\n' "$2"; [ "$2" = air4 ] || echo "hostkeyalias key-of-$2"; exit; }
case "$all" in *"nc -z"*) # asked of another host: which address opens there?
  t=$(grep -oE 'air[0-9]\.local' <<<"$all" | head -1); s=$(cat "$S/state/${t%.local}" 2>/dev/null)
  case "$s $host" in "far-locked air"* | "cable-locked linux") echo "$t" ;; esac; exit ;;
esac
state=$(cat "$S/state/$host" 2>/dev/null || echo up)
echo "$host $all" | tr '\n' ' ' >>"$S/calls"; echo >>"$S/calls"
case "$all" in *HostName=*) near=1 ;; *) near= ;; esac
case "$state $all" in
  "far-locked "*ProxyJump=air* | "cable-locked "*ProxyJump=linux*) state=locked ;;
  far-locked* | cable-locked*) exit 255 ;;
esac
case "$state" in
  up) printf 'mac-is-up\n192.168.1.9\n%s\n' "$(cat "$S/state/hang.$host" 2>/dev/null)" ;;
  dead) exit 255 ;;
  full) echo "exec request failed on channel 0" >&2; exit 255 ;;
  radio) case "$all" in *"near connect "*) echo tailscale-is-up; exit 0 ;; esac; exit 255 ;;
  no-tail) [ -n "$near" ] || exit 255; echo up >"$S/state/$host"; printf 'mac-is-up\ntailscale-is-up\n' ;;
  wedged-wifi) [ -n "$near" ] || exit 255; echo up >"$S/state/$host"; printf 'mac-is-up\nwifi-reset\n' ;;
  blip) [ -n "$near" ] || { [ -f "$S/state/blip.$host" ] && { printf 'mac-is-up\n192.168.1.9\n\n'; exit 0; }; touch "$S/state/blip.$host"; exit 255; }; printf 'mac-is-up\n' ;;
  lan-only) [ -n "$near" ] || exit 255; printf 'mac-is-up\n' ;;
  locked)
    [ -n "$near" ] || exit 255
    case "$all" in *PubkeyAuthentication=no*)
      [ -z "$("$SSH_ASKPASS" 'Enter passphrase for key /x/id: ')" ] && [ -z "$("$SSH_ASKPASS" '(other@jump) Password: ')" ] || echo "LEAK $host" >>"$S/leaks"
      if [ "$("$SSH_ASKPASS" "(user-$host@$host) Password: ")" = right ]; then echo no-tail >"$S/state/$host"; echo "System successfully unlocked."
      else echo "Permission denied (password)."; fi ;;
    *) [ "$host" = air3 ] || echo "This system is locked. To unlock it, use a local"; echo "$host: Permission denied (publickey,password,keyboard-interactive)." ;; esac
    exit 255 ;;
esac
EOF
look() { env "HOME=$H" "PATH=$S/bin:$PATH" bash "$H/comeback.sh"; }
L=$H/.local/state/mac-comeback/comeback.log; D=${L%/*}; n() { grep -c "$1" "$L" 2>/dev/null; }
echo right >"$S/state/pw.air3"; echo wrong >"$S/state/pw.air4"
echo locked >"$S/state/air3"; echo locked >"$S/state/air4"; echo locked >"$S/state/air5"
look; check "unlocks with the right password" 1 "$(n 'air3: had restarted; its disk is unlocked')"
check "tells of a refused password" 1 "$(n 'air4: .*refused')"; check "tells of a missing one" 1 "$(n 'air5: .*no password')"
tries=$(grep -c 'air4.*PubkeyAuthentication=no' "$S/calls"); look; look
check "a refused password is tried once" "1 $tries" "$tries $(grep -c 'air4.*PubkeyAuthentication=no' "$S/calls")"
check "then starts Tailscale" 1 "$(n 'air3: Tailscale was stopped and is started')"; check "and is back" 1 "$(n 'air3: is back')"
check "news is told once" 1 "$(n 'air5: .*no password')"
check "asks for the key that ssh knows" "1 1" "$(grep PubkeyAuthentication=no "$S/calls" | grep -c 'HostKeyAlias=key-of-air3 ') $(grep PubkeyAuthentication=no "$S/calls" | grep -c 'HostKeyAlias=10.0.0.1 ')"
check "no other prompt gets the password" no "$([ -f "$S/leaks" ] && echo yes || echo no)"
echo far-locked >"$S/state/air3"; look; check "unlocks through another Mac" 2 "$(n 'air3: had restarted')"
look; echo cable-locked >"$S/state/air3"; look; check "unlocks over the cable" 3 "$(n 'air3: had restarted')"
echo dead >"$S/state/air5"; look; check "a fresh miss is quiet" 0 "$(n 'air5: answers neither')"
touch -t "$(date -v-4M +%Y%m%d%H%M)" "$D/air5.missed"; look; look; check "a 3+ min miss is told once" 1 "$(n 'air5: answers neither')"
echo full >"$S/state/air3"; look; look; check "tells once of a Mac that starts no program" 1 "$(n 'air3: lets SSH in but starts no program')"
echo up >"$S/state/air3"; look; check "and is back from that" back "$([ -f "$D/air3.told" ] && echo told || echo back)"
echo "2026 HUNG for 60 min: restarting" >"$S/state/hang.air2"; look; look; check "a hang is passed on once" 1 "$(n 'air2: 2026 HUNG')"
echo up >"$S/state/air4"; look; check "a refused Mac loses its permission" 1 "$(grep -c 'air4.*rm -f /usr/local/libexec/mac-comeback/returns' "$S/calls")"
mv "$S/calls" "$S/calls.before"; echo radio >"$S/state/air3"; look; look
check "reaches a Mac without network over the radio, told once" 1 "$(n 'air3: has no network, but answers over the radio link')"
check "asks another Mac for it, never itself" 0 "$(grep 'near connect air3' "$S/calls" | grep -c 'air3 /usr/local')"
check "starts at the first Mac of the list that is up" 1 "$(grep 'near connect air3' "$S/calls" | head -1 | grep -c '=5 air4 ')"
check "in: opens SSH over the radio" tailscale-is-up "$(env "HOME=$H" "PATH=$S/bin:$PATH" bash "$H/comeback.sh" in air3 true)"
echo up >"$S/state/air3"
check "in: prefers LAN when reachable" mac-is-up "$(env "HOME=$H" "PATH=$S/bin:$PATH" bash "$H/comeback.sh" in air3 true | head -1)"
look; check "and is back from the radio" back "$([ -f "$D/air3.told" ] && echo told || echo back)"
for h in 2 3 4 5; do echo dead >"$S/state/air$h"; done; before=$(wc -l <"$L"); touch -t "$(date -v-20M +%Y%m%d%H%M)" "$D"/air{2,3,4,5}.missed; look
check "offline itself, it says nothing" "$before" "$(wc -l <"$L")"
# Hardened LAN-first recovery, blip recheck, persistent LAN-only alert, and tailscale-up.sh edge cases.
for h in 2 3 4 5; do echo up >"$S/state/air$h"; done; look
: >"$S/calls"
echo wedged-wifi >"$S/state/air2"; look
check "requests Wi-Fi reset over LAN when WAN is wedged" 1 "$(n 'air2: outbound Wi-Fi wedged; reset requested')"
check "LAN recovery does not spin up AWDL radio" 0 "$(grep -c 'near connect air2' "$S/calls")"
rm -f "$S/state/blip.air2"; echo blip >"$S/state/air2"; look
check "transient blip rechecks direct SSH without false alarm" 0 "$(n 'air2: answers on the local network only')"
echo lan-only >"$S/state/air2"; look
check "persistent LAN-only host alerts once" 1 "$(n 'air2: answers on the local network only')"
# Direct tailscale-up.sh tests: false-green BackendState=Running+Online=false and --recover wifi-reset.
stub fake-ts <<'EOF'
case "$1" in
  status)
    if [ -f "$S/ts_fixed" ]; then echo '{"BackendState":"Running","Self":{"Online":true,"HostName":"air-test"}}'
    else echo '{"BackendState":"Running","Self":{"Online":false,"HostName":"air-test"}}'; fi ;;
  up) touch "$S/ts_fixed"; exit 0 ;;
esac
EOF
stub scutil <<'EOF'
case "$*" in
  "--nc status Tailscale") [ -f "$S/ts_stopped" ] && echo Disconnected || echo Connected ;;
  "--nc stop Tailscale") touch "$S/ts_stopped"; echo stopped >>"$S/ts_log" ;;
  "--nc start Tailscale") rm -f "$S/ts_stopped"; echo started >>"$S/ts_log" ;;
esac
EOF
stub wan-ok <<<'exit 0'
stub wan-fail <<<'exit 1'
stub route <<<'exit 0'
stub pgrep <<<'echo 99999'
stub sudo <<'EOF'
echo "$*" >>"$S/sudo_log"
exit 0
EOF
out=$(env "PATH=$S/bin:$PATH" "S=$S" "TAILSCALE_CLI=$S/bin/fake-ts" "TAILSCALE_WAN_PROBE=$S/bin/wan-ok" bash "$here/../src/tailscale-up.sh")
check "false-green Online=false triggers bounce and recovers" "tailscale-is-up" "$out"
check "wedged Connected tunnel is stopped before start" "1 1" "$(grep -c '^stopped$' "$S/ts_log") $(grep -c '^started$' "$S/ts_log")"
rm -f "$S/ts_fixed" "$S/sudo_log"
out=$(env "PATH=$S/bin:$PATH" "S=$S" "TAILSCALE_CLI=$S/bin/fake-ts" "TAILSCALE_WAN_PROBE=$S/bin/wan-fail" bash "$here/../src/tailscale-up.sh" --recover)
check "--recover with dead WAN signals hang-guard SIGUSR1 and emits wifi-reset" "wifi-reset 1" "$out $(grep -c 'kill -USR1 99999' "$S/sudo_log")"
check "no password in the log" 0 "$(grep -cE 'right|wrong' "$L")"
rm -r "$S"; exit $bad
