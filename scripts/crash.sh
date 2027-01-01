#!/bin/bash
# Kills the server with kill -9 while clients trade, then checks that nothing is lost.
# usage: bash scripts/crash.sh [how many times]
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
DIR="$(mktemp -d ./crash-data.XXXXXX)" || exit 1

if "$B/crash_test" "$B/server" "$DIR" "${1:-1000}" "${PORT:-9200}"; then
  rm -rf "${DIR:?}/"
else
  echo "The files are kept in $DIR"
  exit 1
fi
