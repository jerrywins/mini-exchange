# How three servers agree

Read this next to Figure 2 of the paper: https://raft.github.io/raft.pdf

## The idea

One server is the leader. Clients send orders only to it. The leader puts each order in its
log and copies it to the others. Once 2 of 3 servers have saved it, it is **committed**: every
engine handles it, and the client gets its reply. Any 2 of 3 servers include at least one that
has the order, so it survives the loss of any one server.

## Three rules that keep it safe

1. **One vote per term.** Two leaders in one term would need a majority twice. The vote is
   saved to disk before it is sent, or a restarted server could vote again.
2. **No vote for a server that misses entries.** Every committed entry is on most servers, and
   a winner needs votes from most servers, so it must have all of them.
3. **Old entries are never committed on their own.** Only together with one from the current
   term (Figure 8). So a new leader starts with an empty entry.

## The code

| File | What it does |
|---|---|
| `raft/raft.cpp` | The algorithm. No network, disk, clock or threads |
| `raft/node.cpp` | Connects it to the disk and the engine |
| `tests/sim.h` | Runs a whole group with a fake network, disks and clock |

Each round, `Raft::take` returns two lists of messages. Copies for the followers go out at
once, while the leader saves its own copy. Votes and answers are promises, so they go out only
after saving.

A server without a group is a group of one. It is its own majority, so the same code runs.

## When something goes wrong

- **Leader dies:** a follower hears nothing for 300-600 ms and asks for votes. In 200
  simulated crashes the slowest change took 0.95 seconds.
- **Follower has wrong entries:** the leader finds the last place where both logs agree and
  sends everything after it. The follower writes the right entries after the wrong ones.
- **Follower is far behind:** it gets the newest snapshot instead of old entries.
- **Leader is cut off:** it cannot commit anything, and steps down after 0.6-1.2 seconds.

## The simulator

It loses, repeats, delays and reorders messages, splits the network, kills servers in the
middle of a disk write and cuts their power. After every step it checks that:

- there is at most one leader per term,
- all servers have the same request at the same position, and the same state,
- a client never gets two different answers to the same request,
- when the trouble ends, there is a leader, new orders work and all servers agree.

Everything comes from one seed:

```
RAFT_RUNS=1000 ./build/tests --gtest_filter=Raft.Chaos
SEED=125 ./build/tests --gtest_filter=Raft.Chaos       # repeat one run
```

### A bug it found

Seed 125 showed two servers with different orders at the same position. The algorithm was
right. The mistake was in reading the log files:

1. A server was too far behind, installed a snapshot and started a new log.
2. It deleted its old log files, but the power failed before that was safe on disk. One file
   came back.
3. After the restart it compared the snapshot with this old file, saw that they did not match
   and threw away the new entries too. Some were already committed.

Now the mark at the start of the new log makes the server ignore everything before it.
`Store.OldLogThatComesBackIsIgnored` tests this directly.

## Known limits

- The number of servers is fixed. Changing it safely needs more of the paper (section 6).
- A server that was cut off for a while forces a new election when it returns, so trading
  pauses for up to about a second. The "pre-vote" extension would avoid this.
- A server that lost its disk must not simply rejoin with an empty folder, because it has
  forgotten its votes.
