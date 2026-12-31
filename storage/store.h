#pragma once
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "../engine/engine.h"
#include "disk.h"
#include "entry.h"

// Keeps everything a server must remember safe on disk. See docs/storage.md.
//
//   vote     the Raft term, and who got the vote in it
//   snap-N   the full state after position N
//   log-K    entries in batches, K counts the files
//
// A batch that starts at position N replaces everything from N on. So a wrong entry is
// never edited: the right one is simply written after it.

// All entries read from the log files, in position order.
struct Tail {
    bool any = false;
    uint64_t first = 1;  // position of list[0]
    std::vector<Entry> list;
    uint64_t end() const { return first + list.size() - 1; }
};

class Store {
public:
    // Takes a snapshot every `every_n` requests. Tests set in_background to false.
    Store(Disk& d, uint64_t every_n = 1000000, bool in_background = true)
        : disk(d), every(every_n), background(in_background) {}
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // On the first start `eng` must hold the accounts, and they are saved.
    // Later its state is replaced by the newest snapshot. False: do not start, see msg.
    bool open(Engine& eng, Saved& s, std::string& msg);

    // These return only when the data is safe. False: stop the server and send nothing.
    bool save_vote(uint64_t term, int vote);
    bool append(uint64_t first, const std::vector<Entry>& entries);
    // Replaces everything: this server was too far behind.
    bool install(Snap s, std::vector<char>& state);

    // Call after the engine has handled entries. Starts a snapshot when it is time.
    bool after_apply(const Engine& eng, uint64_t term);

    Snap newest() const { return snaps.back(); }
    bool read_newest(Snap& s, std::string& state);

    size_t replayed = 0;       // entries read from the log in open()
    size_t dropped = 0;        // bytes of an unfinished last batch dropped in open()
    std::string warning;       // set by open() if a snapshot was damaged
    double longest_pause = 0;  // ms that trading stopped to start a snapshot

private:
    struct LogFile {
        uint64_t number = 0;
        uint64_t top = 0;  // highest position in it
    };

    bool first_start(Engine& eng, std::string& msg);
    bool read_vote(Saved& s);
    bool read_snap(uint64_t n, Snap& s, std::string& state);
    bool load_snap(Engine& eng, uint64_t n, Snap& s);
    bool read_log(LogFile& f, bool last, uint64_t snap, Tail& t, std::string& msg);
    bool new_log();
    bool start_over(uint64_t first);
    bool start_snapshot(Snap at);
    void make_snapshot();  // may run in its own thread
    void write_snapshot();
    bool finish_snapshot();
    bool clean_up();

    Disk& disk;
    uint64_t every;
    bool background;
    bool long_log = false;

    std::vector<LogFile> logs;  // oldest first, the last one is being written
    std::vector<Snap> snaps;    // oldest first

    enum State { IDLE, WRITING, WRITTEN, FAILED };
    std::atomic<int> state{IDLE};
    std::thread th;
    // While WRITING, only the thread uses these:
    std::vector<char> buf;           // the state being written
    Snap buf_at;                     // its position
    uint64_t from = 0;               // the snapshot it is built from
    std::vector<LogFile> from_logs;  // and the logs to replay on top
};
