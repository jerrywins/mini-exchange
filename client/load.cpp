// Load generator: many clients send requests on a fixed schedule.
//
// The schedule does not wait for the server. If the server is slow, requests pile up
// and the waiting time counts, because time is measured from when a request was DUE,
// not from when it was sent. Waiting for each reply would hide the worst delays.
//
// If the leader dies, the clients find the new one and send again what was unanswered.
// That time counts as well.
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <random>

#include "../server/net.h"
#include "client.h"

using namespace std;

const size_t MAX_WAITING = 500;  // unanswered requests per client, see docs/messages.md

static int64_t now_ns() {
    return chrono::duration_cast<chrono::nanoseconds>(chrono::steady_clock::now().time_since_epoch()).count();
}

struct Sent {
    Request r;
    int64_t due = 0;
};

struct Trader {
    Client c;
    uint32_t user = 0;
    uint64_t id = 0;
    bool up = false;
    string out;              // bytes not sent yet
    deque<int64_t> due;      // scheduled, not sent yet
    deque<Sent> waiting;     // sent, not answered
    deque<uint64_t> orders;  // own order ids, oldest first
};

struct Stats {
    vector<double> ms;
    long trades = 0, rejects = 0, lost = 0;
    int64_t last_reply = 0;
    double gap = 0;  // longest time without any reply, in ms
};

// New limit and market orders near Rs 100. Old orders are cancelled.
static Request make(Trader& t, mt19937_64& rng) {
    Request r;
    r.id = ++t.id;
    if (t.orders.size() >= 20) {
        r.kind = CANCEL;
        r.target = t.orders.front();
        t.orders.pop_front();
        return r;
    }
    r.kind = NEW;
    r.stock = (uint16_t)(rng() % STOCKS);
    r.side = (uint8_t)(rng() % 2);
    r.type = rng() % 10 == 0 ? MARKET : LIMIT;
    r.price = 9950 + (int64_t)(rng() % 101);
    r.qty = 1 + (int64_t)(rng() % 20);
    t.orders.push_back(r.id);
    return r;
}

static bool blocked() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

static bool send_some(Trader& t, mt19937_64& rng) {
    while (!t.due.empty() && t.waiting.size() < MAX_WAITING) {
        Sent s;
        s.r = make(t, rng);
        s.due = t.due.front();
        t.due.pop_front();
        put_request(t.out, s.r);
        t.waiting.push_back(s);
    }
    if (t.out.empty()) return true;
    ssize_t n = send(t.c.fd(), t.out.data(), t.out.size(), 0);
    if (n < 0) return blocked();
    t.out.erase(0, (size_t)n);
    return true;
}

static bool read_some(Trader& t, Stats& s) {
    char tmp[65536];
    ssize_t n = recv(t.c.fd(), tmp, sizeof(tmp), 0);
    if (n < 0) return blocked();
    if (n == 0) return false;
    int64_t now = now_ns();
    t.c.in.append(tmp, (size_t)n);
    Reply r;
    Got g;
    while ((g = t.c.take(r)) == GOT_ONE) {
        if (r.type == MSG_DONE) {
            if (t.waiting.empty() || t.waiting.front().r.id != r.id) return false;
            s.ms.push_back((double)(now - t.waiting.front().due) / 1e6);
            s.gap = max(s.gap, (double)(now - s.last_reply) / 1e6);
            s.last_reply = now;
            t.waiting.pop_front();
        } else if (r.type == MSG_NOT_LEADER) {
            return false;
        } else if (r.type == FILLED && r.e.req != 0) {
            s.trades++;
        } else if (r.type == REJECTED && r.e.why != NOT_OPEN) {
            s.rejects++;
        }
    }
    return g != GOT_BAD;
}

// Logs in, also after a lost connection.
static bool come_up(Trader& t, const vector<Address>& group, int& leader, Poller& poller, map<int, Trader*>& by_fd,
                    int ms) {
    if (!t.c.login(group, leader, t.user, "token-" + to_string(t.user), ms)) return false;
    if (t.id == 0) t.id = t.c.last_id();
    t.out.clear();
    for (const Sent& s : t.waiting) put_request(t.out, s.r);
    set_nonblock(t.c.fd());
    poller.add(t.c.fd());
    by_fd[t.c.fd()] = &t;
    t.up = true;
    return true;
}

static void go_down(Trader& t, Poller& poller, map<int, Trader*>& by_fd) {
    poller.remove(t.c.fd());
    by_fd.erase(t.c.fd());
    t.c.close();
    t.up = false;
}

static double at(const vector<double>& v, double part) {
    return v[min(v.size() - 1, (size_t)((double)v.size() * part))];
}

int main(int argc, char** argv) {
    vector<Address> group;
    if (argc < 5 || argc > 6 || !parse_addresses(argv[1], group)) {
        printf("usage: load ADDRESS:PORT[,ADDRESS:PORT,...] CLIENTS REQUESTS_PER_SECOND SECONDS [live]\n");
        printf("Uses users 1 to CLIENTS with tokens token-1, token-2, ... from make_accounts.\n");
        printf("live prints one line per second.\n");
        return 1;
    }
    int clients = atoi(argv[2]);
    long rate = atol(argv[3]), secs = atol(argv[4]);
    bool live = argc == 6;
    if (clients < 1 || rate < 1 || secs < 1) {
        printf("clients, rate and seconds must be at least 1\n");
        return 1;
    }
    raise_fd_limit();

    vector<unique_ptr<Trader>> all;
    map<int, Trader*> by_fd;
    Poller poller;
    int leader = 0;
    for (int i = 1; i <= clients; i++) {
        unique_ptr<Trader> t(new Trader);
        t->user = (uint32_t)i;
        if (!come_up(*t, group, leader, poller, by_fd, 10000)) {
            printf("client %d cannot log in\n", i);
            return 1;
        }
        all.push_back(std::move(t));
    }

    mt19937_64 rng(1);
    Stats s;
    long total = rate * secs, next = 0;
    s.ms.reserve((size_t)total);
    vector<Ready> ready;
    int64_t start = now_ns();
    s.last_reply = start;
    int64_t give_up = start + (secs + 20) * 1000000000LL;
    int64_t try_again = 0;
    long shown = 0;     // seconds printed
    size_t before = 0;  // replies until then
    string note;

    // This loop never sleeps, so requests go out on time. It uses one full core.
    while ((long)s.ms.size() < total) {
        int64_t now = now_ns();
        if (now > give_up) break;
        while (next < total) {
            int64_t due = start + next * 1000000000LL / rate;
            if (due > now) break;
            all[(size_t)(next % clients)]->due.push_back(due);
            next++;
        }

        bool some_down = false;
        for (auto& t : all) {
            if (t->up && !send_some(*t, rng)) go_down(*t, poller, by_fd), s.lost++;
            some_down = some_down || !t->up;
        }
        if (some_down && now >= try_again) {
            if (group.size() == 1) {
                printf("LOST THE SERVER after %zu replies\n", s.ms.size());
                return 1;
            }
            for (auto& t : all) {
                // If one cannot find a leader, the others cannot either. Wait a little.
                if (!t->up && !come_up(*t, group, leader, poller, by_fd, 0)) break;
            }
            try_again = now_ns() + 5000000;
        }
        poller.wait(0, ready);
        for (const Ready& r : ready) {
            auto it = by_fd.find(r.fd);
            if (it != by_fd.end() && !read_some(*it->second, s)) go_down(*it->second, poller, by_fd), s.lost++;
        }

        if (live && now - start >= (shown + 1) * 1000000000LL) {
            shown++;
            size_t got = s.ms.size() - before;
            double worst = got ? *max_element(s.ms.begin() + (long)before, s.ms.end()) : 0;
            printf("second %3ld   answered %6zu   slowest %8.1f ms   leader: %s\n", shown, got, worst,
                   some_down ? "looking..." : ("server " + to_string(leader + 1)).c_str());
            fflush(stdout);
            before = s.ms.size();
        }
    }
    double took = (double)(now_ns() - start) / 1e9;

    if (s.ms.empty()) {
        printf("no replies\n");
        return 1;
    }
    sort(s.ms.begin(), s.ms.end());
    printf("%d clients, asked for %ld requests/s for %ld s\n", clients, rate, secs);
    printf("answered %zu of %ld, %.0f requests/s\n", s.ms.size(), total, (double)s.ms.size() / took);
    printf("%ld trades, %ld rejected (not counting cancels of closed orders)\n", s.trades, s.rejects);
    printf("delay in ms: p50 %.3f  p90 %.3f  p99 %.3f  p99.9 %.3f  max %.3f\n", at(s.ms, 0.5), at(s.ms, 0.9),
           at(s.ms, 0.99), at(s.ms, 0.999), s.ms.back());
    if (s.lost) printf("connections lost %ld times, longest time without any reply %.0f ms\n", s.lost, s.gap);
    return (long)s.ms.size() == total ? 0 : 1;
}
