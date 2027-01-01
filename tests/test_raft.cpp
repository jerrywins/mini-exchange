#include <gtest/gtest.h>

#include <cstdlib>

#include "sim.h"

using namespace std;

static int wait_for_leader(Sim& s, int not_this = -1) {
    for (int t = 0; t < 1000 && s.error.empty(); t++) {
        s.run(1);
        int l = s.leader();
        if (l >= 0 && l != not_this) return l;
    }
    return -1;
}

TEST(Raft, ElectsALeaderAndCopiesOrders) {
    Sim s(3, 1, 1000000);
    ASSERT_GE(wait_for_leader(s), 0) << s.error;
    s.run(500);
    EXPECT_GT(s.agreed(), 500u);
    EXPECT_EQ(s.elections, 1);  // nobody disturbs a healthy leader
    s.expect_recovery();
    EXPECT_EQ(s.error, "");
}

TEST(Raft, NewLeaderWithinTwoSeconds) {
    int worst = 0;
    for (uint64_t seed = 1; seed <= 200; seed++) {
        Sim s(3, seed, 1000000);
        int old = wait_for_leader(s);
        ASSERT_GE(old, 0);
        s.run(50);
        s.crash(old, true);
        s.stay_down(old, 100000);
        int ticks = 0;
        while (s.leader() < 0 && ticks < 1000) {
            s.run(1);
            ticks++;
        }
        ASSERT_EQ(s.error, "") << "seed " << seed;
        worst = max(worst, ticks);
    }
    cout << "  slowest of 200: " << worst * 10 << " ms\n";
    EXPECT_LE(worst, 200);
}

TEST(Raft, NothingIsConfirmedWithoutAMajority) {
    Sim s(3, 3, 1000000);
    int l = wait_for_leader(s);
    s.run(50);
    for (int i = 0; i < 3; i++) {
        if (i == l) continue;
        s.crash(i, true);
        s.stay_down(i, 100000);
    }
    s.run(5);
    uint64_t had = s.agreed();
    s.run(500);
    EXPECT_EQ(s.agreed(), had);
    EXPECT_EQ(s.leader(), -1);  // it stepped down, so clients look elsewhere
    s.heal();
    s.expect_recovery();
    EXPECT_EQ(s.error, "");
}

// The old leader is cut off but still running. It must not confirm anything.
TEST(Raft, CutOffLeaderIsReplaced) {
    Sim s(3, 4, 1000000);
    int old = wait_for_leader(s);
    s.run(50);
    s.isolate(old, true);
    int fresh = wait_for_leader(s, old);
    ASSERT_GE(fresh, 0) << s.error;
    uint64_t at = s.position(old);
    s.run(300);
    EXPECT_LE(s.position(old), at + 10);
    EXPECT_GT(s.position(fresh), at + 300);
    s.heal();
    s.expect_recovery();
    EXPECT_EQ(s.error, "");
}

// A server that comes back must not push out a leader that works.
TEST(Raft, ReturningServerDoesNotDisturb) {
    for (uint64_t seed = 1; seed <= 50; seed++) {
        Sim s(3, seed, 1000000);
        int l = wait_for_leader(s);
        s.sending = false;  // so it misses nothing, and only the working leader is a reason to say no
        s.run(20);
        s.isolate((l + 1) % 3, true);
        s.run(500);
        s.isolate((l + 1) % 3, false);
        s.run(200);
        ASSERT_EQ(s.elections, 1) << "seed " << seed;
        ASSERT_EQ(s.leader(), l);
        s.expect_recovery();
        ASSERT_EQ(s.error, "");
    }
}

TEST(Raft, ServerThatWasAwayLongGetsASnapshot) {
    Sim s(3, 5, 200);
    int l = wait_for_leader(s);
    int away = (l + 1) % 3;
    s.crash(away, true);
    s.stay_down(away, 1500);
    s.run(1400);
    EXPECT_EQ(s.snaps_sent, 0);
    s.run(600);
    EXPECT_GT(s.snaps_sent, 0);
    EXPECT_LE(s.snaps_sent, 3);
    s.expect_recovery();
    EXPECT_EQ(s.error, "");
}

// The snapshot must come at once, not after a timer from an earlier lost one.
TEST(Raft, ReturningServerCatchesUpQuickly) {
    for (uint64_t seed = 1; seed <= 30; seed++) {
        Sim s(3, seed, 200);
        int l = wait_for_leader(s);
        int away = (l + 1) % 3;
        s.crash(away, true);
        s.stay_down(away, 1000 + (long)seed * 7);
        s.run(1000 + (int)seed * 7);
        s.run(60);  // 0.6 seconds
        ASSERT_EQ(s.error, "");
        ASSERT_GT(s.position(away) + 60, s.agreed()) << "seed " << seed;
    }
}

// Makes server 0 of 3 the leader, with two old entries that are not committed.
static void make_leader(Raft& r) {
    Saved s;
    s.term = 2;
    s.entries.resize(2);
    s.entries[0].term = 1;
    s.entries[1].term = 2;
    r.start(s);
    Work w;
    Msg m;
    m.from = 1;
    m.to = 0;
    m.ok = true;
    for (int i = 0; i < 100; i++) r.tick();  // until it wants to become leader
    m.kind = PRE_ANSWER;
    m.term = 3;
    r.step(m);
    ASSERT_EQ(r.term(), 3u);
    m.kind = VOTE_ANSWER;
    r.step(m);
    r.take(w);
    r.saved();
}

static Msg copied(const Raft& r, uint64_t index) {
    Msg m;
    m.kind = APPEND_ANSWER;
    m.from = 1;
    m.to = 0;
    m.term = r.term();
    m.ok = true;
    m.index = index;
    return m;
}

// A snapshot sent before the connection is open gets lost, and the server then waits for
// the next one. So the leader sends it only to a server that has answered.
TEST(Raft, SnapshotOnlyAfterAnAnswer) {
    Raft r(0, 3, 1);
    make_leader(r);
    r.step(copied(r, 3));  // server 1 has everything, server 2 is silent
    // So many that the leader stops sending to the silent one.
    for (int i = 0; i < 30000; i++) r.propose(Request());
    Work w;
    r.take(w);
    r.saved();
    r.step(copied(r, r.last_index()));
    Snap s;
    s.index = 29000;
    s.term = r.term();
    r.have_snap(s, 28900);
    for (int i = 0; i < 20; i++) {
        r.tick();
        r.take(w);
        for (const Msg& m : w.now) EXPECT_NE(m.kind, SNAP);
    }
    Msg no = copied(r, 0);
    no.from = 2;
    no.ok = false;
    no.hint = 1;
    r.step(no);
    r.take(w);
    int snaps = 0;
    for (const Msg& m : w.now) snaps += m.kind == SNAP && m.to == 2;
    EXPECT_EQ(snaps, 1);
}

TEST(Raft, NoPreVoteWhileALeaderWorks) {
    Raft r(0, 3, 1);
    Saved s;
    s.term = 3;
    r.start(s);
    Msg beat;
    beat.kind = APPEND;
    beat.from = 1;
    beat.to = 0;
    beat.term = 3;
    r.step(beat);
    Msg ask;
    ask.kind = PRE_ASK;
    ask.from = 2;
    ask.to = 0;
    ask.term = 4;
    Work w;
    r.step(ask);
    r.take(w);
    EXPECT_FALSE(w.after.back().ok);
    EXPECT_EQ(r.term(), 3u);
    for (int i = 0; i < 2 * ELECTION_TICKS; i++) r.tick();  // the leader is gone
    r.step(ask);
    r.take(w);
    EXPECT_TRUE(w.after.back().ok);
    EXPECT_EQ(r.term(), 3u);  // still nothing promised
}

// Figure 8 of the paper. An entry from an older term can still be replaced, even when
// most servers have it. It is only safe together with an entry from the current term.
TEST(Raft, OldEntriesAreNotCommittedOnTheirOwn) {
    Raft r(0, 3, 1);
    make_leader(r);
    ASSERT_TRUE(r.is_leader());
    ASSERT_EQ(r.last_index(), 3u);  // two old ones and the empty one
    r.step(copied(r, 2));
    EXPECT_EQ(r.committed(), 0u);
    EXPECT_FALSE(r.is_ready());
    r.step(copied(r, 3));
    EXPECT_EQ(r.committed(), 3u);
    EXPECT_TRUE(r.is_ready());
}

TEST(Raft, MessagesFromOldTermsChangeNothing) {
    Raft r(0, 3, 1);
    Saved s;
    s.term = 5;
    s.entries.resize(2);
    s.entries[0].term = s.entries[1].term = 5;
    r.start(s);
    Msg m;
    m.kind = APPEND;
    m.from = 2;
    m.to = 0;
    m.term = 4;  // a leader that was replaced long ago
    m.commit = 1;
    m.entries.resize(1);
    m.entries[0].term = 4;
    r.step(m);
    EXPECT_EQ(r.last_index(), 2u);
    EXPECT_EQ(r.term_at(1), 5u);
    EXPECT_EQ(r.committed(), 0u);
    EXPECT_EQ(r.leader(), -1);
    Work w;
    r.take(w);
    ASSERT_EQ(w.after.size(), 1u);
    EXPECT_FALSE(w.after[0].ok);
    EXPECT_EQ(w.after[0].term, 5u);  // so the old leader steps down
}

// The main test: everything goes wrong at once, for many seeds.
// Repeat one failure with: SEED=123 ./build/tests --gtest_filter=Raft.Chaos
TEST(Raft, Chaos) {
    int runs = getenv("RAFT_RUNS") ? atoi(getenv("RAFT_RUNS")) : 60;
    uint64_t first = getenv("SEED") ? strtoull(getenv("SEED"), nullptr, 10) : 1;
    if (getenv("SEED") && !getenv("RAFT_RUNS")) runs = 1;
    long crashes = 0, splits = 0, elections = 0, snaps = 0, replies = 0, agreed = 0;
    for (uint64_t seed = first; seed < first + (uint64_t)runs; seed++) {
        mt19937_64 rng(seed);
        Sim s(seed % 4 == 0 ? 5 : 3, seed, 40 + rng() % 200);
        s.trouble.drop = (int)(rng() % 25);
        s.trouble.repeat = (int)(rng() % 20);
        s.trouble.max_delay = 1 + (int)(rng() % 15);
        s.trouble.crash = (int)(rng() % 150);
        s.trouble.split = (int)(rng() % 150);
        s.run(3000);  // 30 seconds
        if (s.error.empty()) {
            s.heal();
            s.expect_recovery();
        }
        ASSERT_EQ(s.error, "") << "repeat it with SEED=" << seed;
        crashes += s.crashes;
        splits += s.splits;
        elections += s.elections;
        snaps += s.snaps_sent;
        replies += s.replies;
        agreed += (long)s.agreed();
    }
    cout << "  " << runs << " groups: " << crashes << " crashes, " << splits << " network splits, " << elections
         << " elections, " << snaps << " snapshots sent, " << agreed << " requests agreed, " << replies << " answered\n";
}
