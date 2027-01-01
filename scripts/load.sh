#!/bin/bash
# Starts a server that saves to disk, runs a load test and stops the server.
# usage: bash scripts/load.sh [clients] [requests per second] [seconds]
# Without the disk: DATA=none bash scripts/load.sh
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
PORT="${PORT:-9100}"
CLIENTS="${1:-100}"
RATE="${2:-10000}"
SECS="${3:-10}"

TMP="$(mktemp -d ./load-data.XXXXXX)" || exit 1
"$B/make_accounts" "$CLIENTS" > "$TMP/accounts.txt" || exit 1
"$B/server" "$TMP/accounts.txt" "$PORT" "${DATA:-$TMP/data}" &
PID=$!
trap 'kill $PID 2>/dev/null; rm -rf "${TMP:?}/"' EXIT
sleep 1

"$B/load" "127.0.0.1:$PORT" "$CLIENTS" "$RATE" "$SECS"
OK=$?
kill $PID
wait $PID || OK=1
exit $OK
