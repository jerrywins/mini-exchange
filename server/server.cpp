#include "server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstring>

using namespace std;

const size_t READ_SIZE = 16 * 1024;           // most bytes read from one client per round
const size_t PAUSE_OUT = 256 * 1024;          // stop reading from a client that does not read
const size_t MAX_OUT = 4 * 1024 * 1024;       // disconnect it
const size_t MAX_CONNS = 1000;
const int LOGIN_SECONDS = 5;

Server::~Server() {
    for (auto& x : conns) close(x.first);
    if (listen_fd >= 0) close(listen_fd);
}

bool Server::start(const string& host, int port, string& msg) {
    signal(SIGPIPE, SIG_IGN);  // writing to a closed socket must not stop the server
    raise_fd_limit();

    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (port < 0 || port > 65535 || inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) {
        msg = "bad address or port";
        return false;
    }
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    socklen_t len = sizeof(a);
    if (listen_fd < 0 || setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0 ||
        ::bind(listen_fd, (sockaddr*)&a, sizeof(a)) != 0 || listen(listen_fd, 512) != 0 ||
        !set_nonblock(listen_fd) || getsockname(listen_fd, (sockaddr*)&a, &len) != 0 ||
        !poller.add(listen_fd)) {
        msg = string("cannot listen: ") + strerror(errno);
        return false;
    }
    my_port = ntohs(a.sin_port);
    return true;
}

void Server::run(const atomic<bool>& stop) {
    vector<Ready> ready;
    while (!stop && !disk_failed) {
        poller.wait(100, ready);
        bool new_clients = false;
        for (const Ready& r : ready) {
            if (r.fd == listen_fd) {
                new_clients = true;
                continue;
            }
            auto it = conns.find(r.fd);
            if (it == conns.end() || it->second.dead) continue;
            Conn& c = it->second;
            if (r.gone && !c.reading) kill(c);
            else if (c.reading && (r.read || r.gone)) read_from(c);
            // Writing happens for everyone in finish_round.
        }
        run_batch();
        if (disk_failed) return;  // send nothing more
        finish_round();
        if (new_clients) accept_all();
    }
}

void Server::read_from(Conn& c) {
    char tmp[READ_SIZE];
    ssize_t n = recv(c.fd, tmp, sizeof(tmp), 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (n <= 0) return kill(c);
    c.in.append(tmp, (size_t)n);

    size_t at = 0;
    while (!c.closing && !c.dead) {
        Frame f;
        Got g = next_frame(c.in, at, f);
        if (g == GOT_MORE) break;
        if (g == GOT_BAD || !handle(c, f)) return kill(c);
        at += f.total;
    }
    c.in.erase(0, at);
}

// False if the message is not allowed. The connection is then closed.
bool Server::handle(Conn& c, const Frame& f) {
    if (!c.logged) {
        uint32_t user = 0;
        string token;
        if (!get_login(f, user, token)) return false;
        login(c, user, token);
        return true;
    }
    Request r;
    if (!get_request(f, r)) return false;
    r.user = c.user;  // from the login, so nobody can trade as someone else
    batch.push_back(r);
    return true;
}

// Takes the same time wherever the first wrong letter is.
static bool same_token(const string& a, const string& b) {
    if (a.size() != b.size()) return false;
    int diff = 0;
    for (size_t i = 0; i < a.size(); i++) diff |= a[i] ^ b[i];
    return diff == 0;
}

void Server::login(Conn& c, uint32_t user, const string& token) {
    auto it = tokens.find(user);
    if (it == tokens.end() || !same_token(it->second, token)) {
        put_empty(c.out, MSG_LOGIN_BAD);
        c.closing = true;
        return;
    }

    // Finish what the user's old connection sent, so the last id is right.
    run_batch();
    if (disk_failed) return;
    Conn* old = online_conn(user);
    if (old) {
        flush(*old);
        kill(*old);
    }
    c.logged = true;
    c.user = user;
    online[user] = c.fd;
    put_number(c.out, MSG_LOGIN_OK, eng.last_id(user));
}

void Server::run_batch() {
    if (batch.empty() || disk_failed) return;
    if (store) {
        uint64_t ms = (uint64_t)chrono::duration_cast<chrono::milliseconds>(
                          chrono::system_clock::now().time_since_epoch()).count();
        // Nobody may get a reply before this has finished.
        if (!store->append(eng.last_index() + 1, batch, ms)) {
            disk_failed = true;
            return;
        }
    }
    batches++;

    vector<Event> events;
    for (const Request& r : batch) {
        eng.apply(eng.last_index() + 1, r, events);
        done++;
        for (const Event& e : events) {
            Conn* c = online_conn(e.user);
            if (c) put_event(c->out, e);
        }
        Conn* c = online_conn(r.user);
        if (c) put_number(c->out, MSG_DONE, r.id);
    }
    batch.clear();
    if (store && !store->after_batch(eng)) disk_failed = true;
}

Server::Conn* Server::online_conn(uint32_t user) {
    auto it = online.find(user);
    if (it == online.end()) return nullptr;
    return &conns.find(it->second)->second;
}

void Server::flush(Conn& c) {
    while (c.out_at < c.out.size()) {
        ssize_t n = send(c.fd, c.out.data() + c.out_at, c.out.size() - c.out_at, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        if (n <= 0) return kill(c);
        c.out_at += (size_t)n;
    }
    c.out.erase(0, c.out_at);
    c.out_at = 0;
}

// The socket is closed in finish_round, so its number cannot be reused too early.
void Server::kill(Conn& c) {
    if (c.dead) return;
    c.dead = true;
    if (c.logged) online.erase(c.user);
}

void Server::finish_round() {
    Clock::time_point now = Clock::now();
    for (auto it = conns.begin(); it != conns.end();) {
        Conn& c = it->second;
        if (!c.dead && !c.out.empty()) flush(c);
        if (!c.dead) {
            bool slow = c.out.size() > MAX_OUT;
            bool sent = c.closing && c.out.empty();
            bool late = !c.logged && now - c.since > chrono::seconds(LOGIN_SECONDS);
            if (slow || sent || late) kill(c);
        }
        if (c.dead) {
            poller.remove(c.fd);
            close(c.fd);
            it = conns.erase(it);
            continue;
        }
        bool reading = !c.closing && c.out.size() < PAUSE_OUT;
        bool writing = !c.out.empty();
        if (reading != c.reading || writing != c.writing) {
            poller.set(c.fd, reading, writing);
            c.reading = reading;
            c.writing = writing;
        }
        ++it;
    }
}

void Server::accept_all() {
    for (int i = 0; i < 100; i++) {
        int fd = accept(listen_fd, nullptr, nullptr);
        if (fd < 0) return;
        if (conns.size() >= MAX_CONNS || !set_nonblock(fd) || !poller.add(fd)) {
            close(fd);
            continue;
        }
        set_nodelay(fd);
        Conn& c = conns[fd];
        c.fd = fd;
        c.since = Clock::now();
    }
}
