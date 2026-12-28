#!/bin/bash
# Starts Tailscale on this Mac with nobody logged in; called locally by hang-guard once online, and as a
# fallback by comeback.sh. Prints tailscale-is-up when it had to start the app and succeeded. Exits non-zero
# when Tailscale cannot reach its control plane (used by hang-guard to detect a jammed 2.4 GHz link).
set -u
within() { perl -e 'alarm shift; exec @ARGV' "$@"; }

app=/Applications/Tailscale.app/Contents/MacOS/Tailscale
if [ -x "$app" ]; then
  within 5 "$app" status >/dev/null 2>&1 && exit 0
  scutil --nc start Tailscale >/dev/null 2>&1 || true
  for _ in 1 2 3 4 5 6; do
    [ "$(scutil --nc status Tailscale 2>/dev/null | head -1)" = Connected ] && break
    sleep 1
  done
  within 15 "$app" up >/dev/null 2>&1 && within 5 "$app" status >/dev/null 2>&1 && { echo tailscale-is-up; exit 0; }
  exit 1
fi

for cli in /opt/homebrew/bin/tailscale /usr/local/bin/tailscale; do
  [ -x "$cli" ] || continue
  within 5 "$cli" status >/dev/null 2>&1 && exit 0
  exit 1
done
exit 0
