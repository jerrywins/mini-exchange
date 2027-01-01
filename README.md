# Mini Stock Exchange

A stock exchange in C++20. Three servers keep the same orders, accounts and shares. When one of
them dies, trading goes on and **no confirmed order is lost**.

```text
Clients
   |  orders, each with its own id
   v
+---------------- Leader ----------------+
|  Gateway    TCP, rejects bad messages  |        Follower 1
|  Raft       copies each batch ------------------> saves it, answers
|  Disk log   saves the batch            |        Follower 2
|  Engine     once 2 of 3 have saved it  | -------> saves it, answers
+----------------------------------------+
   |  replies
   v
```

- **Matching:** limit and market orders, best price first, then earliest, with partial fills
- **Accounts:** cash and shares are reserved before an order enters the book. Money is counted
  in whole paise
- **Exactly once:** an order sent twice with the same id takes effect once
- **Crash recovery:** checksummed log, snapshots in the background
- **Replication:** Raft, written from the paper, tested in a simulator that can repeat any
  failure

Measured numbers with the hardware they came from: [docs/results.md](docs/results.md)

## Build and test

Works on Linux and Mac. Needs a C++20 compiler, CMake and git. The first build downloads
GoogleTest.

```
cmake -B build
cmake --build build -j
./build/tests
```

## See it survive

```
bash scripts/demo.sh
```

100 clients trade. After 6 seconds the leader is killed with `kill -9`, and later it returns.
At the end, all three servers must have the same state.

## Trade yourself

```
bash scripts/group.sh start
./build/client 127.0.0.1:9001,127.0.0.1:9002,127.0.0.1:9003 1 token-1
```

Open a second terminal with user 2 and `token-2`. Type `sell 0 10 101` in one and `buy 0 5 101`
in the other. Then, in a third terminal, kill the leader and keep trading:

```
bash scripts/group.sh kill leader
bash scripts/group.sh start
bash scripts/group.sh stop
```

One server without a group:

```
./build/make_accounts 200 > accounts.txt
./build/server accounts.txt 9000 data
./build/client 127.0.0.1:9000 1 token-1
```

## Measure and attack it

| Command | What it does |
|---|---|
| `bash scripts/results.sh` | Everything below, and writes `docs/results.md` (about 15 minutes) |
| `bash scripts/load.sh 100 10000 10` | One server, 100 clients, 10,000 requests/s, 10 seconds |
| `bash scripts/crash.sh 1000` | Kills one server 1,000 times during trading |
| `bash scripts/group_test.sh 100` | 100 attacks on a group of three |
| `RAFT_RUNS=1000 ./build/tests --gtest_filter=Raft.Chaos` | 1,000 simulated groups |

Find memory errors with `cmake -B build-san -DSAN=address,undefined`, and thread races with
`-DSAN=thread`.

## How it is tested

- **Rules:** a hand-written test for each trading rule.
- **Two engines:** random requests go to the real engine and to a slow, simple one. Every event
  must be equal, and all money rules are checked from scratch.
- **Simulator:** groups of 3 and 5 Raft servers with crashes, power cuts, lost, repeated and
  delayed messages, and network splits.
- **Fake disk:** loses power at random moments. `kill -9` cannot test that.
- **Real programs:** killed, frozen and restarted while clients trade. The clients write down
  every answer and check it again after each reconnect.
- **Load:** requests are sent on a fixed schedule, and time counts from when a request was due.
  Waiting for each reply would hide the worst delays.

## Read the code in this order

1. `engine/types.h`, then `tests/test_engine.cpp`: every trading rule as a short example
2. `engine/engine.cpp`: `apply`, `new_order`, `match`, `cancel`
3. `docs/storage.md`, then `storage/store.cpp`: `append`, `open`, `read_log`
4. `docs/raft.md`, then `raft/raft.cpp`: `campaign`, `on_vote_ask`, `on_append`, `advance_commit`
5. `tests/sim.h`: `round`, `make_trouble`, `check`
6. `docs/messages.md`, then `server/server.cpp`: `run`, `run_batch`, `finish_logins`
7. `client/client.cpp`: how `login` finds the leader

## Known limits

- Messages, login tokens and the links between servers are not encrypted.
- The number of servers in a group is fixed.
- While a snapshot is written, it competes with the log for the disk, so some replies are slower.
- Reused request ids return the first result only for the last 1,000 requests of a user.
- 10 made-up stocks, simulated money, no short selling, margin or opening auction.
