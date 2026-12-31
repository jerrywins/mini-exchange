#pragma once
#include <atomic>
#include <chrono>
#include <map>
#include <string>
#include <vector>

#include "../engine/engine.h"
#include "../storage/store.h"
#include "accounts.h"
#include "message.h"
#include "net.h"

// The TCP gateway. Each round it:
//   1. reads from every socket that has data and collects the requests,
//   2. saves the whole batch to disk with one sync,
//   3. gives it to the engine, in the order it arrived,
//   4. sends the replies.
// While the disk is busy, new requests wait in the sockets and form the next batch. So
// a slow disk makes the batches bigger, not the server slower.
//
// One thread does all of this, so there are no locks.

class Server {
public:
    // Without a store nothing is saved.
    Server(Engine& e, const Tokens& t, Store* s = nullptr) : eng(e), tokens(t), store(s) {}
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Port 0 picks any free port, see port().
    bool start(const std::string& host, int port, std::string& msg);
    int port() const { return my_port; }
    void run(const std::atomic<bool>& stop);

    long done = 0;     // requests handled
    long batches = 0;  // disk writes
    bool disk_failed = false;

private:
    typedef std::chrono::steady_clock Clock;

    struct Conn {
        int fd = -1;
        bool logged = false;
        uint32_t user = 0;
        std::string in;    // bytes not handled yet, always less than one message
        std::string out;   // bytes not sent yet, from out_at on
        size_t out_at = 0;
        bool reading = true;  // what the poller was told
        bool writing = false;
        bool closing = false;  // close once everything is sent
        bool dead = false;     // close at the end of this round
        Clock::time_point since;
    };

    void read_from(Conn& c);
    bool handle(Conn& c, const Frame& f);
    void login(Conn& c, uint32_t user, const std::string& token);
    void run_batch();
    void flush(Conn& c);
    void kill(Conn& c);
    Conn* online_conn(uint32_t user);
    void accept_all();
    void finish_round();

    Engine& eng;
    const Tokens& tokens;
    Store* store;
    Poller poller;
    int listen_fd = -1;
    int my_port = 0;
    std::map<int, Conn> conns;       // by socket
    std::map<uint32_t, int> online;  // user -> socket
    std::vector<Request> batch;
};
