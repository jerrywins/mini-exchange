#include "store.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace std;

static const string BATCH_MARK = "MXB2";
static const string SNAP_MARK = "MXS2";
static const string VOTE_MARK = "MXV2";
static const size_t BATCH_HEAD = 32;  // mark, checksum, body size, first, time, count
static const size_t ENTRY_SIZE = 49;
static const size_t SNAP_HEAD = 24;    // mark, checksum, position, term
static const size_t VOTE_SIZE = 24;    // mark, checksum, term, vote
static const size_t KEEP_SNAPS = 2;    // the older one is used if the newer one is damaged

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

// Mark and checksum in front of the bytes they protect.
static string seal(const string& mark, const string& s) {
    string out = mark;
    put(out, crc(s.data(), s.size()), 4);
    return out + s;
}

// ---- one batch ----

struct Batch {
    uint64_t first = 0;
    vector<Entry> entries;
    size_t size = 0;  // in the file
};

static string pack(uint64_t first, const vector<Entry>& entries) {
    uint64_t ms = (uint64_t)chrono::duration_cast<chrono::milliseconds>(
                      chrono::system_clock::now().time_since_epoch()).count();
    string s;
    s.reserve(BATCH_HEAD + entries.size() * ENTRY_SIZE);
    put(s, entries.size() * ENTRY_SIZE, 4);
    put(s, first, 8);
    put(s, ms, 8);  // only for people to read
    put(s, entries.size(), 4);
    for (const Entry& e : entries) {
        const Request& r = e.r;
        put(s, e.term, 8);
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
    return seal(BATCH_MARK, s);
}

// False if there is no whole, undamaged batch at this place.
static bool unpack(const string& data, size_t at, Batch& b) {
    if (data.size() - at < BATCH_HEAD || data.compare(at, 4, BATCH_MARK) != 0) return false;
    const char* p = data.data() + at;
    size_t body = num(p + 8, 4), n = num(p + 28, 4);
    if (body != n * ENTRY_SIZE || data.size() - at - BATCH_HEAD < body) return false;
    if (crc(p + 8, BATCH_HEAD - 8 + body) != num(p + 4, 4)) return false;
    b.first = num(p + 12, 8);
    b.size = BATCH_HEAD + body;
    b.entries.clear();
    p += BATCH_HEAD;
    for (size_t i = 0; i < n; i++, p += ENTRY_SIZE) {
        Entry e;
        Request& r = e.r;
        e.term = num(p, 8);
        r.kind = (uint8_t)num(p + 8, 1);
        r.user = (uint32_t)num(p + 9, 4);
        r.id = num(p + 13, 8);
        r.target = num(p + 21, 8);
        r.stock = (uint16_t)num(p + 29, 2);
        r.side = (uint8_t)num(p + 31, 1);
        r.type = (uint8_t)num(p + 32, 1);
        r.price = (int64_t)num(p + 33, 8);
        r.qty = (int64_t)num(p + 41, 8);
        b.entries.push_back(e);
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

bool Store::open(Engine& eng, Saved& s, string& msg) {
    vector<string> names;
    if (!disk.list(names)) {
        msg = "cannot read the data folder";
        return false;
    }
    vector<uint64_t> found_logs, found_snaps;
    for (const string& x : names) {
        uint64_t k;
        if (is_kind(x, "log", k)) found_logs.push_back(k);
        else if (is_kind(x, "snap", k)) found_snaps.push_back(k);
        else if (x == "snap.tmp" || x == "vote.tmp") disk.remove(x);  // never finished
    }
    sort(found_logs.begin(), found_logs.end());
    sort(found_snaps.begin(), found_snaps.end());
    for (uint64_t k : found_logs) {
        LogFile f;
        f.number = k;
        logs.push_back(f);
    }

    if (found_snaps.empty()) {
        if (!logs.empty()) {
            msg = "there is a log but no snapshot, files are missing";
            return false;
        }
        return first_start(eng, msg);
    }
    if (!read_vote(s)) {
        msg = "the vote file is missing or damaged, or this folder is from an older version";
        return false;
    }

    // The newest snapshot that is not damaged. The older ones are kept as well.
    bool loaded = false;
    while (!found_snaps.empty() && !loaded) {
        loaded = load_snap(eng, found_snaps.back(), s.snap);
        if (!loaded) {
            warning = file_name("snap", found_snaps.back()) + " is damaged, using an older one";
            found_snaps.pop_back();
        }
    }
    if (!loaded) {
        msg = "all snapshots are damaged";
        return false;
    }
    for (uint64_t k : found_snaps) {
        Snap x;
        x.index = k;
        snaps.push_back(x);
    }
    snaps.back() = s.snap;

    Tail t;
    for (size_t i = 0; i < logs.size(); i++) {
        if (!read_log(logs[i], i + 1 == logs.size(), s.snap.index, t, msg)) return false;
    }
    if (t.any && t.first > s.snap.index + 1) {
        msg = "entries are missing after position " + to_string(s.snap.index);
        return false;
    }

    // What we just read may still be only in memory, for example after kill -9. Make it safe
    // before using it, and before a newer log file exists.
    bool ok = logs.empty() || disk.sync(file_name("log", logs.back().number));
    ok = ok && disk.sync_names();
    bool fits = t.any && t.end() >= s.snap.index;
    if (fits && t.first <= s.snap.index) {
        // The entry under the snapshot must be the same one. If not, the server stopped
        // while it was replacing a wrong log, and the wrong rest must go.
        fits = t.list[s.snap.index - t.first].term == s.snap.term;
    }
    if (fits) {
        s.entries.assign(t.list.begin() + (long)(s.snap.index + 1 - t.first), t.list.end());
    } else {
        ok = ok && start_over(s.snap.index + 1);
    }
    if (!ok) msg = "cannot write to the data folder";
    replayed = s.entries.size();
    long_log = replayed >= every;
    return ok;
}

bool Store::first_start(Engine& eng, string& msg) {
    eng.save(buf);
    buf_at = Snap();
    bool ok = save_vote(0, -1);
    if (ok) write_snapshot();
    ok = ok && state == WRITTEN && finish_snapshot() && new_log();
    if (!ok) msg = "cannot write to the data folder";
    return ok;
}

bool Store::read_vote(Saved& s) {
    string d;
    if (!disk.read("vote", d) || d.size() != VOTE_SIZE || d.compare(0, 4, VOTE_MARK) != 0) return false;
    if (num(d.data() + 4, 4) != crc(d.data() + 8, d.size() - 8)) return false;
    s.term = num(d.data() + 8, 8);
    s.vote = (int)(int64_t)num(d.data() + 16, 8);
    return true;
}

bool Store::read_snap(uint64_t n, Snap& s, string& data) {
    if (!disk.read(file_name("snap", n), data) || data.size() < SNAP_HEAD) return false;
    if (data.compare(0, 4, SNAP_MARK) != 0 || num(data.data() + 8, 8) != n) return false;
    if (num(data.data() + 4, 4) != crc(data.data() + 8, data.size() - 8)) return false;
    s.index = n;
    s.term = num(data.data() + 16, 8);
    data.erase(0, SNAP_HEAD);
    return true;
}

bool Store::read_newest(Snap& s, string& data) { return read_snap(snaps.back().index, s, data); }

bool Store::load_snap(Engine& eng, uint64_t n, Snap& s) {
    string data;
    if (!read_snap(n, s, data)) return false;
    return eng.load(vector<char>(data.begin(), data.end())) && eng.last_index() == n;
}

// Adds the entries of one file to `t`. Positions up to `snap` are in the snapshot.
bool Store::read_log(LogFile& f, bool last, uint64_t snap, Tail& t, string& msg) {
    string name = file_name("log", f.number), data;
    if (!disk.read(name, data)) {
        msg = "cannot read " + name;
        return false;
    }
    size_t at = 0;
    Batch b;
    while (at < data.size() && unpack(data, at, b)) {
        // An empty batch means: start over. Files from before it may have come back after a
        // power cut, if deleting them was not safe yet. Nothing in them counts.
        if (!t.any || b.entries.empty() || b.first <= t.first) {
            t.list.clear();
            t.first = b.first;
        } else if (b.first <= t.end() + 1) {
            t.list.resize(b.first - t.first);  // the new batch replaces the rest
        } else {
            // A gap is fine only if the snapshot covers it.
            if (b.first > snap + 1) {
                msg = name + ": entries are missing before position " + to_string(b.first);
                return false;
            }
            t.list.clear();
            t.first = b.first;
        }
        t.any = true;
        t.list.insert(t.list.end(), b.entries.begin(), b.entries.end());
        f.top = max(f.top, t.end());
        at += b.size;
    }
    if (at == data.size()) return true;

    // Something is wrong here. The next batch is only written after this one is safe.
    // So if this is the very end, the batch was cut off by a crash, and nobody was told
    // about it. But if a good batch follows, or a newer file, saved entries are damaged.
    bool more = !last;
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
    // Safe before a newer file exists, or the bad bytes could come back in the middle.
    if (!disk.cut(name, at) || !disk.sync(name)) {
        msg = "cannot repair " + name;
        return false;
    }
    return true;
}

// ---- running ----

bool Store::save_vote(uint64_t term, int vote) {
    string s;
    put(s, term, 8);
    put(s, (uint64_t)(int64_t)vote, 8);
    return disk.write_file("vote.tmp", seal(VOTE_MARK, s), vector<char>()) && disk.rename("vote.tmp", "vote") &&
           disk.sync_names();
}

bool Store::append(uint64_t first, const vector<Entry>& entries) {
    LogFile& f = logs.back();
    string name = file_name("log", f.number);
    f.top = max(f.top, first + entries.size() - 1);
    return disk.append(name, pack(first, entries)) && disk.sync(name);
}

bool Store::new_log() {
    LogFile f;
    f.number = logs.empty() ? 1 : logs.back().number + 1;
    string name = file_name("log", f.number);
    if (!disk.append(name, "") || !disk.sync(name) || !disk.sync_names()) return false;
    logs.push_back(f);
    return true;
}

// Forget all entries. The next one will be at `first`, right after a snapshot.
bool Store::start_over(uint64_t first) { return new_log() && append(first, vector<Entry>()); }

bool Store::install(Snap s, vector<char>& data) {
    if (th.joinable()) th.join();
    if (state == FAILED) return false;
    if (state == WRITTEN && !finish_snapshot()) return false;
    buf.swap(data);
    buf_at = s;
    write_snapshot();
    if (state != WRITTEN) return false;
    state = IDLE;
    if (!start_over(s.index + 1)) return false;
    // Everything older belongs to a history that no longer counts.
    for (const Snap& x : snaps) {
        if (x.index != s.index && !disk.remove(file_name("snap", x.index))) return false;
    }
    while (logs.size() > 1) {
        if (!disk.remove(file_name("log", logs[0].number))) return false;
        logs.erase(logs.begin());
    }
    snaps.assign(1, s);
    long_log = false;
    return true;
}

bool Store::after_apply(const Engine& eng, uint64_t term) {
    if (state == FAILED) return false;
    if (state == WRITTEN && !finish_snapshot()) return false;
    if (state != IDLE || eng.last_index() - snaps.back().index < every) return true;
    Snap at;
    at.index = eng.last_index();
    at.term = term;
    if (!long_log) return start_snapshot(at);

    // A long log at the start means the last snapshots never finished. Save one now and
    // wait for it. Otherwise a server that keeps crashing has more to replay every time.
    long_log = false;
    eng.save(buf);
    buf_at = at;
    if (!new_log()) return false;
    write_snapshot();
    return state == WRITTEN && finish_snapshot();
}

// Trading only waits for a new log file. The snapshot is then built in another thread,
// from the last snapshot and the logs after it, which nobody writes to any more. The
// engine is deterministic, so this gives the same state without copying the live one.
bool Store::start_snapshot(Snap at) {
    auto t0 = chrono::steady_clock::now();
    buf_at = at;
    from = snaps.back().index;
    from_logs = logs;
    if (!new_log()) return false;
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
    Snap s;
    Tail t;
    string msg;
    bool ok = load_snap(e, from, s);
    for (LogFile& f : from_logs) ok = ok && read_log(f, false, from, t, msg);
    ok = ok && t.any && t.first <= from + 1 && t.end() >= buf_at.index;
    vector<Event> out;
    // The files may hold more, but only entries up to buf_at are committed for sure.
    for (uint64_t i = from + 1; ok && i <= buf_at.index; i++) e.apply(i, t.list[i - t.first].r, out);
    if (!ok) {
        state = FAILED;
        return;
    }
    e.save(buf);
    write_snapshot();
}

// Written under another name first, so a half-written snapshot is never used.
void Store::write_snapshot() {
    string pos;
    put(pos, buf_at.index, 8);
    put(pos, buf_at.term, 8);
    string head = SNAP_MARK;
    put(head, crc(buf.data(), buf.size(), crc(pos.data(), pos.size())), 4);
    head += pos;
    bool ok = disk.write_file("snap.tmp", head, buf) && disk.rename("snap.tmp", file_name("snap", buf_at.index)) &&
              disk.sync_names();
    state = ok ? WRITTEN : FAILED;
}

bool Store::finish_snapshot() {
    if (th.joinable()) th.join();
    state = IDLE;
    snaps.push_back(buf_at);
    return clean_up();
}

// Delete files that are no longer needed.
bool Store::clean_up() {
    while (snaps.size() > KEEP_SNAPS) {
        if (!disk.remove(file_name("snap", snaps[0].index))) return false;
        snaps.erase(snaps.begin());
    }
    while (logs.size() > 1 && logs[0].top <= snaps[0].index) {
        if (!disk.remove(file_name("log", logs[0].number))) return false;
        logs.erase(logs.begin());
    }
    return true;
}
