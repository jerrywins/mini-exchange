#pragma once
#include <string>
#include <vector>

// Where one server of the group listens.
struct Address {
    std::string host;
    int port = 0;  // for clients
    int link = 0;  // for the other servers
};

// The group file, the same on every server:
//
//   secret SOME-LONG-RANDOM-TEXT
//   server 127.0.0.1 9001 9101
//   server 127.0.0.1 9002 9102
//   server 127.0.0.1 9003 9103
//
// Servers are numbered 1, 2, 3 in this order. Inside the program they are 0, 1, 2.
struct Group {
    std::string secret;  // servers without it are turned away
    std::vector<Address> servers;
};

bool load_group(const std::string& path, Group& g, std::string& msg);

// For clients: "127.0.0.1:9001,127.0.0.1:9002,127.0.0.1:9003", in the same order.
bool parse_addresses(const std::string& text, std::vector<Address>& out);
