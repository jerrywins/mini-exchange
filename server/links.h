#pragma once
#include <chrono>
#include <map>
#include <string>
#include <vector>

#include "../raft/raft.h"
#include "group.h"
#include "net.h"

// The connections between the servers of a group.
//
// Each server opens one connection to every other server and only sends on it. It only
// receives on connections that others opened. That keeps each side simple.
//
// A message may be lost when a connection breaks. That is fine: Raft expects it.

class Links {
public:
    // `print`: a number made from the accounts. Servers that started with different
    // accounts must not work together.
    Links(const Group& g, int my_id, uint64_t print, Poller& p);
    ~Links();
    Links(const Links&) = delete;
    Links& operator=(const Links&) = delete;

    bool start(std::string& msg);

    // False if this socket is not one of ours. Adds messages that arrived to `in`, and
    // servers that are in the middle of sending a long one to `alive`.
    bool handle(const Ready& r, std::vector<Msg>& in, std::vector<int>& alive);
    void send(const std::vector<Msg>& msgs);
    void reconnect();  // call often, it knows when it is time

private:
    typedef std::chrono::steady_clock Clock;

    struct Out {  // to one server
        int fd = -1;
        bool up = false;
        std::string buf;
        size_t at = 0;
        bool writing = false;
        Clock::time_point retry;
    };
    struct In {  // from one server
        int from = -1;  // not known before its hello
        std::string buf;
        Clock::time_point since;
    };

    void accept_all();
    void read_from(int fd, std::vector<Msg>& in, std::vector<int>& alive);
    bool hello(In& c, const char* p, size_t n);
    void close_in(int fd);
    void close_out(int i);
    void open_out(int i);
    void flush(int i);

    Group group;
    int me;
    uint64_t print;
    Poller& poller;
    int listen_fd = -1;
    bool warned = false;
    std::vector<Out> outs;
    std::map<int, In> ins;  // by socket
};

// Exposed for tests
void put_msg(std::string& out, const Msg& m);
bool get_msg(const char* p, size_t n, Msg& m);
