#pragma once
#include <deque>
#include <list>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include "types.h"

// The exchange itself: checks, matching and accounts.
//
// It must be deterministic: the same requests in the same sequence always give
// the same state. So there is no clock, no random number, no thread, no network
// and no disk here. Never loop over an unordered_map to produce output.

struct Order {
    int u = 0;  // place of the owner in the users list
    uint64_t id = 0;
    uint16_t stock = 0;
    uint8_t side = BUY;
    int64_t price = 0;
    int64_t qty = 0;   // original quantity
    int64_t left = 0;  // still open
    int64_t cut = 0;   // cancelled
    int64_t value = 0; // total price of the fills
};

typedef std::list<Order> Queue;  // orders at one price, earliest first

struct Book {
    std::map<int64_t, Queue> side[2];  // side[BUY] and side[SELL], price -> queue
};

struct Result {
    uint64_t id = 0;
    std::vector<Event> events;
};

struct User {
    uint32_t id = 0;
    int64_t cash = 0;       // free cash
    int64_t cash_held = 0;  // reserved for buy orders
    int64_t shares[STOCKS] = {};
    int64_t shares_held[STOCKS] = {};
    uint64_t last_id = 0;                             // highest request id seen
    std::deque<Result> results;                       // last KEEP results, ids go up
    std::deque<Order> closed;                         // last KEEP closed orders
    std::unordered_map<uint64_t, Queue::iterator> open;  // lookup only
};

class Engine {
public:
    Engine() {}
    Engine(const Engine&) = delete;  // `open` points into the books
    Engine& operator=(const Engine&) = delete;

    // Only allowed before the first request. False if the user is not valid.
    bool add_user(uint32_t id, int64_t cash, const std::vector<int64_t>& shares);

    // Handle the log entry at position idx. Positions must be 1, 2, 3, ...
    // Returns false and does nothing if idx is not the next one.
    // `out` gets the events, in the order they happened.
    bool apply(uint64_t idx, const Request& r, std::vector<Event>& out);

    // Full state as bytes. The same state always gives the same bytes.
    void save(std::vector<char>& buf) const;
    // False if the bytes are damaged. The engine is then empty.
    bool load(const std::vector<char>& buf);
    // Compare this between servers at the same log position.
    uint64_t hash() const;

    // Checks every money rule from scratch. Slow, for tests.
    // On failure `msg` says which rule broke.
    bool check(std::string& msg) const;

    uint64_t last_index() const { return last; }
    bool has_user(uint32_t user) const { return find.count(user) != 0; }
    uint64_t last_id(uint32_t user) const;  // highest request id this user has used
    int64_t best_buy(int stock) const;   // 0 if there is none
    int64_t best_sell(int stock) const;  // 0 if there is none
    size_t open_orders() const;

private:
    void clear();
    void fail(const Request& r, uint8_t why, std::vector<Event>& out);
    void new_order(int u, const Request& r, std::vector<Event>& out);
    void cancel(int u, const Request& r, std::vector<Event>& out);
    void balance(int u, const Request& r, std::vector<Event>& out);
    void status(int u, const Request& r, std::vector<Event>& out);
    uint8_t match(Order& in, std::vector<Event>& out);
    void cut_rest(Order& o);
    void close(const Order& o);
    void remember(User& me, const Request& r, const std::vector<Event>& out);

    uint64_t last = 0;  // last log position handled
    int64_t total_cash = 0;
    int64_t total_shares[STOCKS] = {};
    std::vector<User> users;                 // in the order they were added
    std::unordered_map<uint32_t, int> find;  // user id -> place in users
    Book books[STOCKS];
};
