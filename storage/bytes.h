#pragma once
#include <string>

#include "entry.h"

// Numbers and log entries as bytes, lowest byte first. The disk and the links between the
// servers use the same format for entries.

inline void put_num(std::string& out, uint64_t x, int n) {
    for (int i = 0; i < n; i++) out.push_back((char)(x >> (8 * i)));
}

inline uint64_t get_num(const char* p, int n) {
    uint64_t x = 0;
    for (int i = 0; i < n; i++) x |= (uint64_t)(uint8_t)p[i] << (8 * i);
    return x;
}

const size_t ENTRY_SIZE = 49;

inline void put_entry(std::string& out, const Entry& e) {
    const Request& r = e.r;
    put_num(out, e.term, 8);
    put_num(out, r.kind, 1);
    put_num(out, r.user, 4);
    put_num(out, r.id, 8);
    put_num(out, r.target, 8);
    put_num(out, r.stock, 2);
    put_num(out, r.side, 1);
    put_num(out, r.type, 1);
    put_num(out, (uint64_t)r.price, 8);
    put_num(out, (uint64_t)r.qty, 8);
}

inline Entry get_entry(const char* p) {
    Entry e;
    Request& r = e.r;
    e.term = get_num(p, 8);
    r.kind = (uint8_t)get_num(p + 8, 1);
    r.user = (uint32_t)get_num(p + 9, 4);
    r.id = get_num(p + 13, 8);
    r.target = get_num(p + 21, 8);
    r.stock = (uint16_t)get_num(p + 29, 2);
    r.side = (uint8_t)get_num(p + 31, 1);
    r.type = (uint8_t)get_num(p + 32, 1);
    r.price = (int64_t)get_num(p + 33, 8);
    r.qty = (int64_t)get_num(p + 41, 8);
    return e;
}
