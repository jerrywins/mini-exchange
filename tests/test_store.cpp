#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

#include "../raft/node.h"
#include "fake_disk.h"
#include "random_orders.h"

using namespace std;

const int USERS = 5;

static void add_users(Engine& e) {
    for (uint32_t u = 1; u <= USERS; u++) e.add_user(u, 5000000, vector<int64_t>(STOCKS, 300));
}

// One server on its own, fed with random batches.
struct Runner {
    Engine eng;
    Node node;
    Store& store;
    vector<Request>& log;  // everything ever handed to the disk, position i+1 at i
    uint64_t found = 0;    // last position on the disk when it was opened
    uint64_t sure = 0;     // last position a client could have a reply for

    Runner(Disk& d, uint64_t every, vector<Request>& l) : node(0, 1, d, every, false), store(node.store), log(l) {
        add_users(eng);
    }

    // False if the files are not usable or the disk fails, see `opened`.
    bool open(string& msg) {
        opened = node.open(eng, msg);
        if (!opened) return false;
        found = node.raft.last_index() - 1;  // without the new empty entry
        enough = found <= log.size();
        log.resize(found);
        log.push_back(Request());
        return settle();
    }

    bool settle() {
        vector<Msg> none;
        Applied a;
        node.begin(none);
        if (!node.save(none)) return false;
        while (node.next(a)) {
        }
        sure = eng.last_index();  // replies go out here
        return node.finish();
    }

    bool step(RandomOrders& gen) {
        int n = 1 + gen.pick(40);
        for (int i = 0; i < n; i++) {
            log.push_back(gen.next());
            node.propose(log.back());
        }
        return settle();
    }

    bool opened = false, enough = false;
};

static uint64_t hash_of(const vector<Request>& log, uint64_t n) {
    Engine e;
    add_users(e);
    vector<Event> out;
    for (uint64_t i = 0; i < n; i++) e.apply(i + 1, log[i], out);
    return e.hash();
}

// The power fails or the program is killed at a random moment, again and again, also
// during recovery.
TEST(Store, PowerLossNeverLosesAConfirmedOrder) {
    int runs = getenv("POWER_RUNS") ? atoi(getenv("POWER_RUNS")) : 1000;
    long fails = 0, kills = 0, torn = 0, lost_unconfirmed = 0;
    for (int seed = 1; seed <= runs; seed++) {
        FakeDisk disk(seed);
        RandomOrders gen(seed, USERS);
        vector<Request> log;
        uint64_t sure = 0;
        for (int life = 0; life < 8; life++) {
            disk.ops_left = gen.pick(life % 3 == 2 ? 6 : 60);
            Runner r(disk, 100, log);
            string msg;
            size_t tried = log.size();
            bool up = r.open(msg);
            if (r.opened) {
                ASSERT_GE(r.found, sure) << "confirmed orders lost, seed " << seed << " life " << life;
                ASSERT_TRUE(r.enough) << "seed " << seed;
                torn += r.store.dropped > 0;
                lost_unconfirmed += r.found < tried;
                sure = r.found;
            }
            if (up) {
                ASSERT_EQ(r.eng.hash(), hash_of(log, r.eng.last_index())) << "seed " << seed << " life " << life;
                while (r.step(gen)) {
                }
            }
            sure = max(sure, r.sure);
            // The only reason to stop is the power. Never "damaged file".
            ASSERT_FALSE(disk.power) << msg << ", seed " << seed << " life " << life;
            if (gen.pick(3) == 0) {
                disk.restart_program();
                kills++;
            } else {
                disk.restart();
                fails++;
            }
        }
    }
    cout << "  " << fails << " power failures, " << kills << " kills, " << torn << " half-written batches dropped, " << lost_unconfirmed
         << " times an unconfirmed order was lost (allowed)\n";
    EXPECT_GT(torn, 0);
}

// Fills a disk with some batches and a few snapshots.
static void fill(FakeDisk& disk, vector<Request>& log) {
    RandomOrders gen(9, USERS);
    Runner r(disk, 300, log);
    string msg;
    EXPECT_TRUE(r.open(msg)) << msg;
    while (r.eng.last_index() < 1000) EXPECT_TRUE(r.step(gen));
}

static vector<string> files(FakeDisk& disk, const string& kind) {
    vector<string> all, out;
    disk.list(all);
    for (const string& s : all) {
        if (s.compare(0, kind.size(), kind) == 0) out.push_back(s);
    }
    return out;
}

TEST(Store, CleansUpOldFiles) {
    FakeDisk disk(1);
    vector<Request> log;
    fill(disk, log);
    EXPECT_EQ(files(disk, "snap").size(), 2u);
    EXPECT_LE(files(disk, "log").size(), 3u);
    EXPECT_FALSE(files(disk, "log-00000000000000000001").size());
}

// If a server crashes before each snapshot is done, the log must not grow for ever.
TEST(Store, LongLogIsShortenedAtStart) {
    FakeDisk disk(1);
    vector<Request> log;
    RandomOrders gen(9, USERS);
    string msg;
    {
        Runner r(disk, 1000000, log);
        ASSERT_TRUE(r.open(msg));
        while (r.eng.last_index() < 1000) ASSERT_TRUE(r.step(gen));
    }
    Runner a(disk, 300, log), b(disk, 300, log);
    ASSERT_TRUE(a.open(msg)) << msg;
    EXPECT_GE(a.store.replayed, 1000u);
    ASSERT_TRUE(b.open(msg)) << msg;
    EXPECT_LE(b.store.replayed, 1u);
    EXPECT_EQ(b.eng.hash(), hash_of(log, b.eng.last_index()));
}

TEST(Store, DamagedSnapshotUsesTheOlderOne) {
    FakeDisk disk(1);
    vector<Request> log;
    fill(disk, log);
    string& data = disk.raw(files(disk, "snap").back());
    data[data.size() / 2] ^= 1;
    Runner r(disk, 300, log);
    string msg;
    ASSERT_TRUE(r.open(msg)) << msg;
    EXPECT_NE(r.store.warning, "");
    EXPECT_EQ(r.eng.hash(), hash_of(log, r.eng.last_index()));
    EXPECT_GT(r.eng.last_index(), 1000u);
}

TEST(Store, DamageInTheMiddleIsNotHidden) {
    for (int back = 1; back <= 2; back++) {  // the newest log, and one that is already finished
        FakeDisk disk(1);
        vector<Request> log;
        fill(disk, log);
        vector<string> snaps = files(disk, "snap");
        if (back == 2) disk.raw(snaps[1])[20] ^= 1;  // so the older log is needed
        vector<string> logs = files(disk, "log");
        disk.raw(logs[logs.size() - back])[60] ^= 1;
        Runner r(disk, 300, log);
        string msg;
        EXPECT_FALSE(r.open(msg));
        EXPECT_NE(msg.find("damaged"), string::npos) << msg;
    }
}

TEST(Store, MissingFilesAreNotHidden) {
    vector<Request> log;
    string msg;
    FakeDisk a(1);
    fill(a, log);
    for (const string& s : files(a, "snap")) a.remove(s);
    Runner x(a, 300, log);
    EXPECT_FALSE(x.open(msg));

    // The newer snapshot is damaged and the log it would need is gone.
    FakeDisk b(1);
    fill(b, log);
    b.raw(files(b, "snap")[1])[20] ^= 1;
    vector<string> logs = files(b, "log");
    ASSERT_EQ(logs.size(), 2u);
    b.remove(logs[0]);
    Runner y(b, 300, log);
    EXPECT_FALSE(y.open(msg));
}

static vector<Entry> entries(size_t n, uint64_t term) {
    Entry e;
    e.term = term;
    return vector<Entry>(n, e);
}

// A server with entries 1 to 150 from term 1 is too far behind. It gets a snapshot of
// position 100 from term 5. Its own entries were wrong.
struct Replaced {
    FakeDisk disk;
    string old_log;

    Replaced() : disk(1) {
        Engine e, state;
        add_users(e);
        add_users(state);
        Store s(disk, 1000000, false);
        Saved saved;
        string msg;
        EXPECT_TRUE(s.open(e, saved, msg));
        EXPECT_TRUE(s.append(1, entries(150, 1)));
        old_log = disk.raw(files(disk, "log")[0]);
        vector<Event> out;
        for (uint64_t i = 1; i <= 100; i++) state.apply(i, Request(), out);
        vector<char> buf;
        state.save(buf);
        Snap at;
        at.index = 100;
        at.term = 5;
        EXPECT_TRUE(s.install(at, buf));
        EXPECT_TRUE(s.append(101, entries(20, 5)));
    }

    Saved open() {
        Engine e;
        Store s(disk, 1000000, false);
        Saved saved;
        string msg;
        EXPECT_TRUE(s.open(e, saved, msg)) << msg;
        EXPECT_EQ(e.last_index(), 100u);
        EXPECT_EQ(saved.snap.term, 5u);
        return saved;
    }
};

// The simulator found this one: a deleted log file came back after a power cut, and
// the server then threw away the new entries as well.
TEST(Store, OldLogThatComesBackIsIgnored) {
    Replaced r;
    r.disk.bring_back("log-00000000000000000001", r.old_log);
    Saved s = r.open();
    ASSERT_EQ(s.entries.size(), 20u);
    EXPECT_EQ(s.entries[0].term, 5u);
}

// It stopped right after the snapshot was saved, before the new log was started.
TEST(Store, WrongLogUnderASnapshotIsDropped) {
    Replaced r;
    for (const string& x : files(r.disk, "log")) r.disk.remove(x);
    r.disk.bring_back("log-00000000000000000001", r.old_log);
    EXPECT_EQ(r.open().entries.size(), 0u);
    EXPECT_EQ(r.open().entries.size(), 0u);  // and it stays that way
}

// The same on real files, with the snapshot thread running.
TEST(Store, RealDiskRestart) {
    string dir = (filesystem::temp_directory_path() / ("mxtest-" + to_string(random_device()()))).string();
    RandomOrders gen(4, USERS);
    vector<Request> log;
    for (int life = 0; life < 4; life++) {
        RealDisk disk, second;
        string msg;
        ASSERT_TRUE(disk.open(dir, msg)) << msg;
        EXPECT_FALSE(second.open(dir, msg));  // two servers must not share it
        Engine eng;
        add_users(eng);
        Node node(0, 1, disk, 1000);
        ASSERT_TRUE(node.open(eng, msg)) << msg;
        ASSERT_EQ(node.raft.last_index(), log.size() + 1);
        log.push_back(Request());
        ASSERT_TRUE(node.settle());
        ASSERT_EQ(eng.hash(), hash_of(log, log.size()));
        for (int i = 0; i < 150; i++) {
            for (int k = 0; k < 30; k++) {
                log.push_back(gen.next());
                node.propose(log.back());
            }
            ASSERT_TRUE(node.settle());
        }
    }
    filesystem::remove_all(dir);
}
