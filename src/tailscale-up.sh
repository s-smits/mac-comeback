#!/bin/bash
# Checks and recovers Tailscale on a Mac with nobody logged in; called locally by hang-guard
# and with --recover by comeback.sh over LAN/cable/radio after Tailscale SSH failed.
#
# Output tokens:
#   tailscale-is-up   Tailscale was unhealthy or stopped and was brought back online
#   wifi-reset        WAN is unreachable while online; signaled hang-guard (SIGUSR1) to cycle Wi-Fi
#
# Exits 0 when Tailscale is healthy (or not installed, or wifi-reset was dispatched),
# non-zero when recovery failed so hang-guard can escalate to BT pause + Wi-Fi cycle.
set -u
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }

recover=0
[ "${1:-}" = "--recover" ] && recover=1

app=${TAILSCALE_CLI:-/Applications/Tailscale.app/Contents/MacOS/Tailscale}
cli=""
mode=""
if [ -x "$app" ]; then
  cli=$app
  mode=${TAILSCALE_MODE:-app}
else
  for candidate in /opt/homebrew/bin/tailscale /usr/local/bin/tailscale; do
    [ -x "$candidate" ] || continue
    cli=$candidate
    mode=brew
    break
  done
fi

# Plain LAN / non-Tailscale Macs need no tunnel recovery.
[ -n "$cli" ] || exit 0

ts_healthy() {
  local out
  out=$(within 3 "$cli" status --json 2>/dev/null) || return 1
  /usr/bin/python3 -I -c '
import json, sys
try:
    d = json.load(sys.stdin)
except Exception:
    sys.exit(1)
sys.exit(0 if d.get("BackendState") == "Running" and (d.get("Self") or {}).get("Online") is True else 1)
' <<<"$out" 2>/dev/null
}

ts_up() {
  if within 10 "$cli" up >/dev/null 2>&1; then
    return 0
  fi
  # Preserve configured non-default hostname when Tailscale refuses bare `up`.
  local hn
  hn=$(within 3 "$cli" status --json 2>/dev/null | /usr/bin/python3 -I -c '
import json, sys
try:
    d = json.load(sys.stdin)
    print((d.get("Self") or {}).get("HostName") or "")
except Exception:
    pass
' 2>/dev/null || true)
  [ -n "$hn" ] && within 10 "$cli" up --hostname="$hn" >/dev/null 2>&1
}

wan_ok() {
  if [ -n "${TAILSCALE_WAN_PROBE:-}" ]; then
    "$TAILSCALE_WAN_PROBE" >/dev/null 2>&1
    return $?
  fi
  /usr/bin/curl -fsSI --max-time 3 'https://controlplane.tailscale.com/key?v=152' >/dev/null 2>&1
}

wait_healthy() {
  local tries=${1:-3}
  for _ in $(seq 1 "$tries"); do
    ts_healthy && return 0
    sleep 1
  done
  return 1
}

bounce_tailscale() {
  if [ "$mode" = app ]; then
    if [ "$(scutil --nc status Tailscale 2>/dev/null | head -1)" = Connected ]; then
      scutil --nc stop Tailscale >/dev/null 2>&1 || true
      for _ in 1 2 3; do
        [ "$(scutil --nc status Tailscale 2>/dev/null | head -1)" != Connected ] && break
        sleep 1
      done
    fi
    scutil --nc start Tailscale >/dev/null 2>&1 || true
    for _ in 1 2 3 4; do
      [ "$(scutil --nc status Tailscale 2>/dev/null | head -1)" = Connected ] && break
      sleep 1
    done
    wait_healthy 2 && { echo tailscale-is-up; exit 0; }
    ts_up || true
    wait_healthy 3 && { echo tailscale-is-up; exit 0; }
    return 1
  else
    ts_up || true
    wait_healthy 2 && { echo tailscale-is-up; exit 0; }
    if [ "$(id -u)" -eq 0 ]; then
      launchctl kickstart -k system/sh.brew.tailscale >/dev/null 2>&1 ||
        launchctl kickstart -k system/homebrew.mxcl.tailscale >/dev/null 2>&1 || true
      sleep 2
      wait_healthy 3 && { echo tailscale-is-up; exit 0; }
    fi
    return 1
  fi
}

if [ "$recover" -eq 1 ]; then
  if wan_ok; then
    ts_healthy && exit 0
    bounce_tailscale && exit 0
    exit 1
  fi
  # WAN is unreachable while we were reached over LAN/cable: ask root hang-guard to bounce Wi-Fi.
  if route -n get default >/dev/null 2>&1; then
    pid=$(pgrep -x hang-guard 2>/dev/null | head -1 || true)
    if [ -n "$pid" ] && { [ "$(id -u)" -eq 0 ] && kill -USR1 "$pid" 2>/dev/null || sudo -n kill -USR1 "$pid" 2>/dev/null; }; then
      echo wifi-reset
      exit 0
    fi
  fi
  exit 1
fi

ts_healthy && exit 0
bounce_tailscale && exit 0
exit 1
