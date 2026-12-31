#pragma once
#include <string>
#include <vector>

#include "../server/message.h"

// A simple connection to the exchange. Reads wait for up to 10 seconds.

class Client {
public:
    Client() {}
    ~Client() { close(); }
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool open(const std::string& host, int port);  // connect only
    // Connect and log in. On success last_id() is the last request id used.
    bool login(const std::string& host, int port, uint32_t user, const std::string& token);
    void close();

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
    size_t at = 0;
};
