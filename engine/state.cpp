// Saving, loading, hashing and checking the full engine state.
#include <cassert>

#include "engine.h"

using namespace std;

static const uint64_t VERSION = 1;  // raise this when the format changes

// Every number is stored as 8 bytes, lowest byte first, on every machine.
// The buffer must be big enough already, see Engine::save.
struct Writer {
    char* p;
};

static inline void put(Writer& w, uint64_t x) {
    for (int i = 0; i < 8; i++) w.p[i] = (char)(x >> (8 * i));
    w.p += 8;
}

struct Reader {
    const vector<char>& buf;
    size_t at = 0;
    bool ok = true;

    explicit Reader(const vector<char>& b) : buf(b) {}

    uint64_t get() {
        if (buf.size() - at < 8) {
            ok = false;
            return 0;
        }
        uint64_t x = 0;
        for (int i = 0; i < 8; i++) x |= (uint64_t)(uint8_t)buf[at + i] << (8 * i);
        at += 8;
        return x;
    }
};

static const size_t ORDER_BYTES = 9 * 8, EVENT_BYTES = 14 * 8;

static void put_order(Writer& buf, const Order& o) {
    put(buf, o.u);
    put(buf, o.id);
    put(buf, o.stock);
    put(buf, o.side);
    put(buf, o.price);
    put(buf, o.qty);
    put(buf, o.left);
    put(buf, o.cut);
    put(buf, o.value);
}

static Order get_order(Reader& in) {
    Order o;
    o.u = (int)in.get();
    o.id = in.get();
    o.stock = (uint16_t)in.get();
    o.side = (uint8_t)in.get();
    o.price = in.get();
    o.qty = in.get();
    o.left = in.get();
    o.cut = in.get();
    o.value = in.get();
    return o;
}

static void put_event(Writer& buf, const Event& e) {
    put(buf, e.kind);
    put(buf, e.why);
    put(buf, e.user);
    put(buf, e.req);
    put(buf, e.order);
    put(buf, e.stock);
    put(buf, e.side);
    put(buf, e.price);
    put(buf, e.qty);
    put(buf, e.left);
    put(buf, e.filled);
    put(buf, e.value);
    put(buf, e.free);
    put(buf, e.held);
}

static Event get_event(Reader& in) {
    Event e;
    e.kind = (uint8_t)in.get();
    e.why = (uint8_t)in.get();
    e.user = (uint32_t)in.get();
    e.req = in.get();
    e.order = in.get();
    e.stock = (uint16_t)in.get();
    e.side = (uint8_t)in.get();
    e.price = in.get();
    e.qty = in.get();
    e.left = in.get();
    e.filled = in.get();
    e.value = in.get();
    e.free = in.get();
    e.held = in.get();
    return e;
}

void Engine::save(vector<char>& all) const {
    // Work out the size first. Growing the buffer step by step would copy it many times.
    size_t size = (5 + STOCKS + STOCKS * 2) * 8;
    for (const User& a : users) {
        size += (6 + STOCKS * 2) * 8 + (a.closed.size() + a.open.size()) * ORDER_BYTES;
        for (const Result& x : a.results) size += 2 * 8 + x.events.size() * EVENT_BYTES;
    }
    all.resize(size);
    Writer buf = {all.data()};

    put(buf, VERSION);
    put(buf, STOCKS);
    put(buf, last);
    put(buf, total_cash);
    for (int s = 0; s < STOCKS; s++) put(buf, total_shares[s]);

    put(buf, users.size());
    for (const User& a : users) {
        put(buf, a.id);
        put(buf, a.cash);
        put(buf, a.cash_held);
        for (int s = 0; s < STOCKS; s++) {
            put(buf, a.shares[s]);
            put(buf, a.shares_held[s]);
        }
        put(buf, a.last_id);
        put(buf, a.results.size());
        for (const Result& x : a.results) {
            put(buf, x.id);
            put(buf, x.events.size());
            for (const Event& e : x.events) put_event(buf, e);
        }
        put(buf, a.closed.size());
        for (const Order& o : a.closed) put_order(buf, o);
        // `open` is rebuilt from the books, so it is not saved.
    }

    for (int s = 0; s < STOCKS; s++) {
        for (int d = 0; d < 2; d++) {
            size_t n = 0;
            for (const auto& level : books[s].side[d]) n += level.second.size();
            put(buf, n);
            for (const auto& level : books[s].side[d]) {
                for (const Order& o : level.second) put_order(buf, o);
            }
        }
    }
    assert(buf.p == all.data() + all.size());
}

void Engine::clear() {
    last = 0;
    total_cash = 0;
    users.clear();
    find.clear();
    for (int s = 0; s < STOCKS; s++) {
        total_shares[s] = 0;
        books[s].side[BUY].clear();
        books[s].side[SELL].clear();
    }
}

bool Engine::load(const vector<char>& buf) {
    clear();
    Reader in(buf);
    if (in.get() != VERSION || in.get() != STOCKS) return false;
    last = in.get();
    total_cash = in.get();
    for (int s = 0; s < STOCKS; s++) total_shares[s] = in.get();

    // The loops stop as soon as the data runs out, so a damaged count is safe.
    uint64_t n = in.get();
    for (uint64_t i = 0; i < n && in.ok; i++) {
        User a;
        a.id = (uint32_t)in.get();
        a.cash = in.get();
        a.cash_held = in.get();
        for (int s = 0; s < STOCKS; s++) {
            a.shares[s] = in.get();
            a.shares_held[s] = in.get();
        }
        a.last_id = in.get();
        uint64_t m = in.get();
        for (uint64_t j = 0; j < m && in.ok; j++) {
            Result x;
            x.id = in.get();
            uint64_t k = in.get();
            for (uint64_t t = 0; t < k && in.ok; t++) x.events.push_back(get_event(in));
            a.results.push_back(x);
        }
        m = in.get();
        for (uint64_t j = 0; j < m && in.ok; j++) a.closed.push_back(get_order(in));
        find[a.id] = (int)users.size();
        users.push_back(a);
    }

    for (int s = 0; s < STOCKS; s++) {
        for (int d = 0; d < 2; d++) {
            n = in.get();
            for (uint64_t i = 0; i < n && in.ok; i++) {
                Order o = get_order(in);
                if (!in.ok || o.u < 0 || o.u >= (int)users.size() || o.stock != s || o.side != d) {
                    clear();
                    return false;
                }
                Queue& q = books[s].side[d][o.price];
                q.push_back(o);
                users[o.u].open[o.id] = prev(q.end());
            }
        }
    }

    string msg;
    if (!in.ok || in.at != buf.size() || !check(msg)) {
        clear();
        return false;
    }
    return true;
}

// FNV-1a over the saved bytes.
uint64_t Engine::hash() const {
    vector<char> buf;
    save(buf);
    uint64_t h = 14695981039346656037ULL;
    for (char c : buf) {
        h ^= (uint8_t)c;
        h *= 1099511628211ULL;
    }
    return h;
}

static bool good_order(const Order& o) {
    int64_t filled = o.qty - o.left - o.cut;
    return o.qty > 0 && o.left >= 0 && o.cut >= 0 && filled >= 0;
}

bool Engine::check(string& msg) const {
    // Work out from the open orders what each user should have reserved.
    vector<int64_t> cash(users.size(), 0);
    vector<vector<int64_t>> shares(users.size(), vector<int64_t>(STOCKS, 0));
    vector<size_t> count(users.size(), 0);

    for (int s = 0; s < STOCKS; s++) {
        if (best_buy(s) && best_sell(s) && best_buy(s) >= best_sell(s)) {
            msg = "best buy is not below best sell";
            return false;
        }
        for (int d = 0; d < 2; d++) {
            for (const auto& level : books[s].side[d]) {
                if (level.second.empty()) {
                    msg = "empty price level left in the book";
                    return false;
                }
                for (const Order& o : level.second) {
                    if (!good_order(o) || o.left == 0 || o.cut != 0 || o.price != level.first) {
                        msg = "bad open order";
                        return false;
                    }
                    count[o.u]++;
                    if (d == BUY) cash[o.u] += o.price * o.left;
                    else shares[o.u][s] += o.left;
                }
            }
        }
    }

    int64_t all_cash = 0;
    int64_t all_shares[STOCKS] = {};
    for (size_t i = 0; i < users.size(); i++) {
        const User& a = users[i];
        if (a.cash < 0 || a.cash_held < 0) {
            msg = "negative cash";
            return false;
        }
        if (a.cash_held != cash[i]) {
            msg = "reserved cash does not match open orders";
            return false;
        }
        if (a.open.size() != count[i]) {
            msg = "open order list does not match the book";
            return false;
        }
        all_cash += a.cash + a.cash_held;
        for (int s = 0; s < STOCKS; s++) {
            if (a.shares[s] < 0 || a.shares_held[s] < 0) {
                msg = "negative shares";
                return false;
            }
            if (a.shares_held[s] != shares[i][s]) {
                msg = "reserved shares do not match open orders";
                return false;
            }
            all_shares[s] += a.shares[s] + a.shares_held[s];
        }
        for (const Order& o : a.closed) {
            if (!good_order(o) || o.left != 0) {
                msg = "bad closed order";
                return false;
            }
        }
    }
    if (all_cash != total_cash) {
        msg = "total cash changed";
        return false;
    }
    for (int s = 0; s < STOCKS; s++) {
        if (all_shares[s] != total_shares[s]) {
            msg = "total shares changed";
            return false;
        }
    }
    return true;
}
