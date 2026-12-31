#pragma once
#include <deque>
#include <random>
#include <vector>

#include "../engine/types.h"

// Makes random requests. The same seed always gives the same requests, on every
// machine, so any failure can be repeated.

class RandomOrders {
public:
    RandomOrders(uint64_t seed, int users) : rng(seed), last_id(users + 1, 0), sent(users + 1) {}

    // Some requests are broken on purpose.
    Request next() {
        Request r;
        int users = (int)last_id.size() - 1;
        r.user = 1 + pick(users);
        int k = pick(100);

        if (k == 0) return Request();  // empty entry
        if (k == 1) {                  // unknown user
            r.kind = NEW;
            r.user = 9999;
            r.id = 1;
            return r;
        }
        if (k <= 5 && !old.empty()) return old[pick((int)old.size())];  // sent again
        if (k == 6) {  // an id from the past, maybe too old
            r.kind = BALANCE;
            r.id = 1 + pick((int)last_id[r.user] + 1);
            if (r.id > last_id[r.user]) last_id[r.user] = r.id;
            return r;
        }

        last_id[r.user] += 1 + (pick(10) == 0);  // sometimes skip a number
        r.id = last_id[r.user];
        std::deque<uint64_t>& mine = sent[r.user];
        if (mine.size() > 40) {  // cancel old orders, or all money ends up stuck in them
            r.kind = CANCEL;
            r.target = mine.front();
            mine.pop_front();
        } else if (k <= 30) {
            r.kind = CANCEL;
            r.target = recent(r.user);
        } else if (k <= 37) {
            r.kind = BALANCE;
        } else if (k <= 42) {
            r.kind = STATUS;
            r.target = recent(r.user);
        } else if (k == 43) {
            r.kind = 77;
        } else {
            r.kind = NEW;
            mine.push_back(r.id);
            r.stock = (uint16_t)pick(STOCKS);
            r.side = (uint8_t)pick(2);
            r.type = pick(8) == 0 ? MARKET : LIMIT;
            r.price = 9950 + pick(100);
            r.qty = 1 + pick(50);
            if (pick(50) == 0) r.qty = MAX_QTY;  // too much for the account
            if (pick(50) == 0) break_it(r);
        }

        if (old.size() < 500) old.push_back(r);
        else old[pick(500)] = r;
        return r;
    }

    int pick(int n) { return (int)(rng() % n); }

private:
    uint64_t recent(uint32_t user) {
        uint64_t back = pick(60);
        return last_id[user] > back ? last_id[user] - back : 0;
    }

    void break_it(Request& r) {
        int k = pick(8);
        if (k == 0) r.stock = STOCKS;
        if (k == 1) r.side = 2;
        if (k == 2) r.type = 2;
        if (k == 3) r.price = 0;
        if (k == 4) r.price = MAX_PRICE + 1;
        if (k == 5) r.qty = 0;
        if (k == 6) r.qty = -5;
        if (k == 7) r.qty = INT64_MAX;
    }

    std::mt19937_64 rng;
    std::vector<uint64_t> last_id;  // for each user
    std::vector<std::deque<uint64_t>> sent;  // order ids of each user, oldest first
    std::vector<Request> old;
};
