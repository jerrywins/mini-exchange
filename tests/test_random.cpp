#include <gtest/gtest.h>

#include <cstdlib>
#include <string>

#include "../engine/engine.h"
#include "random_orders.h"
#include "slow_engine.h"

using namespace std;

const int USERS = 20;

// Set OPS to change the length, for example OPS=5000000 ./tests
static int ops() {
    const char* s = getenv("OPS");
    return s ? atoi(s) : 1000000;
}

static void fill_users(Engine& a, SlowEngine& b) {
    vector<int64_t> shares(STOCKS, 300);
    for (uint32_t u = 1; u <= USERS; u++) {
        ASSERT_TRUE(a.add_user(u, 5000000, shares));  // Rs 50,000: runs out now and then
        b.add_user(u, 5000000, shares);
    }
}

// Both engines must give exactly the same events for every request.
static void compare(uint64_t seed, int n, int check_every) {
    Engine fast;
    SlowEngine slow;
    fill_users(fast, slow);
    RandomOrders gen(seed, USERS);
    vector<Event> out;
    string msg;
    long seen[20] = {};
    long why[20] = {};

    for (int i = 1; i <= n; i++) {
        Request r = gen.next();
        ASSERT_TRUE(fast.apply(i, r, out));
        vector<Event> want = slow.apply(r);
        ASSERT_TRUE(out == want) << "different result, seed " << seed << " request " << i;
        if (i % check_every == 0) {
            ASSERT_TRUE(fast.check(msg)) << msg << ", seed " << seed << " request " << i;
        }
        for (const Event& e : out) {
            seen[e.kind]++;
            why[e.why]++;
        }
    }

    // Make sure the random requests really reached every case.
    for (int k = ACCEPTED; k <= ORDER; k++) EXPECT_GT(seen[k], 0) << "event kind " << k;
    for (int k = BAD_KIND; k <= NO_MATCH; k++) {
        if (k == OLD_ID && n < 100000) continue;  // needs a long run
        EXPECT_GT(why[k], 0) << "reason " << k;
    }
    EXPECT_GT(seen[FILLED] / 2, n / 10);   // most requests must do real work
    // Cancelling an already filled order is normal. Other rejects should be fewer.
    EXPECT_LT(seen[REJECTED] - why[NOT_OPEN], n / 4);
    cout << "  seed " << seed << ": " << n << " requests, " << seen[FILLED] / 2 << " trades, "
         << seen[REJECTED] << " rejects, " << fast.open_orders() << " orders open at the end\n";
}

TEST(Random, ManySeedsCheckEveryStep) {
    for (uint64_t seed = 1; seed <= 20; seed++) {
        compare(seed, 5000, 1);
        if (HasFatalFailure()) return;
    }
}

TEST(Random, LongRun) { compare(12345, ops(), 100); }

// Replaying the same requests gives the same state, also after save and load.
TEST(Random, ReplayAndSnapshotGiveSameState) {
    Engine a, b, c;
    SlowEngine unused;
    fill_users(a, unused);
    fill_users(b, unused);
    RandomOrders gen(7, USERS);
    vector<Request> log;
    for (int i = 0; i < 60000; i++) log.push_back(gen.next());

    vector<Event> x, y;
    vector<char> buf;
    for (size_t i = 0; i < log.size(); i++) {
        a.apply(i + 1, log[i], x);
        if (i == 40000) a.save(buf);
    }
    for (size_t i = 0; i < log.size(); i++) b.apply(i + 1, log[i], x);
    EXPECT_EQ(a.hash(), b.hash());

    // c starts from the snapshot, like a restarted server.
    ASSERT_TRUE(c.load(buf));
    EXPECT_EQ(c.last_index(), 40001u);
    for (size_t i = c.last_index(); i < log.size(); i++) c.apply(i + 1, log[i], y);
    EXPECT_EQ(a.hash(), c.hash());
}

TEST(Random, CutSnapshotIsRefused) {
    Engine a, b;
    SlowEngine unused;
    fill_users(a, unused);
    RandomOrders gen(3, USERS);
    vector<Event> out;
    for (int i = 1; i <= 300; i++) a.apply(i, gen.next(), out);
    vector<char> buf;
    a.save(buf);
    for (size_t n = 0; n < buf.size(); n += 101) {
        vector<char> part(buf.begin(), buf.begin() + n);
        ASSERT_FALSE(b.load(part)) << "accepted " << n << " of " << buf.size() << " bytes";
    }
    buf.push_back(0);
    EXPECT_FALSE(b.load(buf));  // extra bytes
    buf.pop_back();
    EXPECT_TRUE(b.load(buf));
    EXPECT_EQ(a.hash(), b.hash());
}
