#include <gtest/gtest.h>
#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <random>
#include <thread>

#include "../client/client.h"
#include "../server/server.h"

using namespace std;

// Three real servers in one program, each in its own thread. They save nothing, so a
// stopped one does not come back. tools/group_test.cpp tests that with real programs.
class GroupTest : public testing::Test {
protected:
    struct One {
        Engine eng;
        Tokens tokens;
        NoDisk disk;
        unique_ptr<Node> node;
        unique_ptr<Server> srv;
        atomic<bool> stop{false};
        thread th;
    };
    One all[3];
    Group g;

    void SetUp() override {
        g.secret = "a-secret-for-tests";
        int base = 10000 + (int)(random_device{}() % 20000);
        for (int i = 0; i < 3; i++) {
            Address a;
            a.host = "127.0.0.1";
            a.port = base + i;
            a.link = base + 10 + i;
            g.servers.push_back(a);
        }
    }

    void start(int i, const Group& mine, int64_t cash = 1000000) {
        One& s = all[i];
        for (uint32_t u = 1; u <= 3; u++) {
            ASSERT_TRUE(s.eng.add_user(u, cash, vector<int64_t>(STOCKS, 100)));
            string t = "token-" + to_string(u);
            t.resize(TOKEN_LEN, '\0');
            s.tokens[u] = t;
        }
        uint64_t print = s.eng.hash();
        string msg;
        s.node.reset(new Node(i, 3, s.disk, UINT64_MAX, false, (uint64_t)i + 1));
        ASSERT_TRUE(s.node->open(s.eng, msg)) << msg;
        s.srv.reset(new Server(s.eng, s.tokens, *s.node));
        ASSERT_TRUE(s.srv->join(mine, i, print, msg)) << msg;
        ASSERT_TRUE(s.srv->start(mine.servers[i].host, mine.servers[i].port, msg)) << msg;
        s.th = thread(&Server::run, s.srv.get(), cref(s.stop));
    }

    void halt(int i) {
        all[i].stop = true;
        if (all[i].th.joinable()) all[i].th.join();
        all[i].srv.reset();  // closes its sockets
    }

    void TearDown() override {
        for (int i = 0; i < 3; i++) halt(i);
    }

    static Request buy(uint64_t id) {
        Request r;
        r.kind = NEW;
        r.id = id;
        r.price = 100;
        r.qty = 1;
        return r;
    }
};

TEST_F(GroupTest, ClientSurvivesTheLeader) {
    for (int i = 0; i < 3; i++) start(i, g);
    Client c;
    int leader = 0;
    vector<Event> first, again;
    ASSERT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    ASSERT_TRUE(c.ask(buy(1), first));
    int old = leader;
    halt(old);
    EXPECT_FALSE(c.ask(buy(2), again));
    ASSERT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    EXPECT_NE(leader, old);
    EXPECT_GE(c.last_id(), 1u);
    ASSERT_TRUE(c.ask(buy(1), again));  // the new leader knows the first answer
    EXPECT_TRUE(first == again);
    ASSERT_TRUE(c.ask(buy(2), again));
    EXPECT_EQ(again[0].kind, ACCEPTED);
}

// Without a majority the leader must let its clients go, not keep them waiting.
TEST_F(GroupTest, LeaderWithoutMajoritySendsClientsAway) {
    for (int i = 0; i < 3; i++) start(i, g);
    Client c;
    int leader = 0;
    ASSERT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    for (int i = 0; i < 3; i++) {
        if (i != leader) halt(i);
    }
    ASSERT_TRUE(c.send(buy(1)));
    Reply r;
    ASSERT_TRUE(c.read(r));
    EXPECT_EQ(r.type, MSG_NOT_LEADER);
    EXPECT_FALSE(c.read(r));
}

TEST_F(GroupTest, FollowersSendClientsToTheLeader) {
    for (int i = 0; i < 3; i++) start(i, g);
    Client c;
    int leader = 0;
    ASSERT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    for (int i = 0; i < 3; i++) {
        Client d;
        EXPECT_EQ(d.login("127.0.0.1", g.servers[i].port, 2, "token-2"), i == leader);
    }
    Client e;
    EXPECT_FALSE(e.login(g.servers, leader, 1, "wrong", 5000));
    EXPECT_TRUE(e.refused());
}

TEST_F(GroupTest, ServerWithAnotherSecretIsTurnedAway) {
    Group other = g;
    other.secret = "a-secret-for-tesst";
    start(0, g);
    start(1, other);
    Client c;
    int leader = 0;
    EXPECT_FALSE(c.login(g.servers, leader, 1, "token-1", 1500));
    start(2, g);  // now two servers agree
    EXPECT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    EXPECT_NE(leader, 1);
}

TEST_F(GroupTest, ServerWithOtherAccountsIsTurnedAway) {
    start(0, g);
    start(1, g, 999);
    Client c;
    int leader = 0;
    EXPECT_FALSE(c.login(g.servers, leader, 1, "token-1", 1500));
}

TEST_F(GroupTest, GarbageOnTheLinkPort) {
    for (int i = 0; i < 3; i++) start(i, g);
    mt19937_64 rng(1);
    for (int k = 0; k < 200; k++) {
        Client c;
        ASSERT_TRUE(c.open("127.0.0.1", g.servers[rng() % 3].link));
        string s;
        size_t n = 4 + rng() % 400;
        for (size_t i = 0; i < n; i++) s.push_back((char)rng());
        if (k % 2) {  // a length that looks right
            s[0] = 40;
            s[1] = s[2] = s[3] = 0;
        }
        c.send(s);
    }
    Client c;
    int leader = 0;
    vector<Event> ev;
    ASSERT_TRUE(c.login(g.servers, leader, 1, "token-1", 5000));
    EXPECT_TRUE(c.ask(buy(1), ev));
}

TEST(Links, MessagesSurviveTheTrip) {
    Msg m;
    m.kind = SNAP;
    m.from = 2;
    m.to = 1;
    m.term = 1;
    m.index = 2;
    m.log_term = 3;
    m.commit = 4;
    m.ok = true;
    m.hint = UINT64_MAX;
    m.entries.resize(3);
    m.entries[2].term = 9;
    m.entries[2].r.qty = -7;
    m.entries[2].r.user = UINT32_MAX;
    m.snap = string("ab\0cd", 5);
    string s;
    put_msg(s, m);
    Msg x;
    ASSERT_TRUE(get_msg(s.data() + 4, s.size() - 4, x));
    EXPECT_EQ(x.kind, m.kind);
    EXPECT_EQ(x.from, 2);
    EXPECT_EQ(x.to, 1);
    EXPECT_EQ(x.term, 1u);
    EXPECT_EQ(x.index, 2u);
    EXPECT_EQ(x.log_term, 3u);
    EXPECT_EQ(x.commit, 4u);
    EXPECT_TRUE(x.ok);
    EXPECT_EQ(x.hint, UINT64_MAX);
    ASSERT_EQ(x.entries.size(), 3u);
    EXPECT_EQ(x.entries[2].term, 9u);
    EXPECT_EQ(x.entries[2].r.qty, -7);
    EXPECT_EQ(x.entries[2].r.user, UINT32_MAX);
    EXPECT_EQ(x.snap, m.snap);
    for (size_t n = 0; n < s.size() - 9; n++) {
        Msg y;
        EXPECT_FALSE(get_msg(s.data() + 4, n, y)) << n;  // cut off
    }
}
