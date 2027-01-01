#pragma once
#include <deque>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../client/client.h"

// A client for the crash tests that trusts nobody. It writes down every answer. After each
// reconnect it asks its last confirmed requests again and compares the answers.

enum Outcome {
    FINE,
    LOST,  // the connection broke, that is expected
    WRONG  // the server lost or changed something, see `problem`
};

struct CarefulTrader {
    uint32_t user = 0;
    Client c;
    uint64_t id = 0;                              // last id used
    uint64_t sure = 0;                            // last confirmed id
    std::deque<Request> waiting;                  // sent, no answer yet
    std::vector<Event> now;                       // events of the request being answered
    std::map<uint64_t, std::vector<Event>> seen;  // confirmed answers, the newest 40
    std::map<uint64_t, Request> sent;             // the requests they answer
    std::string problem;
    long confirmed = 0, fills = 0, compared = 0;

    Request make(std::mt19937_64& rng) {
        Request r;
        r.id = ++id;
        int k = (int)(rng() % 10);
        if (k < 6) {
            r.kind = NEW;
            r.stock = (uint16_t)(rng() % 3);
            r.side = (uint8_t)(rng() % 2);
            r.type = rng() % 8 == 0 ? MARKET : LIMIT;
            r.price = 9950 + (int64_t)(rng() % 101);
            r.qty = 1 + (int64_t)(rng() % 20);
        } else if (k < 9) {
            r.kind = CANCEL;
            r.target = r.id > 20 ? r.id - rng() % 20 : 1;
        } else {
            r.kind = BALANCE;
        }
        return r;
    }

    Outcome wrong(const std::string& s) {
        problem = "user " + std::to_string(user) + ": " + s;
        return WRONG;
    }

    // Reads one whole answer into `now`.
    Outcome read_answer(uint64_t want) {
        Reply r;
        while (c.read(r)) {
            if (r.type == MSG_NOT_LEADER) return LOST;
            if (r.type == MSG_DONE) return r.id == want ? FINE : wrong("answers in the wrong order");
            if (r.type <= ORDER && r.e.req != 0) now.push_back(r.e);
        }
        return LOST;
    }

    // Call right after a login.
    Outcome compare_and_resend() {
        if (c.last_id() < sure) {
            return wrong("request " + std::to_string(sure) + " was confirmed, the server only knows " +
                         std::to_string(c.last_id()));
        }
        std::string all;
        for (auto& x : sent) put_request(all, x.second);
        if (!c.send(all)) return LOST;
        for (auto& x : seen) {
            now.clear();
            Outcome o = read_answer(x.first);
            if (o != FINE) return o;
            if (!(now == x.second)) return wrong("different answer to confirmed request " + std::to_string(x.first));
            compared++;
        }
        now.clear();
        all.clear();
        for (const Request& r : waiting) put_request(all, r);
        return c.send(all) ? FINE : LOST;
    }

    Outcome send_more(std::mt19937_64& rng) {
        std::string s;
        while (waiting.size() < 20) {
            waiting.push_back(make(rng));
            put_request(s, waiting.back());
        }
        return c.send(s) ? FINE : LOST;
    }

    Outcome read_one() {
        now.clear();
        Outcome o = read_answer(waiting.front().id);
        if (o != FINE) return o;
        sure = waiting.front().id;
        for (const Event& e : now) fills += e.kind == FILLED;
        seen[sure] = now;
        sent[sure] = waiting.front();
        if (seen.size() > 40) {
            seen.erase(seen.begin());
            sent.erase(sent.begin());
        }
        waiting.pop_front();
        confirmed++;
        return FINE;
    }
};
