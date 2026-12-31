#pragma once
#include <map>
#include <vector>

// The only file pair that differs between Linux and Mac.
// Linux uses epoll, everything else uses poll. Both answer the same question:
// which sockets can be read or written now?

struct Ready {
    int fd = -1;
    bool read = false;
    bool write = false;
    bool gone = false;  // the other side closed, or an error
};

class Poller {
public:
    Poller();
    ~Poller();
    Poller(const Poller&) = delete;
    Poller& operator=(const Poller&) = delete;

    bool add(int fd);  // starts with reading only
    void set(int fd, bool read, bool write);
    void remove(int fd);  // call this before close(fd)
    // Waits up to `ms` milliseconds.
    void wait(int ms, std::vector<Ready>& out);

private:
    [[maybe_unused]] int ep = -1;  // epoll only
    std::map<int, short> wants;    // poll only
};

bool set_nonblock(int fd);
void set_nodelay(int fd);  // send small messages at once
void raise_fd_limit();     // a Mac allows only 256 open sockets by default
