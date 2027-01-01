#!/bin/bash
# A group of three servers on this computer, to play with.
#
#   bash scripts/group.sh start        start all three
#   bash scripts/group.sh leader       who leads now?
#   bash scripts/group.sh kill 2       kill server 2 with kill -9 (or: kill leader)
#   bash scripts/group.sh start 2      start it again
#   bash scripts/group.sh stop         stop all, and show that their states are equal
#   bash scripts/group.sh wipe         delete everything
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
D="${GROUP_DIR:-./group-data}"
P="${PORT:-9001}"

setup() {
  [ -f "$D/group.txt" ] && return
  mkdir -p "$D" || exit 1
  "$B/make_accounts" 200 > "$D/accounts.txt" || exit 1
  {
    echo "secret $(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')"
    for i in 0 1 2; do echo "server 127.0.0.1 $((P + i)) $((P + 100 + i))"; done
  } > "$D/group.txt"
  chmod 600 "$D/group.txt"
}

running() { [ -s "$D/$1.pid" ] && kill -0 "$(cat "$D/$1.pid")" 2>/dev/null; }

start_one() {
  if running "$1"; then echo "Server $1 is already running."; return; fi
  "$B/server" "$D/accounts.txt" group "$D/group.txt" "$1" "$D/data-$1" >> "$D/server-$1.txt" 2>&1 &
  echo $! > "$D/$1.pid"
  disown
  echo "Server $1 started."
}

# The running server that became leader in the highest term.
leader() {
  best=0; who=""
  for i in 1 2 3; do
    running $i || continue
    t=$(grep -o 'now the leader (term [0-9]*' "$D/server-$i.txt" 2>/dev/null | tail -1 | grep -o '[0-9]*$')
    if [ "${t:-0}" -gt "$best" ]; then best=$t; who=$i; fi
  done
  echo "$who"
}

case "$1" in
  start)
    setup
    case "$2" in
      "") for i in 1 2 3; do start_one $i; done ;;
      1|2|3) start_one "$2" ;;
      *) echo "The servers are 1, 2 and 3."; exit 1 ;;
    esac ;;
  leader)
    L=$(leader)
    if [ -n "$L" ]; then echo "Server $L leads."; else echo "No leader yet."; fi ;;
  kill)
    N="$2"
    [ "$N" = leader ] && N=$(leader)
    if [ -z "$N" ] || ! running "$N"; then echo "Which one? 1, 2, 3 or leader. It must be running."; exit 1; fi
    kill -9 "$(cat "$D/$N.pid")"
    : > "$D/$N.pid"
    echo "Server $N was killed with kill -9." ;;
  stop)
    was=""
    for i in 1 2 3; do running $i && kill "$(cat "$D/$i.pid")" && was="$was $i"; done
    sleep 1
    for i in $was; do
      echo "server $i: $(grep '^position' "$D/server-$i.txt" | tail -1)"
      : > "$D/$i.pid"
    done ;;
  wipe)
    if [ ! -f "$D/group.txt" ]; then echo "There is no group in $D."; exit 1; fi
    for i in 1 2 3; do running $i && kill -9 "$(cat "$D/$i.pid")"; done
    rm -rf "${D:?}/"
    echo "Deleted $D." ;;
  *)
    sed -n '2,9p' "$0" ;;
esac
