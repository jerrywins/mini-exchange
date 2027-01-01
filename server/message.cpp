#include "message.h"

using namespace std;

// Adds the lowest n bytes of x, lowest byte first.
static void put(string& out, uint64_t x, int n) {
    for (int i = 0; i < n; i++) out.push_back((char)(x >> (8 * i)));
}

static uint64_t read_num(const char* p, int n) {
    uint64_t x = 0;
    for (int i = 0; i < n; i++) x |= (uint64_t)(uint8_t)p[i] << (8 * i);
    return x;
}

static void head(string& out, uint8_t type, uint32_t body) {
    put(out, body + 1, 4);
    put(out, type, 1);
}

// Reads the fields of a body one after another.
struct Body {
    const char* p;
    explicit Body(const Frame& f) : p(f.body) {}
    uint64_t get(int n) {
        uint64_t x = read_num(p, n);
        p += n;
        return x;
    }
};

Got next_frame(const string& buf, size_t at, Frame& f) {
    size_t have = buf.size() - at;
    if (have < 4) return GOT_MORE;
    uint32_t len = (uint32_t)read_num(buf.data() + at, 4);
    if (len < 1 || len > MAX_LEN) return GOT_BAD;  // checked before waiting for the rest
    if (have < 4 + (size_t)len) return GOT_MORE;
    f.type = (uint8_t)buf[at + 4];
    f.body = buf.data() + at + 5;
    f.size = len - 1;
    f.total = 4 + (size_t)len;
    return GOT_ONE;
}

void put_login(string& out, uint32_t user, const string& token) {
    string t = token;
    t.resize(TOKEN_LEN, '\0');
    head(out, MSG_LOGIN, 1 + 4 + TOKEN_LEN);
    put(out, VERSION_1, 1);
    put(out, user, 4);
    out += t;
}

bool get_login(const Frame& f, uint32_t& user, string& token) {
    if (f.type != MSG_LOGIN || f.size != 1 + 4 + TOKEN_LEN) return false;
    Body b(f);
    if (b.get(1) != VERSION_1) return false;
    user = (uint32_t)b.get(4);
    token.assign(b.p, TOKEN_LEN);
    return true;
}

void put_request(string& out, const Request& r) {
    if (r.kind == NEW) {
        head(out, NEW, 28);
        put(out, r.id, 8);
        put(out, r.stock, 2);
        put(out, r.side, 1);
        put(out, r.type, 1);
        put(out, r.price, 8);
        put(out, r.qty, 8);
    } else if (r.kind == BALANCE) {
        head(out, BALANCE, 8);
        put(out, r.id, 8);
    } else {  // CANCEL and STATUS
        head(out, r.kind, 16);
        put(out, r.id, 8);
        put(out, r.target, 8);
    }
}

bool get_request(const Frame& f, Request& r) {
    r = Request();
    r.kind = f.type;
    Body b(f);
    if (f.type == NEW) {
        if (f.size != 28) return false;
        r.id = b.get(8);
        r.stock = (uint16_t)b.get(2);
        r.side = (uint8_t)b.get(1);
        r.type = (uint8_t)b.get(1);
        r.price = (int64_t)b.get(8);
        r.qty = (int64_t)b.get(8);
        return true;
    }
    if (f.type == CANCEL || f.type == STATUS) {
        if (f.size != 16) return false;
        r.id = b.get(8);
        r.target = b.get(8);
        return true;
    }
    if (f.type == BALANCE) {
        if (f.size != 8) return false;
        r.id = b.get(8);
        return true;
    }
    return false;
}

// Body size of each event type, 0 if there is no such type.
static uint32_t event_size(uint8_t kind) {
    if (kind == ACCEPTED) return 35;
    if (kind == REJECTED) return 17;
    if (kind == FILLED) return 43;
    if (kind == CANCELLED) return 25;
    if (kind == CASH) return 24;
    if (kind == SHARES) return 26;
    if (kind == ORDER) return 59;
    return 0;
}

void put_event(string& out, const Event& e) {
    head(out, e.kind, event_size(e.kind));
    put(out, e.req, 8);
    if (e.kind == CASH || e.kind == SHARES) {
        if (e.kind == SHARES) put(out, e.stock, 2);
        put(out, e.free, 8);
        put(out, e.held, 8);
        return;
    }
    put(out, e.order, 8);
    if (e.kind == REJECTED) {
        put(out, e.why, 1);
        return;
    }
    if (e.kind == CANCELLED) {
        put(out, e.qty, 8);
        put(out, e.why, 1);
        return;
    }
    // ACCEPTED, FILLED and ORDER start the same way
    put(out, e.stock, 2);
    put(out, e.side, 1);
    put(out, e.price, 8);
    put(out, e.qty, 8);
    if (e.kind == ACCEPTED) return;
    put(out, e.left, 8);
    if (e.kind == FILLED) return;
    put(out, e.filled, 8);
    put(out, e.value, 8);
}

void put_number(string& out, uint8_t type, uint64_t x) {
    head(out, type, 8);
    put(out, x, 8);
}

void put_small(string& out, uint8_t type, uint8_t x) {
    head(out, type, 1);
    put(out, x, 1);
}

void put_empty(string& out, uint8_t type) { head(out, type, 0); }

bool get_reply(const Frame& f, Reply& r) {
    r = Reply();
    r.type = f.type;
    Body b(f);
    if (f.type == MSG_LOGIN_BAD) return f.size == 0;
    if (f.type == MSG_DONE || f.type == MSG_LOGIN_OK) {
        if (f.size != 8) return false;
        r.id = b.get(8);
        return true;
    }
    if (f.type == MSG_NOT_LEADER) {
        if (f.size != 1) return false;
        r.id = b.get(1);
        return true;
    }

    uint32_t want = event_size(f.type);
    if (want == 0 || f.size != want) return false;
    Event& e = r.e;
    e.kind = f.type;
    e.req = b.get(8);
    if (e.kind == CASH || e.kind == SHARES) {
        if (e.kind == SHARES) e.stock = (uint16_t)b.get(2);
        e.free = (int64_t)b.get(8);
        e.held = (int64_t)b.get(8);
        return true;
    }
    e.order = b.get(8);
    if (e.kind == REJECTED) {
        e.why = (uint8_t)b.get(1);
        return true;
    }
    if (e.kind == CANCELLED) {
        e.qty = (int64_t)b.get(8);
        e.why = (uint8_t)b.get(1);
        return true;
    }
    e.stock = (uint16_t)b.get(2);
    e.side = (uint8_t)b.get(1);
    e.price = (int64_t)b.get(8);
    e.qty = (int64_t)b.get(8);
    if (e.kind == ACCEPTED) {
        e.left = e.qty;
        return true;
    }
    e.left = (int64_t)b.get(8);
    if (e.kind == FILLED) return true;
    e.filled = (int64_t)b.get(8);
    e.value = (int64_t)b.get(8);
    return true;
}
