#include <csignal>
#include <cstdio>
#include <cstdlib>

#include "server.h"

using namespace std;

static atomic<bool> stop(false);

static void on_signal(int) { stop = true; }

int main(int argc, char** argv) {
    if (argc < 3 || argc > 4) {
        printf("usage: server ACCOUNTS_FILE PORT [ADDRESS]\n");
        printf("The address is 127.0.0.1 if you leave it out: only this computer can connect.\n");
        return 1;
    }
    Engine eng;
    Tokens tokens;
    string msg;
    if (!load_accounts(argv[1], eng, tokens, msg)) {
        fprintf(stderr, "%s\n", msg.c_str());
        return 1;
    }
    Server s(eng, tokens);
    if (!s.start(argc == 4 ? argv[3] : "127.0.0.1", atoi(argv[2]), msg)) {
        fprintf(stderr, "%s\n", msg.c_str());
        return 1;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    printf("Exchange is open on port %d with %zu users. Press Ctrl+C to stop.\n", s.port(), tokens.size());
    fflush(stdout);

    s.run(stop);

    bool ok = eng.check(msg);
    printf("\nStopped after %ld requests. ", s.done);
    printf("%s\n", ok ? "All money rules hold." : ("BROKEN RULE: " + msg).c_str());
    return ok ? 0 : 1;
}
