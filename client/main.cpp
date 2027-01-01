// Trade by typing commands.
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <sstream>

#include "client.h"

using namespace std;

static const char* reason(uint8_t why) {
    if (why == BAD_STOCK) return "no such stock";
    if (why == BAD_PRICE) return "bad price";
    if (why == BAD_QTY) return "bad quantity";
    if (why == NO_CASH) return "not enough cash";
    if (why == NO_SHARES) return "not enough shares";
    if (why == OLD_ID) return "request id is too old";
    if (why == NOT_OPEN) return "you have no such open order";
    if (why == NOT_FOUND) return "no such order";
    if (why == ASKED) return "you asked for it";
    if (why == SELF_TRADE) return "it would trade with your own order";
    if (why == NO_MATCH) return "nobody offers that price";
    return "not allowed";
}

// 12345 paise -> 123.45
static string rupees(int64_t p) {
    char s[40];
    snprintf(s, sizeof(s), "%lld.%02lld", (long long)(p / 100), (long long)(p % 100));
    return s;
}

// "123.4" -> 12340 paise. No double, so no rounding.
static bool parse_price(const string& s, int64_t& p) {
    size_t dot = s.find('.');
    string a = s.substr(0, dot);
    string b = dot == string::npos ? "" : s.substr(dot + 1);
    if (a.empty() || a.size() > 9 || b.size() > 2) return false;
    while (b.size() < 2) b += '0';
    p = 0;
    for (char c : a + b) {
        if (c < '0' || c > '9') return false;
        p = p * 10 + (c - '0');
    }
    return true;
}

static void show(const Event& e) {
    unsigned long long id = e.order;
    long long qty = e.qty, left = e.left;
    const char* side = e.side == BUY ? "buy" : "sell";
    if (e.kind == ACCEPTED) {
        printf("  order %llu accepted: %s %lld of stock %d at Rs %s\n", id, side, qty, e.stock, rupees(e.price).c_str());
    } else if (e.kind == REJECTED) {
        printf("  rejected: %s\n", reason(e.why));
    } else if (e.kind == FILLED) {
        printf("  order %llu %s %lld at Rs %s, %lld left\n", id, e.side == BUY ? "bought" : "sold", qty,
               rupees(e.price).c_str(), left);
    } else if (e.kind == CANCELLED) {
        printf("  order %llu: %lld cancelled, %s\n", id, qty, reason(e.why));
    } else if (e.kind == CASH) {
        printf("  cash: Rs %s free, Rs %s reserved\n", rupees(e.free).c_str(), rupees(e.held).c_str());
    } else if (e.kind == SHARES) {
        printf("  stock %d: %lld free, %lld reserved\n", e.stock, (long long)e.free, (long long)e.held);
    } else if (e.kind == ORDER) {
        printf("  order %llu: %s %lld of stock %d at Rs %s, %lld filled, %lld left\n", id, side, qty, e.stock,
               rupees(e.price).c_str(), (long long)e.filled, left);
    }
}

static void help() {
    printf("  buy STOCK QTY PRICE     sell STOCK QTY PRICE     (example: buy 0 12 101.50)\n");
    printf("  mbuy STOCK QTY WORST    msell STOCK QTY WORST    market order with a worst price\n");
    printf("  cancel ORDER    status ORDER    balance    help    quit\n");
}

// False if the line is not a command.
static bool parse(const string& line, Request& r) {
    istringstream s(line);
    string cmd, price, extra;
    s >> cmd;
    if (cmd == "balance") {
        r.kind = BALANCE;
    } else if (cmd == "cancel" || cmd == "status") {
        r.kind = cmd == "cancel" ? CANCEL : STATUS;
        if (!(s >> r.target)) return false;
    } else if (cmd == "buy" || cmd == "sell" || cmd == "mbuy" || cmd == "msell") {
        r.kind = NEW;
        r.side = cmd == "buy" || cmd == "mbuy" ? BUY : SELL;
        r.type = cmd[0] == 'm' ? MARKET : LIMIT;
        if (!(s >> r.stock >> r.qty >> price) || !parse_price(price, r.price)) return false;
    } else {
        return false;
    }
    return !(s >> extra);
}

int main(int argc, char** argv) {
    vector<Address> group;
    if (argc != 4 || !parse_addresses(argv[1], group)) {
        printf("usage: client ADDRESS:PORT[,ADDRESS:PORT,...] USER TOKEN\n");
        printf("example: client 127.0.0.1:9000 1 token-1\n");
        return 1;
    }
    uint32_t user = (uint32_t)atoi(argv[2]);
    int guess = 0;
    Client c;
    if (!c.login(group, guess, user, argv[3], 5000)) {
        printf(c.refused() ? "Wrong user or token.\n" : "Cannot connect. Is the server running?\n");
        return 1;
    }
    printf("Logged in as user %s.\n", argv[2]);
    help();
    uint64_t id = c.last_id();
    string typed;

    // Wait for the keyboard and the server at once, so fills show up immediately.
    while (true) {
        pollfd p[2] = {};
        p[0].fd = 0;
        p[0].events = POLLIN;
        p[1].fd = c.fd();
        p[1].events = POLLIN;
        fflush(stdout);
        if (poll(p, 2, -1) < 0) continue;

        char tmp[4096];
        if (p[1].revents) {
            ssize_t n = recv(c.fd(), tmp, sizeof(tmp), 0);
            if (n <= 0) {
                printf("  (connection lost, looking for the leader)\n");
                fflush(stdout);
                if (!c.login(group, guess, user, argv[3], 10000)) {
                    printf("No server answers.\n");
                    return 1;
                }
                printf("  (connected again. Use status to see fills you may have missed)\n");
                continue;
            }
            c.in.append(tmp, (size_t)n);
            Reply r;
            while (c.take(r) == GOT_ONE) {
                if (r.type <= ORDER) show(r.e);
            }
        }
        if (p[0].revents) {
            ssize_t n = read(0, tmp, sizeof(tmp));
            if (n <= 0) break;
            typed.append(tmp, (size_t)n);
            size_t end;
            while ((end = typed.find('\n')) != string::npos) {
                string line = typed.substr(0, end);
                typed.erase(0, end + 1);
                if (line == "quit") return 0;
                if (line.empty()) continue;
                Request r;
                if (!parse(line, r)) {
                    help();
                    continue;
                }
                r.id = ++id;
                vector<Event> ev;
                bool ok = c.ask(r, ev);
                for (int k = 0; k < 5 && !ok; k++) {
                    // Send it again with the same id. If it went through before, the
                    // server gives the first answer again and does nothing else.
                    printf("  (connection lost, looking for the leader)\n");
                    fflush(stdout);
                    ok = c.login(group, guess, user, argv[3], 10000) && c.ask(r, ev);
                }
                if (!ok) {
                    printf("No server answers. Request %llu may or may not have gone through.\n",
                           (unsigned long long)r.id);
                    return 1;
                }
                for (const Event& e : ev) show(e);
            }
        }
    }
    return 0;
}
