# Results

Measured by `scripts/results.sh` on 2027-01-01.

- **Processor:** Apple M3, 8 cores
- **System:** macOS 14.3
- **Setup:** clients and servers all on this one computer. The three servers of the group
  share one disk, so separate machines would give different numbers.

## Engine alone, one core, in memory

`./build/bench_engine`

```text
3000000 requests, 698593 trades, 1112 orders open
0.36 s, 8.27 million requests/s
snapshot: 28.4 MB in 14.4 ms
```

## One save to this disk

`./build/bench_fsync .`

```text
4 KB write + sync to disk, 1000 times
p50 3.006 ms, p99 4.888 ms, max 7.676 ms
```

## One server, every request saved

`bash scripts/load.sh 100 10000 10`

```text
New exchange in ./load-data.ueMwha/data.
Exchange is open on port 9100 with 100 users. Press Ctrl+C to stop.
100 clients, asked for 10000 requests/s for 10 s
answered 100000 of 100000, 9995 requests/s
35871 trades, 0 rejected (not counting cancels of closed orders)
delay in ms: p50 4.473  p90 5.717  p99 6.045  p99.9 8.628  max 10.441

Stopped after 100000 requests in 3433 disk writes (29.1 per write). All money rules hold.
```

## Group of three, every request on two disks

`group_load 5000 10`

```text
100 clients, asked for 5000 requests/s for 10 s
answered 50000 of 50000, 4993 requests/s
18290 trades, 0 rejected (not counting cancels of closed orders)
delay in ms: p50 25.726  p90 31.845  p99 36.463  p99.9 51.320  max 56.386
server 1: position 50001 state 875fcfd8970f462d
server 2: position 50001 state 875fcfd8970f462d
server 3: position 50001 state 875fcfd8970f462d
```

## One server killed again and again

`bash scripts/crash.sh 1000`

```text
  100 kills, 76200 requests confirmed
  200 kills, 150240 requests confirmed
  300 kills, 231990 requests confirmed
  400 kills, 319580 requests confirmed
  500 kills, 396820 requests confirmed
  600 kills, 480420 requests confirmed
  700 kills, 559500 requests confirmed
  800 kills, 638740 requests confirmed
  900 kills, 719720 requests confirmed
  1000 kills, 803730 requests confirmed
1000 kills while trading, 176 while starting
803730 requests confirmed, 264092 fills, 320000 old answers compared
PASSED: no confirmed request was lost or changed
```

## Group of three under attack

`bash scripts/group_test.sh 100`

```text
  25 attacks
  50 attacks
  75 attacks
  100 attacks
leader killed 52 times, follower 15, two at once 9, leader frozen 12, all three 12
571390 requests confirmed, 183560 fills, 27200 old answers compared
all three servers ended at position 609676 state 7740fe14e403cfd0
trading resumed after the leader died: half within 442 ms, slowest 632 ms
PASSED: no confirmed request was lost or changed
```
