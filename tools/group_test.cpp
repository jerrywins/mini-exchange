// Runs a real group of three servers and attacks it while clients trade.
// usage: group_test SERVER_PROGRAM FOLDER ROUNDS [FIRST_PORT]
//
// Each round does one of these:
//   - kill the leader with kill -9 and start it again later,
//   - kill a follower,
//   - kill two servers at once, so trading must stop until one is back,
//   - freeze the leader. It wakes up later and still believes it leads,
//   - kill all three.
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <thread>

#include "careful_trader.h"

using namespace std;

const int USERS = 8;
const int N = 3;

static string prog, dir;
static pid_t pids[N];
static vector<Address> group;
static atomic<int> leader{0};
static atomic<bool> stop{false}, broken{false};
static atomic<int64_t> last_answer{0};

static int64_t now_ms() {
    return chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count();
}

static void wait_ms(long ms) { this_thread::sleep_for(chrono::milliseconds(ms)); }

static void start_server(int i) {
    string number = to_string(i + 1), log = dir + "/server-" + number + ".txt";
    pid_t p = fork();
    if (p == 0) {
        if (!freopen(log.c_str(), "a", stdout) || !freopen(log.c_str(), "a", stderr)) _exit(1);
        execl(prog.c_str(), prog.c_str(), (dir + "/accounts.txt").c_str(), "group", (dir + "/group.txt").c_str(),
              number.c_str(), (dir + "/data-" + number).c_str(), (char*)nullptr);
        _exit(127);
    }
    pids[i] = p;
}

static void kill_server(int i) {
    kill(pids[i], SIGKILL);
    waitpid(pids[i], nullptr, 0);
}

// Each client runs in its own thread, so one that waits does not stop the others.
static void trade(CarefulTrader* t, uint64_t seed) {
    mt19937_64 rng(seed);
    string token = "token-" + to_string(t->user);
    while (!broken) {
        int guess = leader;
        if (!t->c.login(group, guess, t->user, token, 500)) {
            if (stop) break;
            leader = guess;
            continue;
        }
        leader = guess;
        Outcome o = t->compare_and_resend();
        while (o == FINE && !broken) {
            if (stop && t->waiting.empty()) return;
            if (!stop) o = t->send_more(rng);
            for (int i = 0; i < 10 && o == FINE && !t->waiting.empty(); i++) {
                o = t->read_one();
                if (o == FINE) last_answer = now_ms();
            }
        }
        if (o == WRONG) broken = true;
    }
}

// Waits until clients get new answers. Returns how long it took, -1 if it never happened.
static long until_trading(int64_t since) {
    while (now_ms() - since < 15000 && !broken) {
        // Answers that were already on their way do not count.
        if (last_answer > since + 100) return (long)(last_answer - since);
        wait_ms(1);
    }
    return -1;
}

static bool fail(const string& s) {
    printf("FAILED: %s\n", s.c_str());
    return false;
}

static bool attack(int rounds, vector<long>& pauses) {
    mt19937_64 rng(random_device{}());
    int count[5] = {};
    for (int i = 1; i <= rounds && !broken; i++) {
        wait_ms(200 + (long)(rng() % 400));
        int l = leader, k = (int)(rng() % 10), kind;
        int64_t t = now_ms();
        if (k < 5) {
            kind = 0;
            kill_server(l);
            long ms = until_trading(t);
            if (ms < 0) return fail("no trading 15 seconds after the leader died");
            pauses.push_back(ms);
            wait_ms((long)(rng() % 300));
            start_server(l);
        } else if (k < 7) {
            kind = 1;
            int f = (l + 1 + (int)(rng() % 2)) % N;
            kill_server(f);
            if (until_trading(t) < 0) return fail("no trading after a follower died");
            wait_ms((long)(rng() % 500));
            start_server(f);
        } else if (k < 8) {
            kind = 2;
            int f = (l + 1 + (int)(rng() % 2)) % N;
            kill_server(l);
            kill_server(f);
            wait_ms(300);
            int64_t before = last_answer;
            wait_ms(500);
            if (last_answer != before) return fail("one server alone confirmed orders");
            t = now_ms();
            start_server(f);
            if (until_trading(t) < 0) return fail("no trading with two of three servers");
            start_server(l);
        } else if (k < 9) {
            kind = 3;
            kill(pids[l], SIGSTOP);
            if (until_trading(t) < 0) return fail("no trading while the leader was frozen");
            wait_ms((long)(rng() % 500));
            kill(pids[l], SIGCONT);
        } else {
            kind = 4;
            for (int s = 0; s < N; s++) kill_server(s);
            t = now_ms();
            for (int s = 0; s < N; s++) start_server(s);
            if (until_trading(t) < 0) return fail("no trading after all three were restarted");
        }
        count[kind]++;
        // All three should be up again before the next attack.
        wait_ms(300);
        for (int s = 0; s < N; s++) {
            if (waitpid(pids[s], nullptr, WNOHANG) != 0) {
                return fail("server " + to_string(s + 1) + " stopped by itself, see server-" + to_string(s + 1) + ".txt");
            }
        }
        if (i % 25 == 0) {
            printf("  %d attacks\n", i);
            fflush(stdout);
        }
    }
    printf("leader killed %d times, follower %d, two at once %d, leader frozen %d, all three %d\n", count[0], count[1],
           count[2], count[3], count[4]);
    return true;
}

// The line a server prints when it stops: "position N state H ...".
static string last_state(int i) {
    ifstream in(dir + "/server-" + to_string(i + 1) + ".txt");
    string line, found;
    while (getline(in, line)) {
        if (line.compare(0, 9, "position ") == 0) found = line.substr(0, line.find("Stopped"));
        if (line.find("BROKEN") != string::npos) return line;
    }
    size_t end = found.find("\n");
    return found.substr(0, end);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        printf("usage: group_test SERVER_PROGRAM FOLDER ROUNDS [FIRST_PORT]\n");
        return 1;
    }
    prog = argv[1];
    dir = argv[2];
    int rounds = atoi(argv[3]), port = argc > 4 ? atoi(argv[4]) : 9300;
    setenv("SNAP_EVERY", "5000", 0);  // many snapshots, so slow servers need them

    ofstream acc(dir + "/accounts.txt"), g(dir + "/group.txt");
    for (int u = 1; u <= USERS; u++) acc << u << " token-" << u << " 1000000000 100000 100000 100000\n";
    g << "secret only-for-this-test-" << getpid() << "\n";
    for (int i = 0; i < N; i++) {
        Address a;
        a.host = "127.0.0.1";
        a.port = port + i;
        a.link = port + 10 + i;
        group.push_back(a);
        g << "server " << a.host << " " << a.port << " " << a.link << "\n";
    }
    acc.close();
    g.close();

    for (int i = 0; i < N; i++) start_server(i);
    vector<unique_ptr<CarefulTrader>> all;
    vector<thread> ts;
    for (uint32_t u = 1; u <= USERS; u++) {
        all.push_back(unique_ptr<CarefulTrader>(new CarefulTrader));
        all.back()->user = u;
        all.back()->c.set_patience(1000);  // a frozen server must not hold us up
        ts.push_back(thread(trade, all.back().get(), (uint64_t)random_device{}()));
    }
    vector<long> pauses;
    bool ok = until_trading(now_ms()) >= 0 || fail("trading never started");
    ok = ok && attack(rounds, pauses);

    // Let the clients finish, give the followers a moment, then stop all at once.
    stop = true;
    for (thread& t : ts) t.join();
    long confirmed = 0, fills = 0, compared = 0;
    for (auto& t : all) {
        if (!t->problem.empty()) ok = fail(t->problem);
        if (ok && !t->waiting.empty()) ok = fail("some requests were never answered");
        confirmed += t->confirmed;
        fills += t->fills;
        compared += t->compared;
    }
    wait_ms(1500);
    for (int i = 0; i < N; i++) kill(pids[i], SIGCONT), kill(pids[i], SIGTERM);
    for (int i = 0; i < N; i++) {
        int st = 0;
        waitpid(pids[i], &st, 0);
        if (ok && st != 0) ok = fail("server " + to_string(i + 1) + " did not stop cleanly");
    }
    string s = last_state(0);
    for (int i = 0; ok && i < N; i++) {
        string x = last_state(i);
        if (!s.empty() && x == s) continue;
        size_t a = s.find(" state"), b = x.find(" state");
        bool behind = s.substr(0, a) != x.substr(0, b);
        ok = fail("server " + to_string(i + 1) + (behind ? " did not catch up: " : " HAS A DIFFERENT STATE: ") + x +
                  " and server 1: " + s);
    }
    if (!ok) return 1;

    printf("%ld requests confirmed, %ld fills, %ld old answers compared\n", confirmed, fills, compared);
    printf("all three servers ended at %s\n", s.c_str());
    if (!pauses.empty()) {
        sort(pauses.begin(), pauses.end());
        printf("trading resumed after the leader died: half within %ld ms, slowest %ld ms\n", pauses[pauses.size() / 2],
               pauses.back());
    }
    printf("PASSED: no confirmed request was lost or changed\n");
    return 0;
}
