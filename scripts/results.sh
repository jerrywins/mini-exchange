#!/bin/bash
# Measures every number in the README on this computer and writes docs/results.md.
# usage: bash scripts/results.sh [kills] [attacks on the group]
# The default, 1000 kills and 100 attacks, takes about 15 minutes. Quick look: 50 10
cd "$(dirname "$0")/.." || exit 1
export BUILD="${BUILD:-./build}"
KILLS="${1:-1000}"
ATTACKS="${2:-100}"
OUT=docs/results.md
FAILED=0

if [ "$(uname)" = Darwin ]; then
  CPU="$(sysctl -n machdep.cpu.brand_string), $(sysctl -n hw.ncpu) cores"
  SYSTEM="macOS $(sw_vers -productVersion)"
else
  CPU="$(grep -m1 'model name' /proc/cpuinfo | cut -d: -f2 | sed 's/^ //'), $(nproc) cores"
  SYSTEM="$(uname -sr)"
fi

# Runs one measurement and adds its output to the file.
measure() {
  title="$1"; shift
  echo "== $title"
  text="$("$@" 2>&1)"
  if [ $? != 0 ]; then FAILED=1; text="$text
FAILED"; fi
  echo "$text"
  printf '\n## %s\n\n`%s`\n\n```text\n%s\n```\n' "$title" "$*" "$text" >> "$OUT"
}

group_load() {
  GROUP_DIR="$(mktemp -d ./group-data.XXXXXX)" || return 1
  export GROUP_DIR PORT=9501
  bash scripts/group.sh start > /dev/null
  "$BUILD/load" 127.0.0.1:9501,127.0.0.1:9502,127.0.0.1:9503 100 "$1" "$2"
  ok=$?
  sleep 1
  bash scripts/group.sh stop | sed 's/Stopped.*//'
  bash scripts/group.sh wipe > /dev/null
  return $ok
}

cat > "$OUT" <<END
# Results

Measured by \`scripts/results.sh\` on $(date +%Y-%m-%d).

- **Processor:** $CPU
- **System:** $SYSTEM
- **Setup:** clients and servers all on this one computer. The three servers of the group
  share one disk, so separate machines would give different numbers.
END

measure "Engine alone, one core, in memory" "$BUILD/bench_engine"
measure "One save to this disk" "$BUILD/bench_fsync" .
measure "One server, every request saved" bash scripts/load.sh 100 10000 10
measure "Group of three, every request on two disks" group_load 5000 10
measure "One server killed again and again" bash scripts/crash.sh "$KILLS"
measure "Group of three under attack" bash scripts/group_test.sh "$ATTACKS"

echo
if [ $FAILED = 0 ]; then echo "All passed. The results are in $OUT"; else echo "SOMETHING FAILED, see $OUT"; fi
exit $FAILED
