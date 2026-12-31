#include "net.h"

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(__linux__) && !defined(USE_POLL)
#define USE_EPOLL
#include <sys/epoll.h>
#else
#include <poll.h>
#endif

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
