#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>

#include "../storage/store.h"
#include "fake_disk.h"
#include "random_orders.h"

using namespace std;

const int USERS = 5;

static void add_users(Engine& e) {
    for (uint32_t u = 1; u <= USERS; u++) e.add_user(u, 5000000, vector<int64_t>(STOCKS, 300));
}

// Sends random batches to an engine with a store.
struct Runner {
    Engine eng;
    Store store;
    vector<Request>& log;  // everything ever handed to the disk, position i+1 at i
    uint64_t sure = 0;     // last position a client could have a reply for

    Runner(Disk& d, uint64_t every, vector<Request>& l) : store(d, every, false), log(l) { add_users(eng); }

    bool step(RandomOrders& gen) {
        vector<Request> batch;
        int n = 1 + gen.pick(40);
        uint64_t first = eng.last_index() + 1;
        for (int i = 0; i < n; i++) batch.push_back(gen.next());
        log.resize(first - 1);  // unconfirmed requests that were lost
        log.insert(log.end(), batch.begin(), batch.end());
        if (!store.append(first, batch, 0)) return false;
        vector<Event> out;
        for (const Request& r : batch) eng.apply(eng.last_index() + 1, r, out);
        sure = eng.last_index();  // replies go out here
        return store.after_batch(eng);
    }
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
            bool up = r.store.open(r.eng, msg);
            if (up) {
                uint64_t got = r.eng.last_index();
                ASSERT_GE(got, sure) << "confirmed orders lost, seed " << seed << " life " << life;
                ASSERT_LE(got, log.size()) << "seed " << seed;
                ASSERT_EQ(r.eng.hash(), hash_of(log, got)) << "wrong state, seed " << seed << " life " << life;
                torn += r.store.dropped > 0;
                lost_unconfirmed += got < log.size();
                sure = got;
                while (r.step(gen)) {
                }
                sure = max(sure, r.sure);
            }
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
static uint64_t fill(FakeDisk& disk, vector<Request>& log) {
    RandomOrders gen(9, USERS);
    Runner r(disk, 300, log);
    string msg;
    EXPECT_TRUE(r.store.open(r.eng, msg)) << msg;
    while (r.eng.last_index() < 1000) EXPECT_TRUE(r.step(gen));
    return r.eng.hash();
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
        ASSERT_TRUE(r.store.open(r.eng, msg));
        while (r.eng.last_index() < 1000) ASSERT_TRUE(r.step(gen));
    }
    Runner a(disk, 300, log), b(disk, 300, log);
    ASSERT_TRUE(a.store.open(a.eng, msg)) << msg;
    EXPECT_GE(a.store.replayed, 1000u);
    ASSERT_TRUE(b.store.open(b.eng, msg)) << msg;
    EXPECT_EQ(b.store.replayed, 0u);
    EXPECT_EQ(a.eng.hash(), b.eng.hash());
}

TEST(Store, DamagedSnapshotUsesTheOlderOne) {
    FakeDisk disk(1);
    vector<Request> log;
    uint64_t want = fill(disk, log);
    string& data = disk.raw(files(disk, "snap").back());
    data[data.size() / 2] ^= 1;
    Runner r(disk, 300, log);
    string msg;
    ASSERT_TRUE(r.store.open(r.eng, msg)) << msg;
    EXPECT_NE(r.store.warning, "");
    EXPECT_EQ(r.eng.hash(), want);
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
        EXPECT_FALSE(r.store.open(r.eng, msg));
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
    EXPECT_FALSE(x.store.open(x.eng, msg));

    // The newer snapshot is damaged and the log it would need is gone.
    FakeDisk b(1);
    fill(b, log);
    b.raw(files(b, "snap")[1])[20] ^= 1;
    vector<string> logs = files(b, "log");
    ASSERT_EQ(logs.size(), 2u);
    b.remove(logs[0]);
    Runner y(b, 300, log);
    EXPECT_FALSE(y.store.open(y.eng, msg));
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
        Store store(disk, 1000);
        ASSERT_TRUE(store.open(eng, msg)) << msg;
        ASSERT_EQ(eng.last_index(), log.size());
        ASSERT_EQ(eng.hash(), hash_of(log, log.size()));
        vector<Event> out;
        for (int i = 0; i < 150; i++) {
            vector<Request> batch;
            for (int k = 0; k < 30; k++) batch.push_back(gen.next());
            ASSERT_TRUE(store.append(eng.last_index() + 1, batch, 0));
            for (const Request& r : batch) eng.apply(eng.last_index() + 1, r, out);
            log.insert(log.end(), batch.begin(), batch.end());
            ASSERT_TRUE(store.after_batch(eng));
        }
    }
    filesystem::remove_all(dir);
}
