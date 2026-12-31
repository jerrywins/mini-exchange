#pragma once
#include <cstdint>

// Shared types. The engine, disk log, Raft and server all use these.
// All money is in paise (1 rupee = 100 paise). Never use double for money.

const int STOCKS = 10;
const int64_t MAX_PRICE = 1000000000;           // Rs 1 crore for one share
const int64_t MAX_QTY = 1000000;                // shares in one order
const int64_t MAX_TOTAL = 4000000000000000000;  // all cash in the exchange, fits in int64
const int KEEP = 1000;                          // old results and closed orders kept per user

enum Side : uint8_t { BUY = 0, SELL = 1 };
enum Type : uint8_t { LIMIT = 0, MARKET = 1 };

enum Kind : uint8_t {
    NOOP = 0,  // empty log entry, a new Raft leader writes one
    NEW = 1,
    CANCEL = 2,
    BALANCE = 3,
    STATUS = 4
};

struct Request {
    uint8_t kind = NOOP;
    uint32_t user = 0;
    uint64_t id = 0;      // must increase for each user
    uint64_t target = 0;  // CANCEL and STATUS: id of the order
    uint16_t stock = 0;
    uint8_t side = BUY;
    uint8_t type = LIMIT;
    int64_t price = 0;  // for a market order: the worst price the user accepts
    int64_t qty = 0;
};

enum EventKind : uint8_t {
    ACCEPTED = 1,
    REJECTED = 2,
    FILLED = 3,
    CANCELLED = 4,
    CASH = 5,    // balance reply: free and held cash
    SHARES = 6,  // balance reply: free and held shares of one stock
    ORDER = 7    // status reply
};

enum Why : uint8_t {
    NONE = 0,
    BAD_KIND = 1,
    BAD_USER = 2,
    BAD_STOCK = 3,
    BAD_SIDE = 4,
    BAD_TYPE = 5,
    BAD_PRICE = 6,
    BAD_QTY = 7,
    NO_CASH = 8,
    NO_SHARES = 9,
    OLD_ID = 10,     // id was used so long ago that its result is gone
    NOT_OPEN = 11,   // cancel: no such open order for this user
    NOT_FOUND = 12,  // status: no such order, or closed too long ago
    ASKED = 13,      // cancelled because the user asked
    SELF_TRADE = 14, // rest cancelled: next match was the user's own order
    NO_MATCH = 15    // rest of a market order cancelled: nothing left to match
};

struct Event {
    uint8_t kind = 0;
    uint8_t why = NONE;
    uint32_t user = 0;   // who gets this event
    uint64_t req = 0;    // request it answers, 0 if it was not asked for
    uint64_t order = 0;  // the user's own order id
    uint16_t stock = 0;
    uint8_t side = BUY;
    int64_t price = 0;
    int64_t qty = 0;     // FILLED: shares in this fill. CANCELLED: shares cancelled
    int64_t left = 0;    // shares still open after this event
    int64_t filled = 0;  // ORDER: shares filled so far
    int64_t value = 0;   // ORDER: total price of those fills
    int64_t free = 0;    // CASH and SHARES
    int64_t held = 0;    // CASH and SHARES: reserved for open orders

    bool operator==(const Event&) const = default;
};
