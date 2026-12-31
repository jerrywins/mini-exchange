#pragma once
#include <string>
#include <vector>

#include "../engine/engine.h"
#include "../storage/store.h"
#include "raft.h"

// One exchange server without its sockets: Raft, the disk and the engine together.
// The real server and the simulator both use this.
//
// Each round:
//   propose / step / tick
//   begin(out)   send `out` now
//   save(out)    saves to disk, then send `out`
//   next(a)      until it is false: one request the engine has handled
//   finish()

struct Applied {
    uint64_t index = 0;
    Entry entry;
    std::vector<Event> events;
};

class Node {
public:
    // `every`: take a snapshot after so many requests.
    Node(int me, int n, Disk& d, uint64_t every = 1000000, bool background = true, uint64_t seed = 1)
        : raft(me, n, seed), store(d, every, background), keep(every / 10) {}

    // On the first start `e` must hold the accounts.
    bool open(Engine& e, std::string& msg);

    bool propose(const Request& r) { return raft.propose(r); }
    void step(const Msg& m) { raft.step(m); }
    void tick() { raft.tick(); }

    void begin(std::vector<Msg>& out);
    // False from save or finish: the disk failed. Stop, and send nothing more.
    bool save(std::vector<Msg>& out);
    bool next(Applied& a);
    bool finish();

    // For a group of one: does everything that is waiting.
    bool settle();

    Raft raft;
    Store store;
    long writes = 0;

private:
    Engine* eng = nullptr;
    uint64_t keep;  // entries kept in memory for servers that are a little behind
    Work work;
};
