#include "client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <thread>

#include "../server/net.h"

using namespace std;

bool Client::open(const string& host, int port) {
    close();
    signal(SIGPIPE, SIG_IGN);
    sock = connect_to(host, port, 1000);
    if (sock < 0) return false;
    set_patience(patience);
    return true;
}

void Client::set_patience(int ms) {
    patience = ms;
    if (sock < 0) return;
    timeval t = {};
    t.tv_sec = ms / 1000;
    t.tv_usec = (ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
}

bool Client::login(const string& host, int port, uint32_t user, const string& token) {
    hint = -1;
    bad_login = false;
    if (!open(host, port)) return false;
    string s;
    put_login(s, user, token);
    Reply r;
    bool got = send(s) && read(r);
    if (got && r.type == MSG_LOGIN_OK) {
        last = r.id;
        return true;
    }
    if (got && r.type == MSG_NOT_LEADER && r.id != 255) hint = (int)r.id;
    if (got && r.type == MSG_LOGIN_BAD) bad_login = true;
    close();
    return false;
}

bool Client::login(const vector<Address>& group, int& guess, uint32_t user, const string& token, int ms) {
    chrono::steady_clock::time_point end = chrono::steady_clock::now() + chrono::milliseconds(ms);
    int n = (int)group.size();
    int keep = patience;
    patience = min(patience, 1000);  // a server that hangs must not hold us up
    guess = guess >= 0 && guess < n ? guess : 0;
    bool ok = false;
    int tries = 0;
    while (true) {
        ok = login(group[guess].host, group[guess].port, user, token);
        if (ok || bad_login) break;
        tries++;
        // Follow a hint, but not in circles.
        if (hint >= 0 && hint < n && hint != guess && tries % (n + 1) != 0) guess = hint;
        else guess = (guess + 1) % n;
        // Checked last, so the next call starts with another server.
        if (chrono::steady_clock::now() >= end) break;
        if (tries % n == 0) this_thread::sleep_for(chrono::milliseconds(20));
    }
    set_patience(keep);
    return ok;
}

void Client::close() {
    if (sock >= 0) ::close(sock);
    sock = -1;
    in.clear();
    at = 0;
}

bool Client::send(const string& bytes) {
    size_t n = 0;
    while (n < bytes.size()) {
        ssize_t k = ::send(sock, bytes.data() + n, bytes.size() - n, 0);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        n += (size_t)k;
    }
    return true;
}

bool Client::send(const Request& r) {
    string s;
    put_request(s, r);
    return send(s);
}

Got Client::take(Reply& r) {
    Frame f;
    Got g = next_frame(in, at, f);
    if (g == GOT_MORE) {
        in.erase(0, at);
        at = 0;
        return g;
    }
    if (g == GOT_BAD || !get_reply(f, r)) return GOT_BAD;
    at += f.total;
    return GOT_ONE;
}

bool Client::read(Reply& r) {
    while (true) {
        Got g = take(r);
        if (g != GOT_MORE) return g == GOT_ONE;
        char tmp[16384];
        ssize_t n = recv(sock, tmp, sizeof(tmp), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        in.append(tmp, (size_t)n);
    }
}

bool Client::ask(const Request& r, vector<Event>& out) {
    out.clear();
    if (!send(r)) return false;
    Reply x;
    while (read(x)) {
        if (x.type == MSG_DONE && x.id == r.id) return true;
        if (x.type <= ORDER) out.push_back(x.e);
    }
    return false;
}
