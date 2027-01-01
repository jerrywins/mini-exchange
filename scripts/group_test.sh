#!/bin/bash
# Kills, freezes and restarts servers of a real group of three while clients trade.
# usage: bash scripts/group_test.sh [how many attacks]
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
DIR="$(mktemp -d ./group-test.XXXXXX)" || exit 1

if "$B/group_test" "$B/server" "$DIR" "${1:-100}" "${PORT:-9300}"; then
  rm -rf "${DIR:?}/"
else
  pkill -9 -f "server $DIR/" 2>/dev/null
  echo "The files are kept in $DIR"
  exit 1
fi
