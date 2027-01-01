#pragma once
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../engine/engine.h"
#include "../raft/node.h"
#include "accounts.h"
#include "links.h"
#include "message.h"
#include "net.h"

// The TCP gateway. Each round it:
//   1. reads from every socket that has data and collects the requests,
//   2. gives them to Raft, which sends copies to the other servers,
//   3. saves the whole batch to disk with one sync,
//   4. gives the engine every request that most servers have saved,
//   5. sends the replies.
// While the disk is busy, new requests wait in the sockets and form the next batch. So
// a slow disk makes the batches bigger, not the server slower.
//
// One thread does all of this, so there are no locks.

class Server {
public:
    // `n` must be open already.
    Server(Engine& e, const Tokens& t, Node& n) : eng(e), tokens(t), node(n) {}
    // Only for a group: also talk to the other servers. Call before start().
    bool join(const Group& g, int me, uint64_t print, std::string& msg);
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    // Port 0 picks any free port, see port().
    bool start(const std::string& host, int port, std::string& msg);
    int port() const { return my_port; }
    void run(const std::atomic<bool>& stop);

    long done = 0;     // requests handled
    bool disk_failed = false;

private:
    typedef std::chrono::steady_clock Clock;

    struct Conn {
        int fd = -1;
        bool logged = false;
        bool joining = false;     // the login waits until everything before it is handled
        uint64_t join_after = 0;  // that is, up to this position
        uint32_t user = 0;
        int waiting = 0;  // requests without an answer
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
    void parse(Conn& c);
    void login(Conn& c, uint32_t user, const std::string& token);
    void run_batch();
    void finish_logins();
    void send_away(Conn& c);
    void count_ticks();
    void flush(Conn& c);
    void kill(Conn& c);
    Conn* online_conn(uint32_t user);
    void accept_all();
    void finish_round();

    Engine& eng;
    const Tokens& tokens;
    Node& node;
    Poller poller;
    std::unique_ptr<Links> links;  // null for a single server
    std::vector<Msg> mail;         // from the other servers
    std::vector<int> alive;
    Clock::time_point last_tick;
    uint64_t leader_term = 0;      // last term in which we said who leads
    int listen_fd = -1;
    int my_port = 0;
    std::map<int, Conn> conns;       // by socket
    std::map<uint32_t, int> online;  // user -> socket
    std::vector<Request> batch;
};
