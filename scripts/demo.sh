#!/bin/bash
# The demo: 100 clients trade, the leader is killed, trading goes on.
# usage: bash scripts/demo.sh        (about 25 seconds)
cd "$(dirname "$0")/.." || exit 1
B="${BUILD:-./build}"
export PORT="${PORT:-9401}"
GROUP_DIR="$(mktemp -d ./group-data.XXXXXX)" || exit 1
export GROUP_DIR
trap 'bash scripts/group.sh wipe > /dev/null' EXIT

echo "--- Three servers start"
bash scripts/group.sh start
sleep 1.5
bash scripts/group.sh leader
echo
echo "--- 100 clients send 5,000 requests a second"

attack() {
  sleep 6
  echo
  echo ">>> KILLING THE LEADER: $(bash scripts/group.sh kill leader)"
  echo
  sleep 6
  echo
  echo ">>> STARTING IT AGAIN:  $(bash scripts/group.sh start | grep started)"
  echo
}
attack &

A="127.0.0.1:$PORT,127.0.0.1:$((PORT + 1)),127.0.0.1:$((PORT + 2))"
"$B/load" "$A" 100 5000 18 live
OK=$?
wait
sleep 1
echo
echo "--- All servers stop. Their states must be equal"
END="$(bash scripts/group.sh stop | sed 's/Stopped.*//')"
echo "$END"
echo
if [ $OK = 0 ] && [ "$(echo "$END" | wc -l)" -eq 3 ] && [ "$(echo "$END" | cut -d: -f2 | sort -u | wc -l)" -eq 1 ]; then
  echo "Every request was answered, and all three servers agree."
else
  echo "SOMETHING IS WRONG"
  exit 1
fi
