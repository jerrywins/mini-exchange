#pragma once
#include <map>
#include <vector>

#include "../engine/types.h"

// A second engine written in the most obvious way, to check the real one.
// It is different on purpose: all open orders sit in one plain list, the best
// match is found by reading the whole list, and reserved money is never stored,
// only added up from the open orders when needed. A bug is unlikely to be in both.

class SlowEngine {
public:
    void add_user(uint32_t id, int64_t cash, const std::vector<int64_t>& shares) {
        Acc a;
        a.cash = cash;
        for (size_t s = 0; s < shares.size(); s++) a.shares[s] = shares[s];
        accs[id] = a;
    }

    std::vector<Event> apply(const Request& r) {
        std::vector<Event> out;
        if (r.kind == NOOP) return out;
        if (!accs.count(r.user)) {
            out.push_back(bad(r, BAD_USER));
            return out;
        }
        Acc& me = accs[r.user];
        if (r.id <= me.last_id) {
            if (me.results.count(r.id)) return me.results[r.id];
            out.push_back(bad(r, OLD_ID));
            return out;
        }
        me.last_id = r.id;

        if (r.kind == NEW) add(r, out);
        else if (r.kind == CANCEL) cancel(r, out);
        else if (r.kind == BALANCE) balance(r, out);
        else if (r.kind == STATUS) status(r, out);
        else out.push_back(bad(r, BAD_KIND));

        std::vector<Event> mine;
        for (const Event& e : out) {
            if (e.user == r.user && e.req == r.id) mine.push_back(e);
        }
        me.results[r.id] = mine;
        if (me.results.size() > KEEP) me.results.erase(me.results.begin());
        return out;
    }

private:
    struct Ord {
        Request r;
        int64_t left = 0, filled = 0, value = 0;
    };
    struct Acc {
        int64_t cash = 0;  // everything the user owns, reserved or not
        int64_t shares[STOCKS] = {};
        uint64_t last_id = 0;
        std::map<uint64_t, std::vector<Event>> results;
        std::vector<Ord> closed;
    };
    std::map<uint32_t, Acc> accs;
    std::vector<Ord> open;  // earliest first

    Event bad(const Request& r, uint8_t why) {
        Event e;
        e.kind = REJECTED;
        e.why = why;
        e.user = r.user;
        e.req = r.id;
        e.order = r.kind == NEW ? r.id : r.target;
        return e;
    }

    int64_t held_cash(uint32_t user) {
        int64_t sum = 0;
        for (const Ord& o : open) {
            if (o.r.user == user && o.r.side == BUY) sum += o.r.price * o.left;
        }
        return sum;
    }

    int64_t held_shares(uint32_t user, int stock) {
        int64_t sum = 0;
        for (const Ord& o : open) {
            if (o.r.user == user && o.r.side == SELL && o.r.stock == stock) sum += o.left;
        }
        return sum;
    }

    void close(const Ord& o) {
        std::vector<Ord>& c = accs[o.r.user].closed;
        c.push_back(o);
        if (c.size() > KEEP) c.erase(c.begin());
    }

    Event about(const Ord& o, uint8_t kind) {
        Event e;
        e.kind = kind;
        e.user = o.r.user;
        e.order = o.r.id;
        e.stock = o.r.stock;
        e.side = o.r.side;
        e.price = o.r.price;
        return e;
    }

    void add(const Request& r, std::vector<Event>& out) {
        uint8_t why = NONE;
        if (r.stock >= STOCKS) why = BAD_STOCK;
        else if (r.side != BUY && r.side != SELL) why = BAD_SIDE;
        else if (r.type != LIMIT && r.type != MARKET) why = BAD_TYPE;
        else if (r.price < 1 || r.price > MAX_PRICE) why = BAD_PRICE;
        else if (r.qty < 1 || r.qty > MAX_QTY) why = BAD_QTY;
        else if (r.side == BUY && accs[r.user].cash - held_cash(r.user) < r.price * r.qty) why = NO_CASH;
        else if (r.side == SELL && accs[r.user].shares[r.stock] - held_shares(r.user, r.stock) < r.qty) why = NO_SHARES;
        if (why != NONE) {
            out.push_back(bad(r, why));
            return;
        }

        Ord in;
        in.r = r;
        in.left = r.qty;
        Event e = about(in, ACCEPTED);
        e.req = r.id;
        e.qty = r.qty;
        e.left = r.qty;
        out.push_back(e);

        while (in.left > 0) {
            // Read every order. A later one only wins with a strictly better price.
            int best = -1;
            for (int i = 0; i < (int)open.size(); i++) {
                const Request& o = open[i].r;
                if (o.stock != r.stock || o.side == r.side) continue;
                if (r.side == BUY && o.price > r.price) continue;
                if (r.side == SELL && o.price < r.price) continue;
                if (best == -1) best = i;
                else if (r.side == BUY && o.price < open[best].r.price) best = i;
                else if (r.side == SELL && o.price > open[best].r.price) best = i;
            }
            if (best == -1) break;
            Ord& o = open[best];
            if (o.r.user == r.user) {
                why = SELF_TRADE;
                break;
            }

            int64_t n = in.left < o.left ? in.left : o.left;
            int64_t pay = o.r.price * n;
            uint32_t buyer = r.side == BUY ? r.user : o.r.user;
            uint32_t seller = r.side == BUY ? o.r.user : r.user;
            accs[buyer].cash -= pay;
            accs[seller].cash += pay;
            accs[buyer].shares[r.stock] += n;
            accs[seller].shares[r.stock] -= n;
            in.left -= n;
            in.filled += n;
            in.value += pay;
            o.left -= n;
            o.filled += n;
            o.value += pay;

            e = about(in, FILLED);
            e.req = r.id;
            e.price = o.r.price;
            e.qty = n;
            e.left = in.left;
            out.push_back(e);
            e = about(o, FILLED);
            e.qty = n;
            e.left = o.left;
            out.push_back(e);

            if (o.left == 0) {
                close(o);
                open.erase(open.begin() + best);
            }
        }

        if (in.left > 0 && why == NONE && r.type == MARKET) why = NO_MATCH;
        if (why != NONE) {
            e = about(in, CANCELLED);
            e.why = why;
            e.req = r.id;
            e.qty = in.left;
            out.push_back(e);
            in.left = 0;
        }
        if (in.left == 0) close(in);
        else open.push_back(in);
    }

    void cancel(const Request& r, std::vector<Event>& out) {
        for (size_t i = 0; i < open.size(); i++) {
            if (open[i].r.user != r.user || open[i].r.id != r.target) continue;
            Ord o = open[i];
            open.erase(open.begin() + i);
            Event e = about(o, CANCELLED);
            e.why = ASKED;
            e.req = r.id;
            e.qty = o.left;
            out.push_back(e);
            o.left = 0;
            close(o);
            return;
        }
        out.push_back(bad(r, NOT_OPEN));
    }

    void balance(const Request& r, std::vector<Event>& out) {
        Event e;
        e.kind = CASH;
        e.user = r.user;
        e.req = r.id;
        e.held = held_cash(r.user);
        e.free = accs[r.user].cash - e.held;
        out.push_back(e);
        for (int s = 0; s < STOCKS; s++) {
            if (accs[r.user].shares[s] == 0) continue;
            e.kind = SHARES;
            e.stock = (uint16_t)s;
            e.held = held_shares(r.user, s);
            e.free = accs[r.user].shares[s] - e.held;
            out.push_back(e);
        }
    }

    void status(const Request& r, std::vector<Event>& out) {
        std::vector<Ord> all = accs[r.user].closed;
        for (const Ord& o : open) {
            if (o.r.user == r.user) all.push_back(o);
        }
        for (const Ord& o : all) {
            if (o.r.id != r.target) continue;
            Event e = about(o, ORDER);
            e.req = r.id;
            e.qty = o.r.qty;
            e.left = o.left;
            e.filled = o.filled;
            e.value = o.value;
            out.push_back(e);
            return;
        }
        out.push_back(bad(r, NOT_FOUND));
    }
};
