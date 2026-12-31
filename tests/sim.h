#pragma once
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../raft/node.h"
#include "fake_disk.h"
#include "random_orders.h"

// A whole group of servers in one program, with a fake network, fake disks and a fake
// clock. Everything comes from one seed, so a failure can be repeated exactly.
//
// The simulator sees everything at once, so after every step it can check:
//   - there is never more than one leader in a term,
//   - every server handles the same request at the same position,
//   - the state is the same on every server at the same position,
//   - a client never gets two different answers to one request.
// If any of these breaks, `error` says what happened. It stays empty otherwise.

struct Trouble {
    int drop = 0;       // messages lost, in percent
    int repeat = 0;     // messages delivered twice, in percent
    int max_delay = 1;  // ticks. More than 1 also changes the order
    int crash = 0;      // chance per tick for a crash, in 1/10000
    int split = 0;      // chance per tick that the network changes, in 1/10000
};

class Sim {
public:
    Sim(int count, uint64_t seed, uint64_t snap_every)
        : n(count), every(snap_every), rng(seed), gen(seed + 1, USERS), servers((size_t)count) {
        for (int i = 0; i < n; i++) {
            servers[i].disk.reset(new FakeDisk(rng()));
            for (int k = 0; k < n; k++) cut[i][k] = false;
            boot(i);
        }
    }

    static const int USERS = 5;
    std::string error;
    Trouble trouble;
    long crashes = 0, splits = 0, elections = 0, snaps_sent = 0, replies = 0, replaced = 0;

    // One tick of 10 ms.
    void run(int ticks) {
        for (int t = 0; t < ticks && error.empty(); t++) {
            time++;
            make_trouble();
            send_orders();
            deliver();
            for (int i = 0; i < n; i++) {
                Server& s = servers[i];
                if (!s.node) {
                    if (time >= s.back_at) boot(i);
                    continue;
                }
                s.node->tick();
                round(i);
            }
        }
    }

    // No more trouble, and everyone is back.
    void heal() {
        trouble = Trouble();
        for (int i = 0; i < n; i++) {
            for (int k = 0; k < n; k++) cut[i][k] = false;
            servers[i].disk->ops_left = -1;
            if (!servers[i].node) boot(i);
        }
    }

    // After heal(): there must be a leader, new orders must work, and all must agree.
    void expect_recovery() {
        int ticks = 0;
        while (leader() < 0 && ticks++ < 1000 && error.empty()) run(1);
        if (leader() < 0) return fail("no leader 10 seconds after all trouble ended");
        sending = true;
        uint64_t before = truth.size();
        // A returning server may still cause an election or two.
        for (ticks = 0; ticks < 1000 && truth.size() < before + 100 && error.empty(); ticks++) run(1);
        if (error.empty() && truth.size() < before + 100) return fail("orders do not go through after all trouble ended");
        sending = false;
        run(400);
        if (!error.empty()) return;
        for (int i = 0; i < n; i++) {
            std::string bad;
            if (servers[i].eng->last_index() != truth.size()) return fail("server " + std::to_string(i) + " did not catch up");
            if (servers[i].eng->hash() != servers[0].eng->hash()) return fail("different states at the end");
            if (!servers[i].eng->check(bad)) return fail(bad);
        }
    }

    // The leader that can answer clients, the newest one if an old one is still around.
    int leader() const {
        int best = -1;
        for (int i = 0; i < n; i++) {
            const Server& s = servers[i];
            if (!s.node || !s.node->raft.is_ready()) continue;
            if (best < 0 || s.node->raft.term() > servers[best].node->raft.term()) best = i;
        }
        return best;
    }

    void crash(int i, bool power) {
        Server& s = servers[i];
        s.node.reset();
        if (power) s.disk->restart();
        else s.disk->restart_program();
        s.back_at = time + (long)(rng() % 100);
        crashes++;
    }

    void isolate(int i, bool off) {
        for (int k = 0; k < n; k++) cut[i][k] = cut[k][i] = off && k != i;
    }

    void stay_down(int i, long ticks) { servers[i].back_at = time + ticks; }
    Raft& raft(int i) { return servers[i].node->raft; }
    uint64_t position(int i) const { return servers[i].eng->last_index(); }
    uint64_t agreed() const { return truth.size(); }

    bool sending = true;
    int orders_per_tick = 2;

private:
    struct Server {
        std::unique_ptr<FakeDisk> disk;
        std::unique_ptr<Engine> eng;
        std::unique_ptr<Node> node;  // null while it is down
        long back_at = 0;
    };

    void fail(const std::string& s) {
        if (error.empty()) error = s + " (tick " + std::to_string(time) + ")";
    }

    void boot(int i) {
        Server& s = servers[i];
        s.eng.reset(new Engine);
        for (uint32_t u = 1; u <= USERS; u++) s.eng->add_user(u, 5000000, std::vector<int64_t>(STOCKS, 300));
        s.node.reset(new Node(i, n, *s.disk, every, false, rng()));
        std::string msg;
        if (s.node->open(*s.eng, msg)) {
            round(i);
            return;
        }
        if (s.disk->power) return fail("server " + std::to_string(i) + " cannot start: " + msg);
        crash(i, rng() % 2);  // it failed again while starting
    }

    void make_trouble() {
        if ((int)(rng() % 10000) < trouble.crash) {
            Server& s = servers[rng() % n];
            // Let it die in the middle of some later disk call.
            if (s.node && s.disk->ops_left < 0) s.disk->ops_left = (long)(rng() % 12);
        }
        if ((int)(rng() % 10000) < trouble.split) {
            splits++;
            for (int i = 0; i < n; i++) {
                for (int k = 0; k < n; k++) cut[i][k] = false;
            }
            int kind = (int)(rng() % 4);
            if (kind == 1) isolate((int)(rng() % n), true);
            if (kind == 2) {  // one direction only
                int i = (int)(rng() % n), k = (int)(rng() % n);
                cut[i][k] = i != k;
            }
            if (kind == 3) {  // two halves
                for (int i = 0; i < n; i++) side[i] = (int)(rng() % 2);
                for (int i = 0; i < n; i++) {
                    for (int k = 0; k < n; k++) cut[i][k] = side[i] != side[k];
                }
            }
        }
    }

    // Clients try any server that thinks it is the leader, also an outdated one.
    void send_orders() {
        if (!sending) return;
        for (int k = 0; k < orders_per_tick; k++) {
            Request r = gen.next();
            for (int i = 0; i < n; i++) {
                if (servers[i].node && servers[i].node->raft.is_leader() && rng() % 4) servers[i].node->propose(r);
            }
        }
    }

    void post(std::vector<Msg>& msgs) {
        for (const Msg& m : msgs) {
            if (cut[m.from][m.to] || (int)(rng() % 100) < trouble.drop) continue;
            if (m.kind == SNAP) snaps_sent++;
            int copies = (int)(rng() % 100) < trouble.repeat ? 2 : 1;
            for (int c = 0; c < copies; c++) mail.insert({time + 1 + (long)(rng() % trouble.max_delay), m});
        }
    }

    void deliver() {
        while (!mail.empty() && mail.begin()->first <= time) {
            Msg m = mail.begin()->second;
            mail.erase(mail.begin());
            if (servers[m.to].node && !cut[m.from][m.to]) servers[m.to].node->step(m);
        }
    }

    // What the real server does in one round.
    void round(int i) {
        Node& nd = *servers[i].node;
        std::vector<Msg> out;
        nd.begin(out);
        post(out);
        if (!nd.save(out)) return crash(i, rng() % 2);
        post(out);
        check_leader(i);
        bool answering = nd.raft.is_leader();
        Applied a;
        while (error.empty() && nd.next(a)) check(i, a, answering);
        if (error.empty() && !nd.finish()) crash(i, rng() % 2);
    }

    void check_leader(int i) {
        Raft& r = servers[i].node->raft;
        if (!r.is_leader()) return;
        if (!leaders.count(r.term())) {
            leaders[r.term()] = i;
            elections++;
        }
        if (leaders[r.term()] != i) fail("two leaders in term " + std::to_string(r.term()));
    }

    static bool same(const Entry& a, const Entry& b) {
        const Request &x = a.r, &y = b.r;
        return a.term == b.term && x.kind == y.kind && x.user == y.user && x.id == y.id && x.target == y.target &&
               x.stock == y.stock && x.side == y.side && x.type == y.type && x.price == y.price && x.qty == y.qty;
    }

    void check(int i, const Applied& a, bool answering) {
        std::string who = "server " + std::to_string(i) + " at position " + std::to_string(a.index);
        if (a.index == truth.size() + 1) truth.push_back(a.entry);  // the first one to get here
        else if (a.index > truth.size()) return fail(who + " is ahead of everything that was agreed");
        else if (!same(truth[a.index - 1], a.entry)) return fail(who + " has a different request");

        if (a.index % 100 == 0) {
            uint64_t h = servers[i].eng->hash();
            if (!hashes.count(a.index)) hashes[a.index] = h;
            if (hashes[a.index] != h) return fail(who + " has a different state");
        }
        if (!answering || a.entry.r.kind == NOOP || a.entry.r.user > USERS) return;
        replies++;
        std::vector<Event> mine;
        for (const Event& e : a.events) {
            if (e.user == a.entry.r.user && e.req == a.entry.r.id) mine.push_back(e);
        }
        if (mine.empty()) return fail(who + " gave no answer");
        if (mine[0].why == OLD_ID) return;
        auto key = std::make_pair(a.entry.r.user, a.entry.r.id);
        if (!answers.count(key)) answers[key] = mine;
        if (!(answers[key] == mine)) fail(who + " answered the same request differently");
    }

    const int n;
    uint64_t every;
    std::mt19937_64 rng;
    RandomOrders gen;
    long time = 0;
    std::vector<Server> servers;
    bool cut[7][7];  // cut[a][b]: nothing gets from a to b
    int side[7] = {};
    std::multimap<long, Msg> mail;

    std::vector<Entry> truth;  // what was agreed at each position
    std::map<uint64_t, int> leaders;
    std::map<uint64_t, uint64_t> hashes;
    std::map<std::pair<uint32_t, uint64_t>, std::vector<Event>> answers;
};
