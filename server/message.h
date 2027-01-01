#pragma once
#include <string>

#include "../engine/types.h"

// Turns requests and events into bytes and back. See docs/messages.md.
// Request types 1-4 are the same numbers as Kind, reply types 1-7 as EventKind.

const uint32_t MAX_LEN = 1024;  // longest message, without its 4 length bytes
const size_t TOKEN_LEN = 32;
const uint8_t VERSION_1 = 1;

enum MsgType : uint8_t {
    MSG_DONE = 8,
    MSG_LOGIN = 10,
    MSG_LOGIN_OK = 20,
    MSG_LOGIN_BAD = 21,
    MSG_NOT_LEADER = 22
};

// One whole message inside a buffer.
struct Frame {
    uint8_t type = 0;
    const char* body = nullptr;
    size_t size = 0;   // of the body
    size_t total = 0;  // with length and type
};

enum Got { GOT_MORE, GOT_ONE, GOT_BAD };  // need more bytes, one message, broken

// Looks for one message at position `at`.
Got next_frame(const std::string& buf, size_t at, Frame& f);

struct Reply {
    uint8_t type = 0;
    Event e;          // types 1-7
    uint64_t id = 0;  // MSG_DONE: request id. MSG_LOGIN_OK: last id used
};

// Client side
void put_login(std::string& out, uint32_t user, const std::string& token);
void put_request(std::string& out, const Request& r);
bool get_reply(const Frame& f, Reply& r);

// Server side
bool get_login(const Frame& f, uint32_t& user, std::string& token);
bool get_request(const Frame& f, Request& r);  // does not set r.user
void put_event(std::string& out, const Event& e);
void put_number(std::string& out, uint8_t type, uint64_t x);  // DONE and LOGIN_OK
void put_small(std::string& out, uint8_t type, uint8_t x);    // NOT_LEADER
void put_empty(std::string& out, uint8_t type);               // LOGIN_BAD
