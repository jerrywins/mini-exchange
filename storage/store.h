#pragma once
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "../engine/engine.h"
#include "disk.h"

// Keeps the exchange safe on disk. See docs/storage.md.
//
//   log-N    requests from position N on, in batches
//   snap-N   the full state after position N
//
// The rule: a batch is on disk before anyone gets a reply to it.
// After a restart: load the newest snapshot, then replay the log after it.

class Store {
public:
    // Takes a snapshot every `every` requests. Tests set background to false.
    Store(Disk& d, uint64_t every_n = 1000000, bool in_background = true)
        : disk(d), every(every_n), background(in_background) {}
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    // On the first start `eng` must hold the accounts, and they are saved.
    // Later its state is replaced by the saved one. False: do not start, see msg.
    bool open(Engine& eng, std::string& msg);

    // Saves one batch. Its first request has position `first`.
    // False: stop the server and do not reply. `ms` is the time, only for people to read.
    bool append(uint64_t first, const std::vector<Request>& batch, uint64_t ms);

    // Call after the engine has handled the batch. Starts a snapshot when it is time.
    bool after_batch(const Engine& eng);

    uint64_t replayed = 0;    // requests read from the log in open()
    size_t dropped = 0;       // bytes of an unfinished last batch dropped in open()
    std::string warning;      // set by open() if a snapshot was damaged
    double longest_pause = 0; // ms that trading stopped to start a snapshot

private:
    bool load_snap(Engine& eng, uint64_t n);
    bool replay(Engine& eng, const std::string& name, bool newest, uint64_t& end, std::string& msg);
    bool new_log(uint64_t first);
    bool start_snapshot(uint64_t at);
    void make_snapshot();   // may run in its own thread
    void write_snapshot();
    bool finish_snapshot();

    Disk& disk;
    uint64_t every;
    bool background;

    std::vector<uint64_t> logs;   // first position in each log file, oldest first
    std::vector<uint64_t> snaps;  // position of each snapshot, oldest first

    enum State { IDLE, WRITING, WRITTEN, FAILED };
    std::atomic<int> state{IDLE};
    std::thread th;
    // While WRITING, only the thread uses these:
    std::vector<char> buf;            // the state being written
    uint64_t buf_at = 0;              // its position
    uint64_t base = 0;                // the snapshot it is built from
    std::vector<uint64_t> base_logs;  // and the logs to replay on top
};
