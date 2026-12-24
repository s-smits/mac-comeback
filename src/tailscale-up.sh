#!/bin/bash
# Starts the Tailscale app's connection on this Mac with nobody logged in; comeback.sh runs it over the local
# network after a restart. Prints tailscale-is-up when it had to and could. Its settings stay as they are.
#
# The app starts its network part only when someone logs in. Until then `Tailscale status` never answers, so
# every step has a time limit; macOS itself starts that part on request (scutil), and Tailscale then calls
# itself stopped until `up`. Without the app, or with the daemon of Homebrew, there is nothing to do.
app=/Applications/Tailscale.app/Contents/MacOS/Tailscale
[ -x "$app" ] || exit 0
within() { perl -e 'alarm shift; exec @ARGV' "$@"; } # seconds command
within 8 "$app" status >/dev/null 2>&1 && exit 0
scutil --nc start Tailscale
for _ in 1 2 3 4 5 6 7 8 9 10; do
  [ "$(scutil --nc status Tailscale | head -1)" = Connected ] && break
  sleep 1
done
# With any flag at all, --timeout too, `up` refuses unless every changed setting is named again.
within 25 "$app" up >/dev/null 2>&1 && within 8 "$app" status >/dev/null 2>&1 && echo tailscale-is-up
