# How orders are kept safe

## The rule

A batch is on disk before anyone gets a reply to it. So a confirmed order survives a crash.

An order without a reply may or may not have been saved. The client sends it again with the
same id, and it takes effect once.

## Files

| File | Holds |
|---|---|
| `log-K` | Entries in batches. K counts the files |
| `snap-N` | The full state after position N |
| `vote` | The Raft term, and who got this server's vote |
| `lock` | Stops two servers from using the same folder |

Each batch starts with 32 bytes, lowest byte first: mark `MXB2` (4), checksum (4), body size
(4), first position (8), time (8), count (4). The checksum covers everything after itself. Each
entry has its Raft term (8) and the request (41).

Nothing in a log is ever edited. A batch that starts at position N replaces everything from N
on. An empty batch means: start over here and ignore everything before it.

## Why batches and not single orders

One disk sync covers a whole batch. While the disk is busy, new orders form the next batch.

It also makes damage easy to judge. The next batch is written only after the last one is safe:

- **The very last batch is broken:** it was cut off by a crash. Nobody had a reply. Drop it.
- **A broken batch has a good one after it:** confirmed orders are damaged. Refuse to start.

## Snapshots

Every 1,000,000 requests the server opens a new log file. A second thread then loads the last
snapshot, replays the finished log on top, and writes the new snapshot. Trading does not wait
for it. This works only because the engine is deterministic.

A snapshot is written as `snap.tmp`, synced and then renamed, so a half-written one is never
used. The newest two are kept, with the logs that the older one needs.

If a restart has to replay a long log, it saves a snapshot before trading starts. Without
this, a server that crashes again and again would have more to replay each time. The crash
test found that problem.

## Restart

1. Read the vote, then load the newest snapshot that is not damaged. This checks all money rules.
2. Read the log after it. A gap or damage in the middle stops the start.
3. Sync what was read, because it may not be safe on disk yet.
4. Raft finds out which of these entries are committed, and the engine handles those. A single
   server is its own majority, so for it that is all of them.

## If the disk reports an error

The server stops and does not answer the requests it could not save. Trying again could hide
lost data.

## Tests

- `tests/test_store.cpp` runs on a fake disk that loses power at a random moment, thousands of
  times. Unsynced data may vanish, stay in part or turn into zeros.
- `scripts/crash.sh` kills the real server with `kill -9` while clients trade.

## Known limits

- Damage to the very last batch looks the same as a batch cut off by a crash.
