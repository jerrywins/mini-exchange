#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "server.h"

using namespace std;

static atomic<bool> stop(false);

static void on_signal(int) { stop = true; }

static int error(const string& msg) {
    fprintf(stderr, "%s\n", msg.c_str());
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        printf("usage: server ACCOUNTS_FILE PORT DATA_FOLDER [ADDRESS]\n");
        printf("DATA_FOLDER keeps the orders. Write none to save nothing.\n");
        printf("The address is 127.0.0.1 if you leave it out: only this computer can connect.\n");
        return 1;
    }
    Engine eng;
    Tokens tokens;
    string msg, folder = argv[3];
    if (!load_accounts(argv[1], eng, tokens, msg)) return error(msg);

    RealDisk real;
    NoDisk none;
    bool saving = folder != "none";
    uint64_t every = UINT64_MAX;  // never take a snapshot
    if (saving) {
        const char* n = getenv("SNAP_EVERY");
        long k = n ? atol(n) : 1000000;
        if (k < 1) return error("SNAP_EVERY must be at least 1");
        every = (uint64_t)k;
        if (!real.open(folder, msg)) return error(msg);
    }
    Disk& disk = saving ? (Disk&)real : (Disk&)none;
    Node node(0, 1, disk, every);
    if (!node.open(eng, msg)) return error(msg);
    if (!node.settle()) return error("cannot write to the data folder");
    if (!node.store.warning.empty()) fprintf(stderr, "Warning: %s\n", node.store.warning.c_str());
    for (const auto& t : tokens) {
        if (!eng.has_user(t.first)) {
            return error("user " + to_string(t.first) + " is in the accounts file but not in " + folder +
                         ". Accounts are only read on the first start.");
        }
    }
    if (saving && eng.last_index() == 1) {
        printf("New exchange in %s.\n", folder.c_str());
    } else if (saving) {
        printf("Restored %llu entries, %zu of them from the log.\n", (unsigned long long)(eng.last_index() - 1),
               node.store.replayed);
    }
    if (node.store.dropped) printf("Dropped an unfinished last batch. Nobody had a reply to it.\n");

    Server s(eng, tokens, node);
    node.writes = 0;
    if (!s.start(argc == 5 ? argv[4] : "127.0.0.1", atoi(argv[2]), msg)) return error(msg);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("Exchange is open on port %d with %zu users. Press Ctrl+C to stop.\n", s.port(), tokens.size());
    fflush(stdout);

    s.run(stop);

    if (s.disk_failed) {
        return error("\nTHE DISK FAILED. Stopped without answering the last requests.");
    }
    bool ok = eng.check(msg);
    printf("\nStopped after %ld requests", s.done);
    if (saving && node.writes) {
        printf(" in %ld disk writes (%.1f per write)", node.writes, (double)s.done / (double)node.writes);
        if (node.store.longest_pause > 0) printf(", longest snapshot pause %.1f ms", node.store.longest_pause);
    }
    printf(". %s\n", ok ? "All money rules hold." : ("BROKEN RULE: " + msg).c_str());
    return ok ? 0 : 1;
}
