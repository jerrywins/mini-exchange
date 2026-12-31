# Mini Stock Exchange

A small stock exchange in C++20. The goal is a three-server exchange that loses no confirmed
order when one server dies.

**Done so far:** a complete single server with a disk log, snapshots and crash recovery. The Raft
algorithm is finished and tested in a simulator.
**Next:** connect three real servers over the network.

## Build and test

Works on Linux and Mac. Needs a C++20 compiler, CMake and git. The first build downloads
GoogleTest.

```
cmake -B build
cmake --build build -j
./build/tests
```

## Try it

Start the exchange:

```
./build/make_accounts 200 > accounts.txt
./build/server accounts.txt 9000 data
```

Trade from two other terminals:

```
./build/client 127.0.0.1 9000 1 token-1
./build/client 127.0.0.1 9000 2 token-2
```

Type `sell 0 10 101` in one and `buy 0 5 101` in the other.

Stop the server with Ctrl+C, or kill it, and start it again: everything is still there.
To begin from zero, delete the `data` folder.

Load test with 100 clients, 10,000 requests a second, for 10 seconds:

```
bash scripts/load.sh 100 10000 10
```

Kill the server 1,000 times while clients trade (takes several minutes, try 50 first):

```
bash scripts/crash.sh 1000
```

## More checks

Find memory errors (use `-DSAN=thread` for thread races):

```
cmake -B build-san -DSAN=address,undefined
cmake --build build-san -j
./build-san/tests
```

Speed tests:

```
./build/bench_engine
./build/bench_fsync ~
```

## Read the code in this order

1. `engine/types.h`: requests, events and limits
2. `tests/test_engine.cpp`: every trading rule as a short example
3. `engine/engine.h`, then `engine/engine.cpp`: `apply`, `new_order`, `match`, `cancel`
4. `engine/state.cpp`: save, load and `check`, which tests all the money rules
5. `tests/slow_engine.h`: the simple second engine
6. `docs/messages.md`, then `server/message.cpp`: the network messages
7. `server/server.cpp`: `run` first, then `read_from`, `run_batch` and `finish_round`
8. `docs/storage.md`, then `storage/store.cpp`: `append`, `open`, `replay`, `start_snapshot`
9. `docs/raft.md`, then `raft/raft.cpp`: `campaign`, `on_vote_ask`, `on_append`, `advance_commit`
10. `tests/sim.h`: `round`, `make_trouble` and `check`
11. `client/load.cpp`: why time is measured from when a request was due

## How it is tested

- Hand-written tests for each trading rule.
- Random requests go to two engines written in different ways. Every event must be equal.
  The same seed always gives the same requests, so a failure can be repeated.
- All money rules are recalculated from scratch during the random tests.
- Replaying a log, or loading a snapshot and continuing, must give the same state hash.
- Network tests run a real server: 100 clients at once, broken and random bytes, reconnects,
  and a client that never reads.
- A simulator runs groups of 3 and 5 Raft servers through crashes, power cuts, lost messages
  and network splits. Any failure can be repeated from its seed.
- A fake disk loses power at random moments, and the real server is killed with `kill -9`.

## Known limits

- Raft is not connected to the network yet, so a broken disk still loses everything.
- Messages, including login tokens, are not encrypted.
- Order book is a sorted map with a list at each price. Simple first, faster later.
- While a snapshot is written, it competes with the log for the disk, so some replies are slower.
- Reused request ids return the first result only for the last 1,000 requests of a user.
