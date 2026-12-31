#include "client.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>

#include "../server/net.h"

using namespace std;

bool Client::open(const string& host, int port) {
    close();
    signal(SIGPIPE, SIG_IGN);
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) return false;
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return false;
    if (connect(sock, (sockaddr*)&a, sizeof(a)) != 0) {
        close();
        return false;
    }
    set_nodelay(sock);
    timeval t = {};
    t.tv_sec = 10;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
    return true;
}

bool Client::login(const string& host, int port, uint32_t user, const string& token) {
    if (!open(host, port)) return false;
    string s;
    put_login(s, user, token);
    Reply r;
    if (!send(s) || !read(r) || r.type != MSG_LOGIN_OK) {
        close();
        return false;
    }
    last = r.id;
    return true;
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
