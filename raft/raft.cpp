#include "raft.h"

#include <algorithm>

using namespace std;

static const size_t MAX_ENTRIES = 2000;   // in one message
static const uint64_t MAX_AHEAD = 20000;  // sent to one server but not answered yet
static const int SNAP_TICKS = 50;         // before the same snapshot is sent again

Raft::Raft(int my_id, int count, uint64_t seed) : me(my_id), n(count), rng(seed) {
    votes.resize((size_t)n);
    peers.resize((size_t)n);
}

void Raft::start(const Saved& s) {
    cur = s.term;
    vote = s.vote;
    base = newest = s.snap;
    log.assign(s.entries.begin(), s.entries.end());
    commit = base.index;  // the leader will tell us about the rest
    on_disk = last_index();
    reset_timer();
    if (n == 1) campaign();  // nobody else to wait for
}

void Raft::reset_timer() {
    timer = 0;
    timeout = ELECTION_TICKS + (int)(rng() % ELECTION_TICKS);
}

void Raft::set_term(uint64_t t) {
    cur = t;
    vote = -1;
    vote_dirty = true;
}

void Raft::follow(uint64_t new_term, int who) {
    if (new_term > cur) set_term(new_term);
    if (role == LEADER) reset_timer();
    role = FOLLOWER;
    leader_id = who;
}

Msg Raft::make(uint8_t kind, int to) const {
    Msg m;
    m.kind = kind;
    m.from = me;
    m.to = to;
    m.term = cur;
    return m;
}

// ---- timers ----

void Raft::tick() {
    if (role != LEADER) {
        if (++timer >= timeout) ask_first();
        return;
    }
    if (++timer >= HEARTBEAT_TICKS) {
        timer = 0;
        beat = true;
    }
    for (Peer& p : peers) {
        p.snap_wait = max(0, p.snap_wait - 1);
        // Gone. If a snapshot was on its way, it is lost. Send one as soon as it is back.
        if (++p.silent > ELECTION_TICKS) p.snap_wait = 0;
    }

    // A leader that is cut off from most servers cannot commit anything. It steps down,
    // so its clients look for the new leader instead of waiting for ever.
    if (++check >= 2 * ELECTION_TICKS) {
        check = 0;
        int heard = 1;
        for (int i = 0; i < n; i++) {
            if (i != me && peers[i].heard) heard++;
            peers[i].heard = false;
        }
        if (heard * 2 <= n) follow(cur, -1);
    }
}

void Raft::hear(int from) {
    if (role == FOLLOWER && from == leader_id) timer = 0;
}

// Before a real election, ask if it could be won. Terms and votes stay as they are.
// Without this, a server that was cut off would come back with a high term and force the
// healthy leader out.
void Raft::ask_first() {
    role = ASKING;
    leader_id = -1;
    reset_timer();
    fill(votes.begin(), votes.end(), false);
    votes[me] = true;
    for (int i = 0; i < n; i++) {
        if (i == me) continue;
        Msg m = make(PRE_ASK, i);
        m.term = cur + 1;  // the term it would have
        m.index = last_index();
        m.log_term = term_at(last_index());
        after.push_back(m);
    }
}

void Raft::campaign() {
    role = CANDIDATE;
    leader_id = -1;
    set_term(cur + 1);
    vote = me;
    reset_timer();
    fill(votes.begin(), votes.end(), false);
    votes[me] = true;
    if (n == 1) return lead();
    for (int i = 0; i < n; i++) {
        if (i == me) continue;
        Msg m = make(VOTE_ASK, i);
        m.index = last_index();
        m.log_term = term_at(last_index());
        after.push_back(m);  // our own vote must be saved first
    }
}

void Raft::lead() {
    role = LEADER;
    leader_id = me;
    timer = check = 0;
    for (Peer& p : peers) {
        p = Peer();
        p.next = last_index() + 1;
        p.heard = true;
        p.silent = ELECTION_TICKS + 1;  // no snapshot until it answers, or it may get lost
    }
    // Entries from older terms are only committed together with one from this term
    // (section 5.4.2). The empty entry makes that happen at once.
    propose(Request());
    first_own = last_index();
    beat = true;
}

bool Raft::propose(const Request& r) {
    if (role != LEADER) return false;
    Entry e;
    e.term = cur;
    e.r = r;
    log.push_back(e);
    return true;
}

// ---- messages ----

void Raft::step(const Msg& m) {
    if (m.kind == PRE_ASK) return on_pre_ask(m);
    if (m.kind == PRE_ANSWER) return on_pre_answer(m);
    if (m.term > cur) follow(m.term, -1);
    if (m.term < cur) {
        // From the past. Tell the sender the new term, so it steps down.
        if (m.kind == VOTE_ASK) after.push_back(make(VOTE_ANSWER, m.from));
        if (m.kind == APPEND || m.kind == SNAP) answer(m.from, false, 0, 0);
        return;
    }
    if (m.kind == VOTE_ASK) {
        on_vote_ask(m);
    } else if (m.kind == VOTE_ANSWER) {
        if (role != CANDIDATE || !m.ok) return;
        votes[m.from] = true;
        int yes = (int)count(votes.begin(), votes.end(), true);
        if (yes * 2 > n) lead();
    } else if (m.kind == APPEND) {
        on_append(m);
    } else if (m.kind == APPEND_ANSWER) {
        if (role == LEADER) on_answer(m);
    } else if (m.kind == SNAP) {
        on_snap(m);
    }
}

// Never vote for a server that misses entries this one has. Every committed entry is on
// most servers, so a winner must have all of them.
bool Raft::complete(const Msg& m) const {
    uint64_t my_term = term_at(last_index());
    return m.log_term > my_term || (m.log_term == my_term && m.index >= last_index());
}

void Raft::on_pre_ask(const Msg& m) {
    // Not while there is a leader that works.
    bool quiet = role != LEADER && (leader_id == -1 || timer >= ELECTION_TICKS);
    Msg a = make(PRE_ANSWER, m.from);
    a.ok = quiet && complete(m) && m.term > cur;
    if (a.ok) a.term = m.term;
    after.push_back(a);
}

void Raft::on_pre_answer(const Msg& m) {
    if (!m.ok) {
        if (m.term > cur) follow(m.term, -1);  // this server missed some terms
        return;
    }
    if (role != ASKING || m.term != cur + 1) return;
    votes[m.from] = true;
    if (count(votes.begin(), votes.end(), true) * 2 > n) campaign();
}

void Raft::on_vote_ask(const Msg& m) {
    Msg a = make(VOTE_ANSWER, m.from);
    a.ok = complete(m) && (vote == -1 || vote == m.from);
    if (a.ok) {
        if (vote == -1) vote_dirty = true;
        vote = m.from;
        reset_timer();
    }
    after.push_back(a);
}

void Raft::answer(int to, bool ok, uint64_t index, uint64_t hint) {
    Msg a = make(APPEND_ANSWER, to);
    a.ok = ok;
    a.index = index;
    a.hint = hint;
    after.push_back(a);
}

void Raft::on_append(const Msg& m) {
    follow(m.term, m.from);
    reset_timer();

    if (m.index > last_index()) return answer(m.from, false, 0, last_index() + 1);
    if (m.index > base.index && term_at(m.index) != m.log_term) {
        // Different history here. Skip this whole term at once.
        uint64_t bad = term_at(m.index), i = m.index;
        while (i > commit + 1 && i > base.index + 1 && term_at(i - 1) == bad) i--;
        return answer(m.from, false, 0, i);
    }

    uint64_t i = m.index;
    for (const Entry& e : m.entries) {
        i++;
        if (i <= base.index) continue;  // in the snapshot already
        if (i <= last_index()) {
            if (term_at(i) == e.term) continue;  // have it
            // Conflict: ours was never committed. Drop it and everything after it.
            log.resize(i - base.index - 1);
            on_disk = min(on_disk, i - 1);
        }
        log.push_back(e);
    }
    // Only entries checked by this message are known to be the leader's.
    commit = max(commit, min(m.commit, i));
    answer(m.from, true, i, 0);
}

void Raft::on_snap(const Msg& m) {
    follow(m.term, m.from);
    reset_timer();
    if (m.index <= commit) return answer(m.from, true, commit, 0);
    if (m.index <= last_index() && term_at(m.index) == m.log_term) {
        commit = m.index;  // have all of it in the log
        return answer(m.from, true, m.index, 0);
    }
    log.clear();
    base.index = m.index;
    base.term = m.log_term;
    newest = base;
    commit = on_disk = m.index;
    snap_new = true;
    snap_data = m.snap;
    answer(m.from, true, m.index, 0);
}

void Raft::on_answer(const Msg& m) {
    Peer& p = peers[m.from];
    p.heard = true;
    p.silent = 0;
    if (!m.ok) {
        p.next = max(p.match + 1, min(p.next, m.hint));
        send_to(m.from, false);
        return;
    }
    if (m.index > p.match) {
        p.match = m.index;
        p.snap_wait = 0;
        advance_commit();
    }
    p.next = max(p.next, p.match + 1);
}

void Raft::advance_commit() {
    vector<uint64_t> have;
    for (int i = 0; i < n; i++) have.push_back(i == me ? on_disk : peers[i].match);
    sort(have.begin(), have.end());
    uint64_t most = have[(size_t)(n - 1) / 2];  // more than half have this many
    if (most > commit && term_at(most) == cur) commit = most;
}

// ---- what to do ----

void Raft::send_to(int i, bool even_if_empty) {
    Peer& p = peers[i];
    if (p.next <= base.index) {
        // The entries it needs are gone from memory.
        if (p.snap_wait == 0 && p.silent <= ELECTION_TICKS) {
            Msg s = make(SNAP, i);
            s.index = newest.index;
            s.log_term = newest.term;
            now.push_back(s);
            p.snap_wait = SNAP_TICKS;
        }
        if (!even_if_empty) return;
        Msg h = make(APPEND, i);  // still a heartbeat, or it would start an election
        h.index = base.index;
        h.log_term = base.term;
        h.commit = commit;
        now.push_back(h);
        return;
    }

    bool sent = false;
    while (p.next <= last_index() && p.next <= p.match + MAX_AHEAD) {
        Msg m = make(APPEND, i);
        m.index = p.next - 1;
        m.log_term = term_at(m.index);
        m.commit = commit;
        uint64_t end = min(last_index(), m.index + MAX_ENTRIES);
        for (uint64_t k = p.next; k <= end; k++) m.entries.push_back(at(k));
        p.next = end + 1;  // hope it arrives. If not, the answer to the next one says so
        now.push_back(m);
        sent = true;
    }
    if (sent || !even_if_empty) return;
    Msg m = make(APPEND, i);
    m.index = p.next - 1;
    m.log_term = term_at(m.index);
    m.commit = commit;
    now.push_back(m);
}

void Raft::take(Work& w) {
    if (role == LEADER) {
        for (int i = 0; i < n; i++) {
            if (i != me) send_to(i, beat);
        }
    }
    beat = false;

    w = Work();
    w.now.swap(now);
    w.after.swap(after);
    w.new_vote = vote_dirty;
    w.term = cur;
    w.vote = vote;
    vote_dirty = false;
    w.new_snap = snap_new;
    w.snap = base;
    w.snap_data.swap(snap_data);
    snap_new = false;
    w.first = on_disk + 1;
    for (uint64_t i = w.first; i <= last_index(); i++) w.entries.push_back(at(i));
}

void Raft::saved() {
    on_disk = last_index();
    if (role == LEADER) advance_commit();
}

void Raft::have_snap(Snap s, uint64_t drop) {
    newest = s;
    drop = min(drop, s.index);
    if (drop <= base.index) return;
    Snap b;
    b.index = drop;
    b.term = term_at(drop);
    log.erase(log.begin(), log.begin() + (long)(drop - base.index));
    base = b;
}
