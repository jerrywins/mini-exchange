#include "links.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "../storage/bytes.h"

using namespace std;

static const string HELLO = "MXG1";
static const size_t MAX_HELLO = 300;
static const size_t MAX_MSG = 1u << 30;            // a snapshot can be large
static const size_t MAX_BUF = 64 * 1024 * 1024;    // waiting for one slow server
static const size_t SNAP_BUF = 1024 * 1024;        // no second snapshot behind the first
static const size_t HEAD = 58;                     // of a message, without entries and state

// ---- messages as bytes ----

void put_msg(string& out, const Msg& m) {
    put_num(out, HEAD + m.entries.size() * ENTRY_SIZE + m.snap.size(), 4);
    put_num(out, m.kind, 1);
    put_num(out, (uint64_t)m.from, 1);
    put_num(out, (uint64_t)m.to, 1);
    put_num(out, m.ok, 1);
    put_num(out, m.term, 8);
    put_num(out, m.index, 8);
    put_num(out, m.log_term, 8);
    put_num(out, m.commit, 8);
    put_num(out, m.hint, 8);
    put_num(out, 0, 6);
    put_num(out, m.entries.size(), 8);
    for (const Entry& e : m.entries) put_entry(out, e);
    out += m.snap;
}

bool get_msg(const char* p, size_t n, Msg& m) {
    if (n < HEAD) return false;
    m = Msg();
    m.kind = (uint8_t)get_num(p, 1);
    m.from = (int)get_num(p + 1, 1);
    m.to = (int)get_num(p + 2, 1);
    m.ok = get_num(p + 3, 1) != 0;
    m.term = get_num(p + 4, 8);
    m.index = get_num(p + 12, 8);
    m.log_term = get_num(p + 20, 8);
    m.commit = get_num(p + 28, 8);
    m.hint = get_num(p + 36, 8);
    uint64_t count = get_num(p + 50, 8);
    p += HEAD;
    n -= HEAD;
    if (count > n / ENTRY_SIZE) return false;
    m.entries.reserve(count);
    for (uint64_t i = 0; i < count; i++) m.entries.push_back(get_entry(p + i * ENTRY_SIZE));
    p += count * ENTRY_SIZE;
    n -= count * ENTRY_SIZE;
    if (n > 0 && m.kind != SNAP) return false;
    m.snap.assign(p, n);
    return m.kind >= VOTE_ASK && m.kind <= PRE_ANSWER;
}

// ---- opening ----

Links::Links(const Group& g, int my_id, uint64_t p, Poller& pl) : group(g), me(my_id), print(p), poller(pl) {
    outs.resize(g.servers.size());
}

Links::~Links() {
    for (auto& x : ins) close(x.first);
    for (Out& o : outs) {
        if (o.fd >= 0) close(o.fd);
    }
    if (listen_fd >= 0) close(listen_fd);
}

bool Links::start(string& msg) {
    const Address& a = group.servers[me];
    listen_fd = listen_on(a.host, a.link, msg);
    if (listen_fd < 0) return false;
    if (!poller.add(listen_fd)) {
        msg = "cannot watch the link port";
        return false;
    }
    reconnect();
    return true;
}

void Links::reconnect() {
    Clock::time_point t = Clock::now();
    for (int i = 0; i < (int)outs.size(); i++) {
        if (i != me && outs[i].fd < 0 && t >= outs[i].retry) open_out(i);
    }
    for (auto it = ins.begin(); it != ins.end();) {
        int fd = it->first;
        bool late = it->second.from < 0 && t - it->second.since > chrono::seconds(2);
        ++it;
        if (late) close_in(fd);
    }
}

void Links::open_out(int i) {
    Out& o = outs[i];
    o = Out();
    o.retry = Clock::now() + chrono::milliseconds(100);
    o.fd = start_connect(group.servers[i].host, group.servers[i].link);
    if (o.fd < 0) return;
    if (!poller.add(o.fd)) {
        close(o.fd);
        o.fd = -1;
        return;
    }
    string body = HELLO;
    put_num(body, (uint64_t)me, 1);
    put_num(body, (uint64_t)i, 1);
    put_num(body, group.servers.size(), 1);
    put_num(body, print, 8);
    body += group.secret;
    put_num(o.buf, body.size(), 4);
    o.buf += body;
    o.writing = true;
    poller.set(o.fd, true, true);  // writable means: connected, or failed
}

void Links::close_out(int i) {
    Out& o = outs[i];
    if (o.fd < 0) return;
    poller.remove(o.fd);
    close(o.fd);
    o = Out();
    o.retry = Clock::now() + chrono::milliseconds(100);
}

void Links::accept_all() {
    while (true) {
        int fd = accept(listen_fd, nullptr, nullptr);
        if (fd < 0) return;
        if (ins.size() > 50 || !set_nonblock(fd) || !poller.add(fd)) {
            close(fd);
            continue;
        }
        ins[fd].since = Clock::now();
    }
}

void Links::close_in(int fd) {
    poller.remove(fd);
    close(fd);
    ins.erase(fd);
}

// ---- receiving ----

bool Links::handle(const Ready& r, vector<Msg>& in, vector<int>& alive) {
    if (r.fd == listen_fd) {
        accept_all();
        return true;
    }
    if (ins.count(r.fd)) {
        read_from(r.fd, in, alive);
        return true;
    }
    for (int i = 0; i < (int)outs.size(); i++) {
        if (outs[i].fd != r.fd) continue;
        char c;
        // The other side never sends here, so anything to read means it is closed.
        if (r.gone || (r.read && recv(r.fd, &c, 1, 0) >= 0)) {
            close_out(i);
        } else if (r.write) {
            outs[i].up = true;
            flush(i);
        }
        return true;
    }
    return false;
}

void Links::read_from(int fd, vector<Msg>& in, vector<int>& alive) {
    In& c = ins[fd];
    char tmp[65536];
    // A snapshot is long, so read more than once. But not for ever.
    for (int i = 0; i < 64; i++) {
        ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n <= 0) return close_in(fd);
        c.buf.append(tmp, (size_t)n);
        if (c.from < 0) break;
    }

    size_t at = 0;
    while (c.buf.size() - at >= 4) {
        size_t len = get_num(c.buf.data() + at, 4);
        if (len > (c.from < 0 ? MAX_HELLO : MAX_MSG)) return close_in(fd);
        if (c.buf.size() - at - 4 < len) {
            if (c.from >= 0) alive.push_back(c.from);
            break;
        }
        const char* p = c.buf.data() + at + 4;
        at += 4 + len;
        if (c.from < 0) {
            if (!hello(c, p, len)) return close_in(fd);
            continue;
        }
        Msg m;
        if (!get_msg(p, len, m) || m.from != c.from || m.to != me) return close_in(fd);
        in.push_back(m);
    }
    c.buf.erase(0, at);
}

bool Links::hello(In& c, const char* p, size_t n) {
    if (n != 15 + group.secret.size() || HELLO.compare(0, 4, p, 4) != 0) return false;
    int diff = 0;  // takes the same time wherever the first wrong letter is
    for (size_t i = 0; i < group.secret.size(); i++) diff |= p[15 + i] ^ group.secret[i];
    if (diff != 0) return false;
    int from = (int)get_num(p + 4, 1);
    if (from >= (int)outs.size() || from == me || (int)get_num(p + 5, 1) != me) return false;
    if (get_num(p + 6, 1) != outs.size()) return false;
    if (get_num(p + 7, 8) != print) {
        if (!warned) fprintf(stderr, "Server %d has different accounts. Not talking to it.\n", from + 1);
        warned = true;
        return false;
    }
    c.from = from;
    return true;
}

// ---- sending ----

void Links::send(const vector<Msg>& msgs) {
    for (const Msg& m : msgs) {
        Out& o = outs[m.to];
        if (!o.up) continue;
        size_t waiting = o.buf.size() - o.at;
        if (m.kind == SNAP && waiting > SNAP_BUF) continue;
        if (waiting > MAX_BUF) {
            close_out(m.to);
            continue;
        }
        put_msg(o.buf, m);
    }
    for (int i = 0; i < (int)outs.size(); i++) {
        if (outs[i].up) flush(i);
    }
}

void Links::flush(int i) {
    Out& o = outs[i];
    while (o.at < o.buf.size()) {
        ssize_t n = ::send(o.fd, o.buf.data() + o.at, o.buf.size() - o.at, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n <= 0) return close_out(i);
        o.at += (size_t)n;
    }
    if (o.at == o.buf.size()) {
        o.buf.clear();
        o.at = 0;
    } else if (o.at > SNAP_BUF) {
        o.buf.erase(0, o.at);
        o.at = 0;
    }
    bool writing = !o.buf.empty();
    if (writing != o.writing) poller.set(o.fd, true, writing);
    o.writing = writing;
}
