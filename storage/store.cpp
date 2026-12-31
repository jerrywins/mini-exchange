#include "store.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace std;

static const string BATCH_MARK = "MXB1";
static const string SNAP_MARK = "MXS1";
static const size_t BATCH_HEAD = 40;  // mark, checksum, body size, term, first, time, count
static const size_t REQ_SIZE = 41;
static const size_t SNAP_HEAD = 16;   // mark, checksum, position
static const uint64_t KEEP_SNAPS = 2;  // the older one is used if the newer one is damaged

// ---- bytes ----

static void put(string& out, uint64_t x, int n) {
    for (int i = 0; i < n; i++) out.push_back((char)(x >> (8 * i)));
}

static uint64_t num(const char* p, int n) {
    uint64_t x = 0;
    for (int i = 0; i < n; i++) x |= (uint64_t)(uint8_t)p[i] << (8 * i);
    return x;
}

struct CrcTable {
    uint32_t t[256];
    CrcTable() {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
    }
};
static const CrcTable table;

// Standard CRC-32. To continue over a second piece, pass the first result as `c`.
static uint32_t crc(const char* p, size_t n, uint32_t c = 0) {
    c = ~c;
    for (size_t i = 0; i < n; i++) c = table.t[(c ^ (uint8_t)p[i]) & 255] ^ (c >> 8);
    return ~c;
}

// ---- one batch ----

struct Batch {
    uint64_t first = 0;
    vector<Request> reqs;
    size_t size = 0;  // in the file
};

static string pack(uint64_t first, const vector<Request>& reqs, uint64_t ms) {
    string s;
    s.reserve(BATCH_HEAD + reqs.size() * REQ_SIZE);
    put(s, reqs.size() * REQ_SIZE, 4);
    put(s, 0, 8);  // Raft term, for the next stage
    put(s, first, 8);
    put(s, ms, 8);
    put(s, reqs.size(), 4);
    for (const Request& r : reqs) {
        put(s, r.kind, 1);
        put(s, r.user, 4);
        put(s, r.id, 8);
        put(s, r.target, 8);
        put(s, r.stock, 2);
        put(s, r.side, 1);
        put(s, r.type, 1);
        put(s, (uint64_t)r.price, 8);
        put(s, (uint64_t)r.qty, 8);
    }
    string head = BATCH_MARK;
    put(head, crc(s.data(), s.size()), 4);
    return head + s;
}

// False if there is no whole, undamaged batch at this place.
static bool unpack(const string& data, size_t at, Batch& b) {
    if (data.size() - at < BATCH_HEAD || data.compare(at, 4, BATCH_MARK) != 0) return false;
    const char* p = data.data() + at;
    size_t body = num(p + 8, 4), n = num(p + 36, 4);
    if (body != n * REQ_SIZE || data.size() - at - BATCH_HEAD < body) return false;
    if (crc(p + 8, BATCH_HEAD - 8 + body) != num(p + 4, 4)) return false;
    b.first = num(p + 20, 8);
    b.size = BATCH_HEAD + body;
    b.reqs.clear();
    p += BATCH_HEAD;
    for (size_t i = 0; i < n; i++, p += REQ_SIZE) {
        Request r;
        r.kind = (uint8_t)num(p, 1);
        r.user = (uint32_t)num(p + 1, 4);
        r.id = num(p + 5, 8);
        r.target = num(p + 13, 8);
        r.stock = (uint16_t)num(p + 21, 2);
        r.side = (uint8_t)num(p + 23, 1);
        r.type = (uint8_t)num(p + 24, 1);
        r.price = (int64_t)num(p + 25, 8);
        r.qty = (int64_t)num(p + 33, 8);
        b.reqs.push_back(r);
    }
    return true;
}

// ---- file names ----

static string file_name(const char* kind, uint64_t n) {
    char s[40];
    snprintf(s, sizeof(s), "%s-%020llu", kind, (unsigned long long)n);
    return s;
}

static bool is_kind(const string& name, const string& kind, uint64_t& n) {
    if (name.size() != kind.size() + 21 || name.compare(0, kind.size() + 1, kind + "-") != 0) return false;
    n = strtoull(name.c_str() + kind.size() + 1, nullptr, 10);
    return name == file_name(kind.c_str(), n);
}

// ---- starting ----

Store::~Store() {
    if (th.joinable()) th.join();
}

bool Store::open(Engine& eng, string& msg) {
    vector<string> names;
    if (!disk.list(names)) {
        msg = "cannot read the data folder";
        return false;
    }
    for (const string& s : names) {
        uint64_t n;
        if (is_kind(s, "log", n)) logs.push_back(n);
        else if (is_kind(s, "snap", n)) snaps.push_back(n);
        else if (s == "snap.tmp") disk.remove(s);  // a snapshot that was never finished
    }
    sort(logs.begin(), logs.end());
    sort(snaps.begin(), snaps.end());

    if (snaps.empty()) {
        if (!logs.empty()) {
            msg = "there is a log but no snapshot, files are missing";
            return false;
        }
        // First start: save the accounts, then open the first log.
        eng.save(buf);
        buf_at = 0;
        write_snapshot();
        if (state != WRITTEN || !finish_snapshot() || !new_log(1)) {
            msg = "cannot write to the data folder";
            return false;
        }
        return true;
    }

    // The newest snapshot that is not damaged.
    bool loaded = false;
    while (!snaps.empty() && !loaded) {
        loaded = load_snap(eng, snaps.back());
        if (!loaded) {
            warning = file_name("snap", snaps.back()) + " is damaged, using an older one";
            snaps.pop_back();
        }
    }
    if (!loaded) {
        msg = "all snapshots are damaged";
        return false;
    }

    uint64_t end = 0;  // last position in the newest log file
    for (size_t i = 0; i < logs.size(); i++) {
        bool newest = i + 1 == logs.size();
        if (!newest && logs[i + 1] <= eng.last_index() + 1) continue;  // all of it is in the snapshot
        if (!replay(eng, file_name("log", logs[i]), newest, end, msg)) return false;
    }
    replayed = eng.last_index() - snaps.back();
    string bad;
    if (!eng.check(bad)) {
        msg = "money rule broken after replay: " + bad;
        return false;
    }

    // What we just read may still be only in memory. Make it safe before trading on it.
    bool ok = true;
    if (logs.empty() || end != eng.last_index()) ok = new_log(eng.last_index() + 1);
    else ok = disk.sync(file_name("log", logs.back())) && disk.sync_names();

    // A long log means the last snapshots never finished. Save one now, before trading.
    // Otherwise a server that keeps crashing would have more to replay every time.
    if (ok && replayed >= every) {
        eng.save(buf);
        buf_at = eng.last_index();
        ok = logs.back() == buf_at + 1 || new_log(buf_at + 1);
        if (ok) write_snapshot();
        ok = ok && state == WRITTEN && finish_snapshot();
    }
    if (!ok) msg = "cannot write to the data folder";
    return ok;
}

bool Store::load_snap(Engine& eng, uint64_t n) {
    string data;
    if (!disk.read(file_name("snap", n), data) || data.size() < SNAP_HEAD) return false;
    if (data.compare(0, 4, SNAP_MARK) != 0 || num(data.data() + 8, 8) != n) return false;
    if (num(data.data() + 4, 4) != crc(data.data() + 8, data.size() - 8)) return false;
    return eng.load(vector<char>(data.begin() + SNAP_HEAD, data.end())) && eng.last_index() == n;
}

bool Store::replay(Engine& eng, const string& name, bool newest, uint64_t& end, string& msg) {
    string data;
    if (!disk.read(name, data)) {
        msg = "cannot read " + name;
        return false;
    }
    end = strtoull(name.c_str() + 4, nullptr, 10) - 1;
    vector<Event> out;
    size_t at = 0;
    Batch b;
    while (at < data.size() && unpack(data, at, b)) {
        if (b.first != end + 1 || b.first > eng.last_index() + 1) {
            msg = name + ": requests are missing before position " + to_string(b.first);
            return false;
        }
        for (const Request& r : b.reqs) {
            end++;
            if (end <= eng.last_index()) continue;  // already in the snapshot
            eng.apply(end, r, out);
        }
        at += b.size;
    }
    if (at == data.size()) return true;

    // Something is wrong here. The next batch is only written after this one is safe.
    // So if this is the very end, the batch was cut off by a crash, and nobody got a
    // reply to it. But if a good batch follows, or a newer file, saved orders are damaged.
    bool more = !newest;
    size_t p = data.find(BATCH_MARK, at + 1);
    while (p != string::npos && !more) {
        more = unpack(data, p, b);
        p = data.find(BATCH_MARK, p + 1);
    }
    if (more) {
        msg = name + " is damaged in the middle, at byte " + to_string(at) + ". Not starting.";
        return false;
    }
    dropped = data.size() - at;
    if (!disk.cut(name, at)) {
        msg = "cannot repair " + name;
        return false;
    }
    return true;
}

// ---- running ----

bool Store::append(uint64_t first, const vector<Request>& batch, uint64_t ms) {
    string name = file_name("log", logs.back());
    return disk.append(name, pack(first, batch, ms)) && disk.sync(name);
}

bool Store::new_log(uint64_t first) {
    string name = file_name("log", first);
    if (!disk.append(name, "") || !disk.sync(name) || !disk.sync_names()) return false;
    logs.push_back(first);
    return true;
}

bool Store::after_batch(const Engine& eng) {
    if (state == FAILED) return false;
    if (state == WRITTEN && !finish_snapshot()) return false;
    if (state == IDLE && eng.last_index() - snaps.back() >= every) return start_snapshot(eng.last_index());
    return true;
}

// Trading only waits for a new log file. The snapshot is then built in another thread,
// from the last snapshot and the logs after it, which nobody writes to any more. The
// engine is deterministic, so this gives the same state without copying the live one.
bool Store::start_snapshot(uint64_t at) {
    auto t0 = chrono::steady_clock::now();
    buf_at = at;
    base = snaps.back();
    base_logs.clear();
    for (size_t i = 0; i < logs.size(); i++) {
        if (i + 1 == logs.size() || logs[i + 1] > base + 1) base_logs.push_back(logs[i]);
    }
    if (!new_log(buf_at + 1)) return false;
    double ms = chrono::duration<double, milli>(chrono::steady_clock::now() - t0).count();
    longest_pause = max(longest_pause, ms);

    state = WRITING;
    if (background) {
        th = thread(&Store::make_snapshot, this);
        return true;
    }
    make_snapshot();
    return state == WRITTEN && finish_snapshot();
}

void Store::make_snapshot() {
    Engine e;
    string msg;
    uint64_t end = 0;
    bool ok = load_snap(e, base);
    for (uint64_t n : base_logs) ok = ok && replay(e, file_name("log", n), false, end, msg);
    if (!ok || e.last_index() != buf_at) {
        state = FAILED;
        return;
    }
    e.save(buf);
    write_snapshot();
}

// Written under another name first, so a half-written snapshot is never used.
void Store::write_snapshot() {
    string pos;
    put(pos, buf_at, 8);
    string head = SNAP_MARK;
    put(head, crc(buf.data(), buf.size(), crc(pos.data(), pos.size())), 4);
    head += pos;
    bool ok = disk.write_file("snap.tmp", head, buf) && disk.rename("snap.tmp", file_name("snap", buf_at)) &&
              disk.sync_names();
    state = ok ? WRITTEN : FAILED;
}

// The new snapshot is safe. Delete files that are no longer needed.
bool Store::finish_snapshot() {
    if (th.joinable()) th.join();
    state = IDLE;
    snaps.push_back(buf_at);
    while (snaps.size() > KEEP_SNAPS) {
        if (!disk.remove(file_name("snap", snaps[0]))) return false;
        snaps.erase(snaps.begin());
    }
    while (logs.size() > 1 && logs[1] <= snaps[0] + 1) {
        if (!disk.remove(file_name("log", logs[0]))) return false;
        logs.erase(logs.begin());
    }
    return true;
}
