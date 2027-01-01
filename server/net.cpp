#include "net.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#if defined(__linux__) && !defined(USE_POLL)
#define USE_EPOLL
#include <sys/epoll.h>
#endif
#include <poll.h>

using namespace std;

#ifdef USE_EPOLL

Poller::Poller() { ep = epoll_create1(EPOLL_CLOEXEC); }

Poller::~Poller() {
    if (ep >= 0) close(ep);
}

bool Poller::add(int fd) {
    epoll_event e = {};
    e.events = EPOLLIN;
    e.data.fd = fd;
    return epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e) == 0;
}

void Poller::set(int fd, bool read, bool write) {
    epoll_event e = {};
    if (read) e.events |= EPOLLIN;
    if (write) e.events |= EPOLLOUT;
    e.data.fd = fd;
    epoll_ctl(ep, EPOLL_CTL_MOD, fd, &e);
}

void Poller::remove(int fd) { epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr); }

void Poller::wait(int ms, vector<Ready>& out) {
    out.clear();
    epoll_event list[256];
    int n = epoll_wait(ep, list, 256, ms);
    for (int i = 0; i < n; i++) {
        Ready r;
        r.fd = list[i].data.fd;
        r.read = list[i].events & EPOLLIN;
        r.write = list[i].events & EPOLLOUT;
        r.gone = list[i].events & (EPOLLHUP | EPOLLERR);
        out.push_back(r);
    }
}

#else

Poller::Poller() {}
Poller::~Poller() {}

bool Poller::add(int fd) {
    wants[fd] = POLLIN;
    return true;
}

void Poller::set(int fd, bool read, bool write) {
    short w = 0;
    if (read) w |= POLLIN;
    if (write) w |= POLLOUT;
    wants[fd] = w;
}

void Poller::remove(int fd) { wants.erase(fd); }

void Poller::wait(int ms, vector<Ready>& out) {
    out.clear();
    vector<pollfd> list;
    list.reserve(wants.size());
    for (const auto& w : wants) {
        pollfd p = {};
        p.fd = w.first;
        p.events = w.second;
        list.push_back(p);
    }
    if (poll(list.data(), (nfds_t)list.size(), ms) <= 0) return;
    for (const pollfd& p : list) {
        if (p.revents == 0) continue;
        Ready r;
        r.fd = p.fd;
        r.read = p.revents & POLLIN;
        r.write = p.revents & POLLOUT;
        r.gone = p.revents & (POLLHUP | POLLERR | POLLNVAL);
        out.push_back(r);
    }
}

#endif

static bool make_address(const string& host, int port, sockaddr_in& a) {
    a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    return port >= 0 && port <= 65535 && inet_pton(AF_INET, host.c_str(), &a.sin_addr) == 1;
}

int listen_on(const string& host, int port, string& msg) {
    sockaddr_in a;
    if (!make_address(host, port, a)) {
        msg = "bad address or port: " + host + ":" + to_string(port);
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0 ||
        ::bind(fd, (sockaddr*)&a, sizeof(a)) != 0 || listen(fd, 512) != 0 || !set_nonblock(fd)) {
        msg = "cannot listen on " + host + ":" + to_string(port) + ": " + strerror(errno);
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

int start_connect(const string& host, int port) {
    sockaddr_in a;
    if (!make_address(host, port, a)) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (!set_nonblock(fd) || (connect(fd, (sockaddr*)&a, sizeof(a)) != 0 && errno != EINPROGRESS)) {
        close(fd);
        return -1;
    }
    set_nodelay(fd);
    return fd;
}

int connect_to(const string& host, int port, int ms) {
    int fd = start_connect(host, port);
    if (fd < 0) return -1;
    pollfd p = {};
    p.fd = fd;
    p.events = POLLOUT;
    int err = 0;
    socklen_t len = sizeof(err);
    if (poll(&p, 1, ms) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) & ~O_NONBLOCK);
    return fd;
}

bool set_nonblock(int fd) {
    int f = fcntl(fd, F_GETFL, 0);
    return f >= 0 && fcntl(fd, F_SETFL, f | O_NONBLOCK) == 0;
}

void set_nodelay(int fd) {
    int on = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

void raise_fd_limit() {
    rlimit r;
    if (getrlimit(RLIMIT_NOFILE, &r) != 0 || r.rlim_cur >= 4096) return;
    r.rlim_cur = r.rlim_max < 4096 ? r.rlim_max : 4096;
    setrlimit(RLIMIT_NOFILE, &r);
}
