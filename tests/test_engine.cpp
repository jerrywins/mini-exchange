#include <gtest/gtest.h>

#include <string>

#include "../engine/engine.h"

using namespace std;

// Users 1, 2 and 3 start with Rs 10,000 and 100 shares of stocks 0 and 1.
class EngineTest : public testing::Test {
protected:
    Engine eng;
    uint64_t idx = 0;
    uint64_t ids[10] = {};
    vector<Event> out;

    void SetUp() override {
        for (uint32_t u = 1; u <= 3; u++) ASSERT_TRUE(eng.add_user(u, rs(10000), {100, 100}));
    }

    // Every test ends with a check of all the money rules.
    void TearDown() override {
        string msg;
        EXPECT_TRUE(eng.check(msg)) << msg;
    }

    static int64_t rs(int64_t x) { return x * 100; }

    void send(const Request& r) { ASSERT_TRUE(eng.apply(++idx, r, out)); }

    // Sends an order and returns its id.
    uint64_t order(uint32_t user, uint8_t side, int64_t qty, int64_t price, uint8_t type = LIMIT) {
        Request r;
        r.kind = NEW;
        r.user = user;
        r.id = ++ids[user];
        r.side = side;
        r.type = type;
        r.qty = qty;
        r.price = price;
        send(r);
        return r.id;
    }

    void ask(uint8_t kind, uint32_t user, uint64_t target = 0) {
        Request r;
        r.kind = kind;
        r.user = user;
        r.id = ++ids[user];
        r.target = target;
        send(r);
    }

    void expect_cash(uint32_t user, int64_t free, int64_t held) {
        ask(BALANCE, user);
        ASSERT_EQ(out[0].kind, CASH);
        EXPECT_EQ(out[0].free, free);
        EXPECT_EQ(out[0].held, held);
    }

    void expect_shares(uint32_t user, int64_t free, int64_t held) {
        ask(BALANCE, user);
        ASSERT_EQ(out[1].kind, SHARES);
        ASSERT_EQ(out[1].stock, 0);
        EXPECT_EQ(out[1].free, free);
        EXPECT_EQ(out[1].held, held);
    }

    void expect_reject(uint8_t why) {
        ASSERT_EQ(out.size(), 1u);
        EXPECT_EQ(out[0].kind, REJECTED);
        EXPECT_EQ(out[0].why, why);
    }
};

TEST_F(EngineTest, WorkedExampleFromBrief) {
    order(1, SELL, 5, rs(100));
    uint64_t second = order(1, SELL, 10, rs(101));
    order(2, BUY, 12, rs(101));

    ASSERT_EQ(out.size(), 5u);  // accepted, then two fills told to both sides
    EXPECT_EQ(out[1].qty, 5);
    EXPECT_EQ(out[1].price, rs(100));
    EXPECT_EQ(out[3].qty, 7);
    EXPECT_EQ(out[3].price, rs(101));

    expect_cash(2, rs(10000 - 1207), 0);  // Rs 5 came back
    expect_shares(2, 112, 0);
    expect_cash(1, rs(10000 + 1207), 0);
    ask(STATUS, 1, second);
    EXPECT_EQ(out[0].left, 3);
    EXPECT_EQ(eng.best_sell(0), rs(101));
}

TEST_F(EngineTest, SamePriceEarliestFirst) {
    uint64_t a = order(1, SELL, 5, rs(100));
    uint64_t b = order(2, SELL, 5, rs(100));
    order(3, BUY, 7, rs(100));
    ASSERT_EQ(out.size(), 5u);
    EXPECT_EQ(out[2].user, 1u);
    EXPECT_EQ(out[2].order, a);
    EXPECT_EQ(out[2].qty, 5);
    EXPECT_EQ(out[4].user, 2u);
    EXPECT_EQ(out[4].order, b);
    EXPECT_EQ(out[4].qty, 2);
}

TEST_F(EngineTest, PartlyFilledOrderKeepsItsPlace) {
    order(1, SELL, 10, rs(100));
    order(2, SELL, 10, rs(100));
    order(3, BUY, 4, rs(100));
    order(3, BUY, 4, rs(100));
    EXPECT_EQ(out[2].user, 1u);
    EXPECT_EQ(out[2].left, 2);
}

TEST_F(EngineTest, SellTakesHighestBuy) {
    order(1, BUY, 5, rs(99));
    order(2, BUY, 5, rs(100));
    order(3, SELL, 5, rs(98));
    EXPECT_EQ(out[1].price, rs(100));  // the waiting order's price
    EXPECT_EQ(out[2].user, 2u);
    expect_cash(3, rs(10500), 0);
    EXPECT_EQ(eng.best_buy(0), rs(99));
}

TEST_F(EngineTest, LimitOrderWaitsWhenPricesDoNotMeet) {
    order(1, SELL, 5, rs(101));
    order(2, BUY, 5, rs(100));
    EXPECT_EQ(out.size(), 1u);
    EXPECT_EQ(eng.best_buy(0), rs(100));
    EXPECT_EQ(eng.best_sell(0), rs(101));
    expect_cash(2, rs(9500), rs(500));
    expect_shares(1, 95, 5);
}

TEST_F(EngineTest, MarketOrderOnEmptyBook) {
    order(1, BUY, 5, rs(100), MARKET);
    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[1].kind, CANCELLED);
    EXPECT_EQ(out[1].why, NO_MATCH);
    EXPECT_EQ(out[1].qty, 5);
    EXPECT_EQ(eng.open_orders(), 0u);
    expect_cash(1, rs(10000), 0);
}

TEST_F(EngineTest, MarketOrderStopsAtWorstPrice) {
    order(1, SELL, 5, rs(100));
    order(1, SELL, 5, rs(110));
    order(2, BUY, 10, rs(105), MARKET);
    EXPECT_EQ(out[1].qty, 5);
    EXPECT_EQ(out.back().kind, CANCELLED);
    EXPECT_EQ(out.back().qty, 5);
    expect_cash(2, rs(9500), 0);
    EXPECT_EQ(eng.best_sell(0), rs(110));
    EXPECT_EQ(eng.best_buy(0), 0);
}

TEST_F(EngineTest, CancelGivesBackOnlyWhatIsLeft) {
    uint64_t id = order(1, BUY, 10, rs(100));
    order(2, SELL, 4, rs(100));
    ask(CANCEL, 1, id);
    EXPECT_EQ(out[0].kind, CANCELLED);
    EXPECT_EQ(out[0].qty, 6);
    expect_cash(1, rs(9600), 0);
    expect_shares(1, 104, 0);
}

TEST_F(EngineTest, CancelFilledOrder) {
    uint64_t id = order(1, SELL, 5, rs(100));
    order(2, BUY, 5, rs(100));
    ask(CANCEL, 1, id);
    expect_reject(NOT_OPEN);
}

TEST_F(EngineTest, CancelTwice) {
    uint64_t id = order(1, SELL, 5, rs(100));
    ask(CANCEL, 1, id);
    ask(CANCEL, 1, id);
    expect_reject(NOT_OPEN);
    expect_shares(1, 100, 0);
}

TEST_F(EngineTest, CannotCancelForSomeoneElse) {
    uint64_t id = order(1, SELL, 5, rs(100));
    ask(CANCEL, 2, id);
    expect_reject(NOT_OPEN);
    EXPECT_EQ(eng.open_orders(), 1u);
}

TEST_F(EngineTest, SelfTradeCancelsRestOfIncoming) {
    order(2, SELL, 3, rs(99));
    order(1, SELL, 5, rs(100));
    order(1, BUY, 10, rs(100));
    EXPECT_EQ(out[1].qty, 3);  // still trades with user 2 first
    EXPECT_EQ(out.back().kind, CANCELLED);
    EXPECT_EQ(out.back().why, SELF_TRADE);
    EXPECT_EQ(out.back().qty, 7);
    EXPECT_EQ(eng.best_sell(0), rs(100));  // own waiting order stays
    EXPECT_EQ(eng.best_buy(0), 0);
}

TEST_F(EngineTest, SameIdTakesEffectOnce) {
    order(1, SELL, 20, rs(100));
    Request r;
    r.kind = NEW;
    r.user = 2;
    r.id = ++ids[2];
    r.side = BUY;
    r.qty = 5;
    r.price = rs(100);
    send(r);
    vector<Event> first = out;
    send(r);
    ASSERT_EQ(out.size(), 2u);  // only the sender's own events come again
    EXPECT_EQ(out[0], first[0]);
    EXPECT_EQ(out[1], first[1]);
    expect_cash(2, rs(9500), 0);
}

TEST_F(EngineTest, RejectedIdStaysRejected) {
    Request r;
    r.kind = NEW;
    r.user = 1;
    r.id = ++ids[1];
    r.side = BUY;
    r.qty = 101;
    r.price = rs(100);
    send(r);
    expect_reject(NO_CASH);
    order(1, SELL, 50, rs(100));
    order(2, BUY, 50, rs(100));  // now user 1 has enough cash
    send(r);
    expect_reject(NO_CASH);
}

TEST_F(EngineTest, VeryOldIdIsRefused) {
    for (int i = 0; i <= KEEP; i++) ask(BALANCE, 1);
    Request r;
    r.kind = BALANCE;
    r.user = 1;
    r.id = 2;
    send(r);
    EXPECT_EQ(out[0].kind, CASH);  // oldest result still kept
    r.id = 1;
    send(r);
    expect_reject(OLD_ID);
}

TEST_F(EngineTest, StatusShowsFillsMissedWhileAway) {
    uint64_t id = order(1, SELL, 10, rs(100));
    order(2, BUY, 10, rs(100));
    ask(STATUS, 1, id);
    ASSERT_EQ(out[0].kind, ORDER);
    EXPECT_EQ(out[0].filled, 10);
    EXPECT_EQ(out[0].left, 0);
    EXPECT_EQ(out[0].value, rs(1000));
    ask(STATUS, 2, 999);
    expect_reject(NOT_FOUND);
}

TEST_F(EngineTest, KeepsLast1000ClosedOrders) {
    uint64_t first = order(1, BUY, 1, 1, MARKET);  // closed at once, the book is empty
    for (int i = 1; i < KEEP; i++) order(1, BUY, 1, 1, MARKET);
    ask(STATUS, 1, first);
    ASSERT_EQ(out[0].kind, ORDER);
    EXPECT_EQ(out[0].filled, 0);
    order(1, BUY, 1, 1, MARKET);
    ask(STATUS, 1, first);
    expect_reject(NOT_FOUND);
}

TEST_F(EngineTest, CannotSpendReservedCashOrShares) {
    order(1, BUY, 100, rs(100));
    order(1, BUY, 1, 1);
    expect_reject(NO_CASH);
    order(2, SELL, 100, rs(200));
    order(2, SELL, 1, rs(200));
    expect_reject(NO_SHARES);
}

TEST_F(EngineTest, BadOrders) {
    order(1, BUY, 0, rs(100));
    expect_reject(BAD_QTY);
    order(1, BUY, -1, rs(100));
    expect_reject(BAD_QTY);
    order(1, BUY, MAX_QTY + 1, 1);
    expect_reject(BAD_QTY);
    order(1, BUY, 1, 0);
    expect_reject(BAD_PRICE);
    order(1, BUY, 1, MAX_PRICE + 1);
    expect_reject(BAD_PRICE);
    order(1, 2, 1, rs(100));
    expect_reject(BAD_SIDE);
    order(1, BUY, 1, rs(100), 2);
    expect_reject(BAD_TYPE);
    order(9, BUY, 1, rs(100));
    expect_reject(BAD_USER);

    Request r;
    r.kind = NEW;
    r.user = 1;
    r.id = ++ids[1];
    r.stock = STOCKS;
    r.price = 1;
    r.qty = 1;
    send(r);
    expect_reject(BAD_STOCK);
    expect_cash(1, rs(10000), 0);
}

TEST_F(EngineTest, StocksAreSeparate) {
    Request r;
    r.kind = NEW;
    r.user = 1;
    r.id = ++ids[1];
    r.stock = 1;
    r.side = SELL;
    r.price = rs(100);
    r.qty = 5;
    send(r);
    order(2, BUY, 5, rs(100));  // stock 0
    EXPECT_EQ(out.size(), 1u);
    EXPECT_EQ(eng.open_orders(), 2u);
}

TEST_F(EngineTest, LogPositionMustBeNext) {
    Request r;
    EXPECT_FALSE(eng.apply(5, r, out));
    EXPECT_TRUE(eng.apply(1, r, out));
    EXPECT_FALSE(eng.apply(1, r, out));
    EXPECT_EQ(eng.last_index(), 1u);
    EXPECT_FALSE(eng.add_user(50, 1, {}));  // too late, trading has started
}

TEST(AddUser, RefusesBadAccounts) {
    Engine e;
    EXPECT_TRUE(e.add_user(1, MAX_TOTAL, {}));
    EXPECT_FALSE(e.add_user(1, 0, {}));      // same id
    EXPECT_FALSE(e.add_user(2, 1, {}));      // total cash would be too large
    EXPECT_FALSE(e.add_user(3, -1, {}));
    EXPECT_FALSE(e.add_user(4, 0, {-1}));
    EXPECT_FALSE(e.add_user(5, 0, vector<int64_t>(STOCKS + 1, 1)));
}
