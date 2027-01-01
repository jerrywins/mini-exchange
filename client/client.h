#pragma once
#include <string>
#include <vector>

#include "../server/group.h"
#include "../server/message.h"

// A simple connection to the exchange. 

class Client {
public:
    Client() {}
    ~Client() { close(); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool open(const std::string& host, int port);  // connect only, waits at most a second
    // Connect and log in. On success last_id() is the last request id used.
    bool login(const std::string& host, int port, uint32_t user, const std::string& token);
    // The same for a group: finds the leader. `guess` is where to look first and is
    // changed to where the leader was. Keeps trying for `ms` milliseconds.
    //
    // After a lost connection, send every unanswered request again, oldest first.
    bool login(const std::vector<Address>& group, int& guess, uint32_t user, const std::string& token, int ms);
    bool refused() const { return bad_login; }  // wrong user or token
    void close();
    void set_patience(int ms);  // how long read() waits, 10 seconds at first

    bool send(const std::string& bytes);
    bool send(const Request& r);
    bool read(Reply& r);  // next message, false if the connection is lost

    // Sends a request and reads until it is done.
    // Fills of the user's waiting orders (req 0) may be in between.
    bool ask(const Request& r, std::vector<Event>& out);

    int fd() const { return sock; }
    uint64_t last_id() const { return last; }
    // Takes one message that has already arrived. Does not wait.
    Got take(Reply& r);
    std::string in;  // bytes received but not handled yet

private:
    int sock = -1;
    uint64_t last = 0;
    int patience = 10000;
    int hint = -1;  // where the leader is, if a server told us
    bool bad_login = false;
    size_t at = 0;
};
