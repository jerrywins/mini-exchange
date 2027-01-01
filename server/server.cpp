#include "server.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>

using namespace std;

const size_t READ_SIZE = 16 * 1024;           // most bytes read from one client per round
const size_t PAUSE_OUT = 256 * 1024;          // stop reading from a client that does not read
const size_t MAX_OUT = 4 * 1024 * 1024;       // disconnect it
const size_t MAX_CONNS = 1000;
const int MAX_WAITING = 600;                  // unanswered requests of one client
const int LOGIN_SECONDS = 5;
const int TICK_MS = 10;

Server::~Server() {
    for (auto& x : conns) close(x.first);
    if (listen_fd >= 0) close(listen_fd);
}

bool Server::start(const string& host, int port, string& msg) {
    signal(SIGPIPE, SIG_IGN);  // writing to a closed socket must not stop the server
    raise_fd_limit();

    listen_fd = listen_on(host, port, msg);
    if (listen_fd < 0) return false;
    sockaddr_in a = {};
    socklen_t len = sizeof(a);
    if (getsockname(listen_fd, (sockaddr*)&a, &len) != 0 || !poller.add(listen_fd)) {
        msg = string("cannot listen: ") + strerror(errno);
        return false;
    }
    my_port = ntohs(a.sin_port);
    last_tick = Clock::now();
    return true;
}

bool Server::join(const Group& g, int me, uint64_t print, string& msg) {
    links.reset(new Links(g, me, print, poller));
    return links->start(msg);
}

void Server::run(const atomic<bool>& stop) {
    vector<Ready> ready;
    while (!stop && !disk_failed) {
        poller.wait(links ? TICK_MS : 100, ready);
        bool new_clients = false;
        mail.clear();
        alive.clear();
        for (const Ready& r : ready) {
            if (r.fd == listen_fd) {
                new_clients = true;
                continue;
            }
            if (links && links->handle(r, mail, alive)) continue;
            auto it = conns.find(r.fd);
            if (it == conns.end() || it->second.dead) continue;
            Conn& c = it->second;
            if (r.gone && !c.reading) kill(c);
            else if (c.reading && (r.read || r.gone)) read_from(c);
            // Writing happens for everyone in finish_round.
        }
        for (const Msg& m : mail) node.step(m);
        for (int i : alive) node.raft.hear(i);
        if (links) {
            // After the messages: a heartbeat that waited here must count first.
            count_ticks();
            links->reconnect();
        }
        run_batch();
        if (disk_failed) return;  // send nothing more
        finish_logins();
        finish_round();
        if (new_clients) accept_all();
    }
}

void Server::count_ticks() {
    Clock::time_point now = Clock::now();
    // After a long pause, do not catch up. Nobody else was late, only we were.
    if (now - last_tick > chrono::milliseconds(5 * TICK_MS)) last_tick = now - chrono::milliseconds(TICK_MS);
    while (now - last_tick >= chrono::milliseconds(TICK_MS)) {
        node.tick();
        last_tick += chrono::milliseconds(TICK_MS);
    }
}

void Server::read_from(Conn& c) {
    char tmp[READ_SIZE];
    ssize_t n = recv(c.fd, tmp, sizeof(tmp), 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
    if (n <= 0) return kill(c);
    c.in.append(tmp, (size_t)n);
    parse(c);
}

void Server::parse(Conn& c) {
    size_t at = 0;
    while (!c.closing && !c.dead && !c.joining) {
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
    c.waiting++;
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

    // Requests from the user's old connection may still be on their way. Wait for them,
    // so that the last id is right.
    c.user = user;
    c.joining = true;
    c.join_after = node.raft.last_index() + batch.size();
}

// Tell the client where to go, then close.
void Server::send_away(Conn& c) {
    int l = node.raft.leader();
    bool known = l >= 0 && !node.raft.is_leader();
    put_small(c.out, MSG_NOT_LEADER, known ? (uint8_t)l : 255);
    if (c.logged) online.erase(c.user);
    c.logged = c.joining = false;
    c.closing = true;
}

void Server::finish_logins() {
    bool ready = node.raft.is_ready();
    for (auto& x : conns) {
        Conn& c = x.second;
        if (c.dead || c.closing) continue;
        if (!ready) {
            if (c.logged || c.joining) send_away(c);
            continue;
        }
        if (!c.joining || eng.last_index() < c.join_after) continue;
        Conn* old = online_conn(c.user);
        if (old) {
            flush(*old);
            kill(*old);
        }
        c.joining = false;
        c.logged = true;
        online[c.user] = c.fd;
        put_number(c.out, MSG_LOGIN_OK, eng.last_id(c.user));
        parse(c);  // what it sent while it was waiting
    }
}

void Server::run_batch() {
    for (const Request& r : batch) node.propose(r);  // does nothing if we do not lead
    batch.clear();

    vector<Msg> msgs;
    node.begin(msgs);
    if (links) links->send(msgs);
    // Nobody may get a reply before save has finished.
    if (!node.save(msgs)) {
        disk_failed = true;
        return;
    }
    if (links) links->send(msgs);

    Applied a;
    while (node.next(a)) {
        const Request& r = a.entry.r;
        if (r.kind == NOOP) continue;
        done++;
        for (const Event& e : a.events) {
            Conn* c = online_conn(e.user);
            if (c) put_event(c->out, e);
        }
        Conn* c = online_conn(r.user);
        if (c) {
            put_number(c->out, MSG_DONE, r.id);
            c->waiting--;
        }
    }
    if (!node.finish()) disk_failed = true;

    if (links && node.raft.is_ready() && node.raft.term() != leader_term) {
        leader_term = node.raft.term();
        printf("This server is now the leader (term %llu).\n", (unsigned long long)leader_term);
        fflush(stdout);
    }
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
        bool reading = !c.closing && !c.joining && c.out.size() < PAUSE_OUT && c.waiting < MAX_WAITING;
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
