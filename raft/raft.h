#pragma once
#include <deque>
#include <random>
#include <string>
#include <vector>

#include "../storage/entry.h"

// The Raft algorithm and nothing else: no network, no disk, no clock, no threads.
// It gets messages and timer ticks. It gives back what to save and what to send.
// So a test can run three servers in one program and repeat any failure exactly.
//
// Names follow Figure 2 of the paper: https://raft.github.io/raft.pdf
//
// Each round, the owner calls:
//   propose / step / tick    any number of times
//   take(w)                  what to do now
//     send w.now
//     save w to disk and sync
//     send w.after           these are promises, so never before the sync
//   saved()
//   then apply entries up to ready_to_apply()

enum MsgKind : uint8_t {
    VOTE_ASK = 1,
    VOTE_ANSWER = 2,
    APPEND = 3,         // also the heartbeat, when there are no entries
    APPEND_ANSWER = 4,  // also answers SNAP
    SNAP = 5,           // full state, for a server that is too far behind
    PRE_ASK = 6,        // "would you vote for me?" Changes nothing
    PRE_ANSWER = 7
};

struct Msg {
    uint8_t kind = 0;
    int from = -1;
    int to = -1;
    uint64_t term = 0;
    uint64_t index = 0;     // VOTE_ASK: last entry. APPEND: entry before the new ones.
                            // SNAP: its position. APPEND_ANSWER: last entry known equal
    uint64_t log_term = 0;  // term of the entry at `index`
    uint64_t commit = 0;    // APPEND: how far the leader has committed
    bool ok = false;        // answers
    uint64_t hint = 0;      // APPEND_ANSWER, not ok: try again from here
    std::vector<Entry> entries;
    std::string snap;       // SNAP: the state. The owner fills it in when sending
};

struct Work {
    std::vector<Msg> now;    // may be sent before saving
    std::vector<Msg> after;  // only after saving
    bool new_vote = false;   // save term and vote first
    uint64_t term = 0;
    int vote = -1;
    bool new_snap = false;   // then replace the state and the whole log with this snapshot
    Snap snap;
    std::string snap_data;
    uint64_t first = 0;      // then save these from position `first` on, replacing
    std::vector<Entry> entries;  // anything that was there
};

// One tick is meant to be 10 ms.
const int HEARTBEAT_TICKS = 5;
const int ELECTION_TICKS = 30;  // up to twice this, chosen at random

class Raft {
public:
    // Servers are numbered 0 to n-1. Server `me` runs this.
    Raft(int me, int n, uint64_t seed);
    void start(const Saved& s);

    void tick();
    void step(const Msg& m);
    // Part of a long message from this server has arrived, so it is alive.
    void hear(int from);
    // False if this server is not the leader.
    bool propose(const Request& r);

    void take(Work& w);
    void saved();

    // Entries up to here are committed and saved, so the engine may have them.
    uint64_t ready_to_apply() const { return commit < on_disk ? commit : on_disk; }
    const Entry& at(uint64_t index) const { return log[index - base.index - 1]; }

    // The owner has a snapshot on disk. Entries up to `drop` are not needed in memory.
    void have_snap(Snap s, uint64_t drop);

    bool is_leader() const { return role == LEADER; }
    // A new leader may answer clients once its first own entry is committed.
    // Before that it may not know about everything that is confirmed.
    bool is_ready() const { return role == LEADER && ready_to_apply() >= first_own; }
    int leader() const { return leader_id; }  // -1 if not known
    uint64_t term() const { return cur; }
    uint64_t last_index() const { return base.index + log.size(); }
    uint64_t term_at(uint64_t index) const { return index == base.index ? base.term : at(index).term; }
    uint64_t committed() const { return commit; }

private:
    enum Role { FOLLOWER, ASKING, CANDIDATE, LEADER };

    struct Peer {
        uint64_t next = 1;   // next entry to send
        uint64_t match = 0;  // last entry known to be saved there
        bool heard = false;  // since the last check
        int snap_wait = 0;   // ticks until a snapshot may be sent again
        int silent = 0;      // ticks since its last answer
    };

    void follow(uint64_t new_term, int who);
    void set_term(uint64_t t);
    void ask_first();
    void campaign();
    bool complete(const Msg& m) const;
    void on_pre_ask(const Msg& m);
    void on_pre_answer(const Msg& m);
    void lead();
    void on_vote_ask(const Msg& m);
    void on_append(const Msg& m);
    void on_answer(const Msg& m);
    void on_snap(const Msg& m);
    void send_to(int i, bool even_if_empty);
    void advance_commit();
    void reset_timer();
    Msg make(uint8_t kind, int to) const;
    void answer(int to, bool ok, uint64_t index, uint64_t hint);

    const int me, n;
    std::mt19937_64 rng;  // only for timers, never for the log

    // Saved to disk before anyone hears about it
    uint64_t cur = 0;  // current term
    int vote = -1;
    Snap base;              // the log in memory starts after this
    std::deque<Entry> log;  // position base.index + 1 is log[0]

    // Not saved
    Role role = FOLLOWER;
    int leader_id = -1;
    uint64_t commit = 0;
    uint64_t on_disk = 0;    // entries up to here are saved
    uint64_t first_own = 0;  // as leader: position of the empty first entry
    Snap newest;             // newest snapshot on disk, for slow servers
    int timer = 0, timeout = 0;
    int check = 0;
    std::vector<bool> votes;
    std::vector<Peer> peers;

    // Collected for take()
    bool vote_dirty = false;
    bool beat = false;  // send a heartbeat to everyone
    bool snap_new = false;
    std::string snap_data;
    std::vector<Msg> now, after;
};
