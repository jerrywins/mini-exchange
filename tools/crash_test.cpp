// Kills a real server with `kill -9` again and again while clients trade.
// usage: crash_test SERVER_PROGRAM FOLDER ROUNDS [PORT]
//
// Every client writes down each reply it gets. After each restart it checks that
//   - the server still knows the client's last confirmed request,
//   - sending confirmed requests again gives exactly the same replies as before.
// Then it resends what was unanswered and goes on trading.
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <thread>

#include "../client/client.h"
#include "../server/accounts.h"
#include "../raft/node.h"

using namespace std;

const int USERS = 8;

struct Trader {
    uint32_t user = 0;
    Client c;
    uint64_t id = 0;                    // last id used
    uint64_t sure = 0;                  // last confirmed id
    deque<Request> waiting;             // sent, no reply yet
    vector<Event> now;                  // events of the request being answered
    map<uint64_t, vector<Event>> seen;  // confirmed replies, the newest 40
    map<uint64_t, Request> sent;        // the requests they answer
};

static long confirmed = 0, trades = 0, compared = 0;

static bool fail(const string& s) {
    printf("FAILED: %s\n", s.c_str());
    return false;
}

static void sleep_us(long us) { this_thread::sleep_for(chrono::microseconds(us)); }

static pid_t start_server(const char* prog, const string& acc, const string& port, const string& data) {
    pid_t pid = fork();
    if (pid == 0) {
        if (!freopen("/dev/null", "w", stdout)) _exit(1);
        execl(prog, prog, acc.c_str(), port.c_str(), data.c_str(), (char*)nullptr);
        _exit(127);
    }
    return pid;
}

static void kill_later(pid_t pid, long us) {
    sleep_us(us);
    kill(pid, SIGKILL);
}

static Request make(Trader& t, mt19937_64& rng) {
    Request r;
    r.id = ++t.id;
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

// Reads one whole answer. False if the connection is lost.
static bool read_answer(Trader& t, uint64_t& id) {
    Reply r;
    while (t.c.read(r)) {
        if (r.type == MSG_DONE) {
            id = r.id;
            return true;
        }
        if (r.type <= ORDER && r.e.req != 0) t.now.push_back(r.e);
    }
    return false;
}

static bool reconnect(Trader& t, int port) {
    string token = "token-" + to_string(t.user);
    if (!t.c.login("127.0.0.1", port, t.user, token)) return fail("cannot log in again");
    if (t.c.last_id() < t.sure) {
        return fail("user " + to_string(t.user) + " had request " + to_string(t.sure) + " confirmed, the server knows " +
                    to_string(t.c.last_id()));
    }
    string all;
    for (auto& x : t.sent) put_request(all, x.second);
    if (!t.c.send(all)) return fail("cannot send");
    for (auto& x : t.seen) {
        uint64_t id = 0;
        t.now.clear();
        if (!read_answer(t, id) || id != x.first) return fail("no answer to an old request");
        if (!(t.now == x.second)) return fail("different answer to confirmed request " + to_string(id));
        compared++;
    }
    t.now.clear();
    all.clear();
    for (const Request& r : t.waiting) put_request(all, r);
    return t.c.send(all) || fail("cannot send");
}

// Trades until the server is gone. False only if an answer is wrong.
static bool trade(vector<unique_ptr<Trader>>& all, mt19937_64& rng) {
    while (true) {
        for (auto& t : all) {
            string s;
            while (t->waiting.size() < 20) {
                t->waiting.push_back(make(*t, rng));
                put_request(s, t->waiting.back());
            }
            if (!t->c.send(s)) return true;
        }
        for (auto& t : all) {
            for (int i = 0; i < 10; i++) {
                uint64_t id = 0;
                if (!read_answer(*t, id)) return true;
                if (id != t->waiting.front().id) return fail("answers in the wrong order");
                for (const Event& e : t->now) trades += e.kind == FILLED;
                t->seen[id] = t->now;
                t->sent[id] = t->waiting.front();
                if (t->seen.size() > 40) {
                    t->seen.erase(t->seen.begin());
                    t->sent.erase(t->sent.begin());
                }
                t->now.clear();
                t->sure = id;
                t->waiting.pop_front();
                confirmed++;
            }
        }
    }
}

static bool wait_until_up(pid_t pid, int port) {
    for (int i = 0; i < 5000; i++) {
        Client c;
        if (c.open("127.0.0.1", port)) return true;
        int st;
        if (waitpid(pid, &st, WNOHANG) == pid) return fail("the server did not start, see the message above");
        sleep_us(2000);
    }
    return fail("the server did not start in 10 seconds");
}

static bool run(const char* prog, const string& dir, int rounds, int port, vector<unique_ptr<Trader>>& all) {
    string acc = dir + "/accounts.txt", data = dir + "/data";
    mt19937_64 rng(random_device{}());
    int early = 0;

    for (int i = 1; i <= rounds + 1; i++) {
        // Sometimes kill it while it is still starting.
        if (rng() % 5 == 0) {
            pid_t p = start_server(prog, acc, to_string(port), data);
            kill_later(p, (long)(rng() % 8000));
            waitpid(p, nullptr, 0);
            early++;
        }
        pid_t pid = start_server(prog, acc, to_string(port), data);
        bool ok = wait_until_up(pid, port);
        for (auto& t : all) ok = ok && reconnect(*t, port);
        if (!ok) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            return false;
        }
        if (i > rounds) {  // the last time, stop it normally. It checks the money rules.
            for (auto& t : all) t->c.close();
            kill(pid, SIGTERM);
            int st = 0;
            waitpid(pid, &st, 0);
            printf("%d kills while trading, %d while starting\n", rounds, early);
            return st == 0 || fail("the server found a broken money rule");
        }
        thread killer(kill_later, pid, (long)(rng() % 60000));
        ok = trade(all, rng);
        killer.join();
        waitpid(pid, nullptr, 0);
        if (!ok) return false;
        for (auto& t : all) {
            t->c.close();
            t->now.clear();
        }
        if (i % 100 == 0) {
            printf("  %d kills, %ld requests confirmed\n", i, confirmed);
            fflush(stdout);
        }
    }
    return false;
}

int main(int argc, char** argv) {
    if (argc < 4) {
        printf("usage: crash_test SERVER_PROGRAM FOLDER ROUNDS [PORT]\n");
        return 1;
    }
    string dir = argv[2];
    setenv("SNAP_EVERY", "3000", 0);  // take many snapshots, so kills hit them too

    ofstream acc(dir + "/accounts.txt");
    vector<unique_ptr<Trader>> all;
    for (uint32_t u = 1; u <= USERS; u++) {
        acc << u << " token-" << u << " 1000000000 100000 100000 100000\n";
        all.push_back(unique_ptr<Trader>(new Trader));
        all.back()->user = u;
    }
    acc.close();

    if (!run(argv[1], dir, atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 9200, all)) return 1;

    // Read the files once more without the server.
    RealDisk disk;
    Engine eng;
    Node node(0, 1, disk);
    string msg;
    if (!disk.open(dir + "/data", msg) || !node.open(eng, msg)) return !fail(msg);
    if (!node.settle()) return !fail("cannot write");
    vector<string> files;
    if (!disk.list(files) || files.size() > 9) return !fail("old files are not cleaned up");
    for (auto& t : all) {
        if (eng.last_id(t->user) < t->sure) return !fail("a confirmed request is missing from the files");
    }
    printf("%ld requests confirmed, %ld fills, %ld old answers compared\n", confirmed, trades, compared);
    printf("PASSED: no confirmed request was lost or changed\n");
    return 0;
}
