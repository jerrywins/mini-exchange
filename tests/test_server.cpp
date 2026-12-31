#include <gtest/gtest.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <memory>
#include <random>
#include <thread>

#include "../client/client.h"
#include "../server/server.h"

using namespace std;

const int USERS = 100;

static Request limit(uint64_t id, uint8_t side, int64_t qty, int64_t price) {
    Request r;
    r.kind = NEW;
    r.id = id;
    r.side = side;
    r.qty = qty;
    r.price = price;
    return r;
}

static Request ask_balance(uint64_t id) {
    Request r;
    r.kind = BALANCE;
    r.id = id;
    return r;
}

// True if the server closed the connection. Just staying silent is not enough.
static bool was_closed(Client& c) {
    char tmp[4096];
    while (true) {
        ssize_t n = recv(c.fd(), tmp, sizeof(tmp), 0);
        if (n == 0) return true;
        if (n < 0) return errno == ECONNRESET;
    }
}

// Runs a real server on a free port in its own thread.
class ServerTest : public testing::Test {
protected:
    Engine eng;
    Tokens tokens;
    NoDisk disk;
    unique_ptr<Node> node;
    unique_ptr<Server> srv;
    atomic<bool> stop{false};
    thread th;
    int port = 0;

    void SetUp() override {
        for (uint32_t u = 1; u <= USERS; u++) {
            ASSERT_TRUE(eng.add_user(u, 1000000000, vector<int64_t>(STOCKS, 100000)));
            string t = token(u);
            t.resize(TOKEN_LEN, '\0');
            tokens[u] = t;
        }
        string msg;
        node.reset(new Node(0, 1, disk, UINT64_MAX));
        ASSERT_TRUE(node->open(eng, msg)) << msg;
        ASSERT_TRUE(node->settle());
        srv.reset(new Server(eng, tokens, *node));
        ASSERT_TRUE(srv->start("127.0.0.1", 0, msg)) << msg;
        port = srv->port();
        th = thread(&Server::run, srv.get(), cref(stop));
    }

    void TearDown() override {
        halt();
        string msg;
        EXPECT_TRUE(eng.check(msg)) << msg;
    }

    // After this the test may look at the engine.
    void halt() {
        stop = true;
        if (th.joinable()) th.join();
    }

    static string token(uint32_t u) { return "secret-" + to_string(u); }

    bool login(Client& c, uint32_t u) { return c.login("127.0.0.1", port, u, token(u)); }

    void expect_alive() {
        Client c;
        ASSERT_TRUE(login(c, USERS));
        vector<Event> ev;
        ASSERT_TRUE(c.ask(ask_balance(c.last_id() + 1), ev));
        EXPECT_EQ(ev[0].kind, CASH);
    }

    // The server must close the connection after these bytes.
    void expect_closed(Client& c, const string& bytes) {
        c.send(bytes);
        EXPECT_TRUE(was_closed(c));
        EXPECT_TRUE(srv_alive());
    }

    bool srv_alive() {
        Client c;
        return login(c, USERS);
    }
};

TEST_F(ServerTest, WorkedExampleOverTheNetwork) {
    Client a, b;
    vector<Event> ev;
    ASSERT_TRUE(login(a, 1));
    ASSERT_TRUE(login(b, 2));
    ASSERT_TRUE(a.ask(limit(1, SELL, 5, 10000), ev));
    ASSERT_TRUE(a.ask(limit(2, SELL, 10, 10100), ev));

    ASSERT_TRUE(b.ask(limit(1, BUY, 12, 10100), ev));
    ASSERT_EQ(ev.size(), 3u);
    EXPECT_EQ(ev[0].kind, ACCEPTED);
    EXPECT_EQ(ev[1].kind, FILLED);
    EXPECT_EQ(ev[1].qty, 5);
    EXPECT_EQ(ev[1].price, 10000);
    EXPECT_EQ(ev[2].qty, 7);
    EXPECT_EQ(ev[2].price, 10100);

    ASSERT_TRUE(b.ask(ask_balance(2), ev));
    EXPECT_EQ(ev[0].free, 1000000000 - 120700);
    EXPECT_EQ(ev[0].held, 0);

    // The seller is told without asking.
    Reply r;
    ASSERT_TRUE(a.read(r));
    EXPECT_EQ(r.type, FILLED);
    EXPECT_EQ(r.e.req, 0u);
    EXPECT_EQ(r.e.order, 1u);
    ASSERT_TRUE(a.read(r));
    EXPECT_EQ(r.e.order, 2u);
    EXPECT_EQ(r.e.left, 3);
}

TEST_F(ServerTest, WrongLoginIsRefused) {
    Client c;
    EXPECT_FALSE(c.login("127.0.0.1", port, 1, "wrong"));
    EXPECT_FALSE(c.login("127.0.0.1", port, 1, token(2)));
    EXPECT_FALSE(c.login("127.0.0.1", port, 9999, token(1)));
    EXPECT_TRUE(login(c, 1));
}

TEST_F(ServerTest, BrokenMessagesCloseTheConnection) {
    string order;
    put_request(order, limit(1, BUY, 1, 100));
    vector<string> bad;
    bad.push_back(string("\0\0\0\0", 4));             // length 0
    bad.push_back(string("\xff\xff\xff\xff", 4));     // 4 GB
    bad.push_back(string("\x01\x04\0\0", 4));         // 1025, just too long
    bad.push_back(string("\x01\0\0\0\x63", 5));       // unknown type 99
    bad.push_back(string("\x02\0\0\0\x01\x00", 6));   // new order with a short body
    bad.push_back(string("\x01\0\0\0\x0a", 5));       // empty login
    string login_again;
    put_login(login_again, 1, token(1));
    bad.push_back(login_again);

    for (const string& s : bad) {
        Client c;
        ASSERT_TRUE(login(c, 1));
        expect_closed(c, s);
    }
    Client c;  // an order before the login
    ASSERT_TRUE(c.open("127.0.0.1", port));
    expect_closed(c, order);
    halt();
    EXPECT_EQ(eng.last_index(), 1u);  // only the empty first entry
}

TEST_F(ServerTest, MessageCanArriveOneByteAtATime) {
    Client c;
    ASSERT_TRUE(login(c, 1));
    string s;
    put_request(s, limit(1, BUY, 3, 5000));
    put_request(s, ask_balance(2));
    for (char x : s) ASSERT_TRUE(c.send(string(1, x)));
    Reply r;
    ASSERT_TRUE(c.read(r));
    EXPECT_EQ(r.type, ACCEPTED);
    ASSERT_TRUE(c.read(r));
    EXPECT_EQ(r.type, MSG_DONE);
    ASSERT_TRUE(c.read(r));
    EXPECT_EQ(r.type, CASH);
    EXPECT_EQ(r.e.held, 15000);
}

TEST_F(ServerTest, RandomBytesDoNotCrashIt) {
    mt19937_64 rng(5);
    for (int i = 0; i < 300; i++) {
        Client c;
        // Every second one logs in first, then sends damaged orders.
        bool in = i % 2 == 0;
        if (in) {
            ASSERT_TRUE(login(c, 1 + rng() % 10));
        } else {
            ASSERT_TRUE(c.open("127.0.0.1", port));
        }
        string s;
        if (in) {
            for (int k = 0; k < 20; k++) put_request(s, limit(rng() % 1000, rng() % 3, rng() % 100, rng() % 20000));
            for (int k = 0; k < 3; k++) s[rng() % s.size()] = (char)rng();
        } else {
            size_t n = rng() % 3000;
            for (size_t k = 0; k < n; k++) s.push_back((char)rng());
        }
        c.send(s);  // may fail if the server has closed already
    }
    expect_alive();
}

TEST_F(ServerTest, ResendAfterReconnectTakesEffectOnce) {
    vector<Event> ev;
    {
        Client c;
        ASSERT_TRUE(login(c, 1));
        ASSERT_TRUE(c.ask(limit(1, BUY, 10, 10000), ev));
    }
    Client c;
    ASSERT_TRUE(login(c, 1));
    EXPECT_EQ(c.last_id(), 1u);
    ASSERT_TRUE(c.ask(limit(1, BUY, 10, 10000), ev));
    ASSERT_EQ(ev.size(), 1u);
    EXPECT_EQ(ev[0].kind, ACCEPTED);
    ASSERT_TRUE(c.ask(ask_balance(2), ev));
    EXPECT_EQ(ev[0].held, 100000);
}

TEST_F(ServerTest, NewLoginReplacesTheOldOne) {
    Client a, b;
    ASSERT_TRUE(login(a, 1));
    ASSERT_TRUE(login(b, 1));
    EXPECT_TRUE(was_closed(a));
    vector<Event> ev;
    EXPECT_TRUE(b.ask(ask_balance(1), ev));
}

// A client that sends but never reads must not block or fill up the server.
TEST_F(ServerTest, ClientThatNeverReadsDoesNotBlockOthers) {
    Client slow;
    ASSERT_TRUE(login(slow, 1));
    timeval t = {};
    t.tv_usec = 300000;
    setsockopt(slow.fd(), SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
    string s;
    for (uint64_t i = 1; i <= 1000; i++) put_request(s, ask_balance(i));
    bool stuck = false;
    for (int i = 0; i < 20000 && !stuck; i++) stuck = !slow.send(s);
    EXPECT_TRUE(stuck);  // the server stopped reading from it
    expect_alive();
}

// Ten threads with ten clients each. Everyone sends many orders before reading.
static void trade(int port, uint32_t first, atomic<int>* good) {
    mt19937_64 rng(first);
    vector<unique_ptr<Client>> cs;
    for (uint32_t i = 0; i < 10; i++) {
        cs.push_back(unique_ptr<Client>(new Client));
        if (!cs[i]->login("127.0.0.1", port, first + i, "secret-" + to_string(first + i))) return;
    }
    for (int round = 0; round < 10; round++) {
        for (auto& c : cs) {
            string s;
            for (int k = 1; k <= 50; k++) {
                Request r = limit(round * 50 + k, rng() % 2, 1 + rng() % 20, 9950 + rng() % 100);
                r.stock = (uint16_t)(rng() % STOCKS);
                put_request(s, r);
            }
            if (!c->send(s)) return;
        }
        for (auto& c : cs) {
            // Replies must come in the order the requests were sent.
            for (uint64_t want = round * 50 + 1; want <= (uint64_t)round * 50 + 50;) {
                Reply r;
                if (!c->read(r)) return;
                if (r.type != MSG_DONE) continue;
                if (r.id != want) return;
                want++;
            }
        }
    }
    *good += 10;
}

TEST_F(ServerTest, HundredClientsTradeAtOnce) {
    atomic<int> good{0};
    vector<thread> ts;
    for (uint32_t i = 0; i < 10; i++) ts.push_back(thread(trade, port, 1 + i * 10, &good));
    for (thread& t : ts) t.join();
    EXPECT_EQ(good, 100);
    halt();
    EXPECT_EQ(eng.last_index(), 1 + 100u * 500u);  // nothing lost, nothing twice
}

TEST(Message, EventsSurviveTheTrip) {
    for (uint8_t k = ACCEPTED; k <= ORDER; k++) {
        Event e;
        e.kind = k;
        e.req = 0x1122334455667788ULL;
        if (k != CASH && k != SHARES) e.order = 7;
        if (k == REJECTED || k == CANCELLED) e.why = NO_CASH;
        if (k == CANCELLED) e.qty = 5;
        if (k == SHARES) e.stock = 9;
        if (k == CASH || k == SHARES) {
            e.free = MAX_TOTAL;
            e.held = 3;
        }
        if (k == ACCEPTED || k == FILLED || k == ORDER) {
            e.stock = 300;
            e.side = SELL;
            e.price = MAX_PRICE;
            e.qty = MAX_QTY;
            e.left = k == ACCEPTED ? MAX_QTY : 4;
        }
        if (k == ORDER) {
            e.filled = 6;
            e.value = 1000;
        }
        string s;
        put_event(s, e);
        Frame f;
        Reply r;
        ASSERT_EQ(next_frame(s, 0, f), GOT_ONE);
        EXPECT_EQ(f.total, s.size());
        ASSERT_TRUE(get_reply(f, r)) << (int)k;
        EXPECT_TRUE(r.e == e) << (int)k;
        for (size_t n = 0; n < s.size(); n++) ASSERT_EQ(next_frame(s.substr(0, n), 0, f), GOT_MORE);
    }
}

TEST(Message, RequestsSurviveTheTrip) {
    for (uint8_t k = NEW; k <= STATUS; k++) {
        Request r;
        r.kind = k;
        r.id = 99;
        if (k == CANCEL || k == STATUS) r.target = UINT64_MAX;
        if (k == NEW) {
            r.stock = 4;
            r.side = SELL;
            r.type = MARKET;
            r.price = -1;
            r.qty = 1234567;
        }
        string s;
        put_request(s, r);
        Frame f;
        Request x;
        ASSERT_EQ(next_frame(s, 0, f), GOT_ONE);
        ASSERT_TRUE(get_request(f, x));
        EXPECT_EQ(x.kind, r.kind);
        EXPECT_EQ(x.id, r.id);
        EXPECT_EQ(x.target, r.target);
        EXPECT_EQ(x.stock, r.stock);
        EXPECT_EQ(x.side, r.side);
        EXPECT_EQ(x.type, r.type);
        EXPECT_EQ(x.price, r.price);
        EXPECT_EQ(x.qty, r.qty);
    }
}
