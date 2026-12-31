#!/bin/bash
# Starts a server, runs a load test and stops the server.
# usage: bash scripts/load.sh [clients] [requests per second] [seconds]
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
PORT="${PORT:-9100}"
CLIENTS="${1:-100}"
RATE="${2:-10000}"
SECS="${3:-10}"

ACC="$(mktemp)"
"$B/make_accounts" "$CLIENTS" > "$ACC" || exit 1
"$B/server" "$ACC" "$PORT" &
PID=$!
trap 'kill $PID 2>/dev/null; rm -f "$ACC"' EXIT
sleep 1

"$B/load" 127.0.0.1 "$PORT" "$CLIENTS" "$RATE" "$SECS"
OK=$?
kill $PID
wait $PID || OK=1
exit $OK
