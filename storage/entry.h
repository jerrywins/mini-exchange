#pragma once
#include <vector>

#include "../engine/types.h"

// One place in the Raft log.
struct Entry {
    uint64_t term = 0;  // when the leader took it
    Request r;
};

// The state after position `index`, which was written in `term`.
struct Snap {
    uint64_t index = 0;
    uint64_t term = 0;
};

// What a server remembers over a restart.
struct Saved {
    uint64_t term = 0;
    int vote = -1;               // who got this server's vote in that term, -1 is nobody
    Snap snap;                   // the engine starts from here
    std::vector<Entry> entries;  // after the snapshot. Not all of them may be committed
};
