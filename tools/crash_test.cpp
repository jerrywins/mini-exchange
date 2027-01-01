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
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>

#include "../server/accounts.h"
#include "../raft/node.h"
#include "careful_trader.h"

using namespace std;

const int USERS = 8;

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

static bool reconnect(CarefulTrader& t, int port) {
    string token = "token-" + to_string(t.user);
    if (!t.c.login("127.0.0.1", port, t.user, token)) return fail("cannot log in again");
    Outcome o = t.compare_and_resend();
    return o == FINE || fail(o == WRONG ? t.problem : "the server stopped by itself");
}

// Trades until the server is gone. False only if an answer is wrong.
static bool trade(vector<unique_ptr<CarefulTrader>>& all, mt19937_64& rng) {
    while (true) {
        for (auto& t : all) {
            if (t->send_more(rng) == LOST) return true;
        }
        for (auto& t : all) {
            for (int i = 0; i < 10; i++) {
                Outcome o = t->read_one();
                if (o == WRONG) return fail(t->problem);
                if (o == LOST) return true;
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

static bool run(const char* prog, const string& dir, int rounds, int port, vector<unique_ptr<CarefulTrader>>& all) {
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
        long confirmed = 0;
        for (auto& t : all) {
            t->c.close();
            confirmed += t->confirmed;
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
    vector<unique_ptr<CarefulTrader>> all;
    for (uint32_t u = 1; u <= USERS; u++) {
        acc << u << " token-" << u << " 1000000000 100000 100000 100000\n";
        all.push_back(unique_ptr<CarefulTrader>(new CarefulTrader));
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
    long confirmed = 0, trades = 0, compared = 0;
    for (auto& t : all) {
        confirmed += t->confirmed;
        trades += t->fills;
        compared += t->compared;
        if (eng.last_id(t->user) < t->sure) return !fail("a confirmed request is missing from the files");
    }
    printf("%ld requests confirmed, %ld fills, %ld old answers compared\n", confirmed, trades, compared);
    printf("PASSED: no confirmed request was lost or changed\n");
    return 0;
}
