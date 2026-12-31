#include "engine.h"

#include <algorithm>

using namespace std;

bool Engine::add_user(uint32_t id, int64_t cash, const vector<int64_t>& shares) {
    if (last != 0 || find.count(id)) return false;
    if (cash < 0 || cash > MAX_TOTAL - total_cash) return false;
    if (shares.size() > STOCKS) return false;
    for (size_t s = 0; s < shares.size(); s++) {
        if (shares[s] < 0 || shares[s] > MAX_TOTAL - total_shares[s]) return false;
    }

    User a;
    a.id = id;
    a.cash = cash;
    total_cash += cash;
    for (size_t s = 0; s < shares.size(); s++) {
        a.shares[s] = shares[s];
        total_shares[s] += shares[s];
    }
    find[id] = (int)users.size();
    users.push_back(a);
    return true;
}

bool Engine::apply(uint64_t idx, const Request& r, vector<Event>& out) {
    out.clear();
    if (idx != last + 1) return false;
    last = idx;
    if (r.kind == NOOP) return true;

    auto it = find.find(r.user);
    if (it == find.end()) {
        fail(r, BAD_USER, out);
        return true;
    }
    int u = it->second;
    User& me = users[u];

    // Seen before: give the first result again and do nothing else.
    if (r.id <= me.last_id) {
        size_t lo = 0, hi = me.results.size();
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (me.results[mid].id < r.id) lo = mid + 1;
            else hi = mid;
        }
        if (lo < me.results.size() && me.results[lo].id == r.id) out = me.results[lo].events;
        else fail(r, OLD_ID, out);
        return true;
    }
    me.last_id = r.id;

    if (r.kind == NEW) new_order(u, r, out);
    else if (r.kind == CANCEL) cancel(u, r, out);
    else if (r.kind == BALANCE) balance(u, r, out);
    else if (r.kind == STATUS) status(u, r, out);
    else fail(r, BAD_KIND, out);

    remember(me, r, out);
    return true;
}

void Engine::fail(const Request& r, uint8_t why, vector<Event>& out) {
    Event e;
    e.kind = REJECTED;
    e.why = why;
    e.user = r.user;
    e.req = r.id;
    e.order = r.kind == NEW ? r.id : r.target;
    out.push_back(e);
}

void Engine::new_order(int u, const Request& r, vector<Event>& out) {
    if (r.stock >= STOCKS) return fail(r, BAD_STOCK, out);
    if (r.side > SELL) return fail(r, BAD_SIDE, out);
    if (r.type > MARKET) return fail(r, BAD_TYPE, out);
    if (r.price <= 0 || r.price > MAX_PRICE) return fail(r, BAD_PRICE, out);
    if (r.qty <= 0 || r.qty > MAX_QTY) return fail(r, BAD_QTY, out);

    // Reserve the most this order can cost.
    User& me = users[u];
    if (r.side == BUY) {
        int64_t cost = r.price * r.qty;
        if (me.cash < cost) return fail(r, NO_CASH, out);
        me.cash -= cost;
        me.cash_held += cost;
    } else {
        if (me.shares[r.stock] < r.qty) return fail(r, NO_SHARES, out);
        me.shares[r.stock] -= r.qty;
        me.shares_held[r.stock] += r.qty;
    }

    Order o;
    o.u = u;
    o.id = r.id;
    o.stock = r.stock;
    o.side = r.side;
    o.price = r.price;
    o.qty = r.qty;
    o.left = r.qty;

    Event e;
    e.kind = ACCEPTED;
    e.user = me.id;
    e.req = r.id;
    e.order = r.id;
    e.stock = r.stock;
    e.side = r.side;
    e.price = r.price;
    e.qty = r.qty;
    e.left = r.qty;
    out.push_back(e);

    uint8_t why = match(o, out);
    if (o.left == 0) {
        close(o);
        return;
    }
    if (why == NONE && r.type == MARKET) why = NO_MATCH;
    if (why != NONE) {
        e.kind = CANCELLED;
        e.why = why;
        e.qty = o.left;
        e.left = 0;
        out.push_back(e);
        cut_rest(o);
        close(o);
        return;
    }

    // The rest waits in the book, behind earlier orders at the same price.
    Queue& q = books[o.stock].side[o.side][o.price];
    q.push_back(o);
    me.open[o.id] = prev(q.end());
}

// Trade `in` against the other side of the book until it is full or nothing fits.
uint8_t Engine::match(Order& in, vector<Event>& out) {
    map<int64_t, Queue>& other = books[in.stock].side[in.side == BUY ? SELL : BUY];
    int s = in.stock;

    while (in.left > 0 && !other.empty()) {
        // A buyer wants the lowest sell price, a seller the highest buy price.
        auto level = in.side == BUY ? other.begin() : prev(other.end());
        int64_t price = level->first;
        if (in.side == BUY && price > in.price) break;
        if (in.side == SELL && price < in.price) break;

        Queue& q = level->second;
        Order& o = q.front();
        if (o.u == in.u) return SELF_TRADE;

        int64_t n = min(in.left, o.left);
        int64_t pay = price * n;
        Order& b = in.side == BUY ? in : o;
        User& buyer = users[b.u];
        User& seller = users[in.side == BUY ? o.u : in.u];

        // The buyer reserved b.price for each share. Give back what was not needed.
        buyer.cash_held -= b.price * n;
        buyer.cash += b.price * n - pay;
        buyer.shares[s] += n;
        seller.shares_held[s] -= n;
        seller.cash += pay;

        in.left -= n;
        o.left -= n;
        in.value += pay;
        o.value += pay;

        Event e;
        e.kind = FILLED;
        e.stock = in.stock;
        e.price = price;
        e.qty = n;

        e.user = users[in.u].id;
        e.req = in.id;
        e.order = in.id;
        e.side = in.side;
        e.left = in.left;
        out.push_back(e);

        e.user = users[o.u].id;
        e.req = 0;  // the waiting user did not ask for anything just now
        e.order = o.id;
        e.side = o.side;
        e.left = o.left;
        out.push_back(e);

        if (o.left == 0) {
            users[o.u].open.erase(o.id);
            close(o);
            q.pop_front();
            if (q.empty()) other.erase(level);
        }
    }
    return NONE;
}

void Engine::cancel(int u, const Request& r, vector<Event>& out) {
    User& me = users[u];
    // Each user only has their own orders in `open`, so nobody can cancel for others.
    auto it = me.open.find(r.target);
    if (it == me.open.end()) return fail(r, NOT_OPEN, out);
    Queue::iterator pos = it->second;
    Order o = *pos;

    map<int64_t, Queue>& mine = books[o.stock].side[o.side];
    auto level = mine.find(o.price);
    level->second.erase(pos);
    if (level->second.empty()) mine.erase(level);
    me.open.erase(it);

    Event e;
    e.kind = CANCELLED;
    e.why = ASKED;
    e.user = me.id;
    e.req = r.id;
    e.order = o.id;
    e.stock = o.stock;
    e.side = o.side;
    e.price = o.price;
    e.qty = o.left;
    out.push_back(e);

    cut_rest(o);
    close(o);
}

void Engine::balance(int u, const Request& r, vector<Event>& out) {
    const User& me = users[u];
    Event e;
    e.kind = CASH;
    e.user = me.id;
    e.req = r.id;
    e.free = me.cash;
    e.held = me.cash_held;
    out.push_back(e);

    e.kind = SHARES;
    for (int s = 0; s < STOCKS; s++) {
        if (me.shares[s] == 0 && me.shares_held[s] == 0) continue;
        e.stock = (uint16_t)s;
        e.free = me.shares[s];
        e.held = me.shares_held[s];
        out.push_back(e);
    }
}

void Engine::status(int u, const Request& r, vector<Event>& out) {
    const User& me = users[u];
    const Order* o = nullptr;
    auto it = me.open.find(r.target);
    if (it != me.open.end()) o = &*it->second;
    for (size_t i = me.closed.size(); i > 0 && o == nullptr; i--) {
        if (me.closed[i - 1].id == r.target) o = &me.closed[i - 1];
    }
    if (o == nullptr) return fail(r, NOT_FOUND, out);

    Event e;
    e.kind = ORDER;
    e.user = me.id;
    e.req = r.id;
    e.order = o->id;
    e.stock = o->stock;
    e.side = o->side;
    e.price = o->price;
    e.qty = o->qty;
    e.left = o->left;
    e.filled = o->qty - o->left - o->cut;
    e.value = o->value;
    out.push_back(e);
}

// Cancel what is left of an order and give back what it reserved.
void Engine::cut_rest(Order& o) {
    User& a = users[o.u];
    if (o.side == BUY) {
        a.cash_held -= o.price * o.left;
        a.cash += o.price * o.left;
    } else {
        a.shares_held[o.stock] -= o.left;
        a.shares[o.stock] += o.left;
    }
    o.cut = o.left;
    o.left = 0;
}

void Engine::close(const Order& o) {
    deque<Order>& c = users[o.u].closed;
    c.push_back(o);
    if (c.size() > KEEP) c.pop_front();
}

void Engine::remember(User& me, const Request& r, const vector<Event>& out) {
    // Reuse the oldest entry, so its memory is not freed and asked for again.
    Result x;
    if (me.results.size() == KEEP) {
        x = std::move(me.results.front());
        me.results.pop_front();
        x.events.clear();
    }
    x.id = r.id;
    for (const Event& e : out) {
        if (e.user == me.id && e.req == r.id) x.events.push_back(e);
    }
    me.results.push_back(std::move(x));
}

uint64_t Engine::last_id(uint32_t user) const {
    auto it = find.find(user);
    return it == find.end() ? 0 : users[it->second].last_id;
}

int64_t Engine::best_buy(int stock) const {
    const map<int64_t, Queue>& m = books[stock].side[BUY];
    return m.empty() ? 0 : m.rbegin()->first;
}

int64_t Engine::best_sell(int stock) const {
    const map<int64_t, Queue>& m = books[stock].side[SELL];
    return m.empty() ? 0 : m.begin()->first;
}

size_t Engine::open_orders() const {
    size_t n = 0;
    for (const User& a : users) n += a.open.size();
    return n;
}
