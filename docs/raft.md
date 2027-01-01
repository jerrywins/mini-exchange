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
  simulated crashes the slowest change took 0.96 seconds.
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

### A bug the real group found

A restarted server sometimes stood still for up to two seconds. A new leader had sent it a
snapshot before the connection was open, so the snapshot was lost, but the leader believed it
was on its way and waited. Now a leader sends a snapshot only to a server it has heard from.
`Raft.SnapshotOnlyAfterAnAnswer` tests this. No order was ever at risk, but the group had one
server less to rely on during that time.

## Pre-vote

A server that was cut off keeps trying to become leader. In plain Raft its term grows each
time, and when it returns, that high term forces the healthy leader out. So a server first
asks: "would you vote for me?" The others say no while they hear from a working leader. Only
with a majority of yes does it raise its term. Nothing is promised in this step.

## The real group

`server/links.cpp` carries the messages over TCP and `server/server.cpp` runs the rounds. The
Raft code is the same as in the simulator.

`scripts/group_test.sh` starts three real programs and attacks them while clients trade: it
kills the leader, a follower, two at once or all three, and freezes the leader so that it wakes
up believing it still leads. Each client writes down its answers, asks again after every
reconnect and compares. At the end all three servers must have the same state.

## Known limits

- The number of servers is fixed. Changing it safely needs more of the paper (section 6).
- A server that lost its disk must not simply rejoin with an empty folder, because it has
  forgotten its votes.
- The links are not encrypted. Use them only inside a private network.
- One thread does the network, Raft and the disk. A disk that hangs for more than 0.3 seconds
  causes an election.
