#pragma once
#include <map>
#include <string>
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

// A listening socket, or -1 and a message.
int listen_on(const std::string& host, int port, std::string& msg);
// Starts a connection without waiting. It is ready when the socket can be written. -1 if not.
int start_connect(const std::string& host, int port);
// Connects and waits, but at most `ms`. -1 if not.
int connect_to(const std::string& host, int port, int ms);

bool set_nonblock(int fd);
void set_nodelay(int fd);  // send small messages at once
void raise_fd_limit();     // a Mac allows only 256 open sockets by default
