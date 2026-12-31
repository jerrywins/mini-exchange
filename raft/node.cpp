#include "node.h"

#include <algorithm>

using namespace std;

bool Node::open(Engine& e, string& msg) {
    eng = &e;
    Saved s;
    if (!store.open(e, s, msg)) return false;
    raft.start(s);
    return true;
}

void Node::begin(vector<Msg>& out) {
    raft.take(work);
    out.swap(work.now);
    for (size_t i = 0; i < out.size();) {
        Snap s;
        if (out[i].kind != SNAP) {
            i++;
        } else if (store.read_newest(s, out[i].snap)) {
            out[i].index = s.index;
            out[i].log_term = s.term;
            i++;
        } else {
            out.erase(out.begin() + (long)i);  // it will be asked for again
        }
    }
}

bool Node::save(vector<Msg>& out) {
    out.clear();
    if (work.new_vote && !store.save_vote(work.term, work.vote)) return false;
    if (work.new_snap) {
        vector<char> state(work.snap_data.begin(), work.snap_data.end());
        if (!eng->load(state) || eng->last_index() != work.snap.index) return false;
        if (!store.install(work.snap, state)) return false;
    }
    if (!work.entries.empty()) {
        if (!store.append(work.first, work.entries)) return false;
        writes++;
    }
    raft.saved();
    out.swap(work.after);
    return true;
}

bool Node::next(Applied& a) {
    uint64_t i = eng->last_index() + 1;
    if (i > raft.ready_to_apply()) return false;
    a.index = i;
    a.entry = raft.at(i);
    eng->apply(i, a.entry.r, a.events);
    return true;
}

bool Node::finish() {
    uint64_t done = eng->last_index();
    if (!store.after_apply(*eng, raft.term_at(done))) return false;
    raft.have_snap(store.newest(), done > keep ? done - keep : 0);
    return true;
}

bool Node::settle() {
    vector<Msg> none;
    Applied a;
    begin(none);
    if (!save(none)) return false;
    while (next(a)) {
    }
    return finish();
}
