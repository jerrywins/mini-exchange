#pragma once
#include <map>
#include <memory>
#include <random>

#include "../storage/disk.h"

// A disk in memory that can lose power. `kill -9` cannot test this, because the
// operating system still writes everything a killed program had handed over.
//
// After power loss, synced data is always there. Anything else may be there, partly
// there, or full of garbage. A new or renamed file may be gone without sync_names().

class FakeDisk : public Disk {
public:
    explicit FakeDisk(uint64_t seed) : rng(seed) {}

    long ops_left = -1;  // the power fails after this many calls, -1 is never
    bool power = true;

    // Only the program died, like kill -9. The data is still there, but not yet safe.
    void restart_program() {
        power = true;
        ops_left = -1;
    }

    // Turn the power on again. Only what survived is left.
    void restart() {
        // Any name change that was not synced may be lost, even if a later one is not.
        names = safe_names;
        for (const Change& c : changes) {
            if (rng() % 2) continue;
            if (!c.old.empty()) names.erase(c.old);
            if (c.file) names[c.name] = c.file;
        }
        for (auto& x : names) lose(*x.second);
        safe_names = names;
        changes.clear();
        power = true;
        ops_left = -1;
    }

    bool list(std::vector<std::string>& out) override {
        out.clear();
        for (auto& x : names) out.push_back(x.first);
        return use();
    }
    bool read(const std::string& name, std::string& data) override {
        if (!use() || !names.count(name)) return false;
        data = names[name]->now;
        return true;
    }
    bool append(const std::string& name, const std::string& data) override {
        bool ok = use();
        if (!ok && !dying) return false;
        if (!names.count(name)) set_name(name, std::make_shared<File>());
        names[name]->now += data;  // if the power fails now, part of it may survive
        return ok;
    }
    bool sync(const std::string& name) override {
        if (!use() || !names.count(name)) return false;
        names[name]->safe = names[name]->now;
        return true;
    }
    bool cut(const std::string& name, size_t size) override {
        if (!use()) return false;
        names[name]->now.resize(size);
        return true;
    }
    bool write_file(const std::string& name, const std::string& head, const std::vector<char>& body) override {
        bool ok = use();
        if (!ok && !dying) return false;
        std::shared_ptr<File> f = std::make_shared<File>();
        f->now = head + std::string(body.begin(), body.end());
        if (ok) f->safe = f->now;
        set_name(name, f);
        return ok;
    }
    bool rename(const std::string& from, const std::string& to) override {
        if (!use()) return false;
        std::shared_ptr<File> f = names[from];
        names.erase(from);
        names[to] = f;
        changes.push_back({to, f, from});  // one change: never half done
        return true;
    }
    bool remove(const std::string& name) override {
        if (!use()) return false;
        names.erase(name);
        changes.push_back({"", nullptr, name});
        return true;
    }
    bool sync_names() override {
        if (!use()) return false;
        safe_names = names;
        changes.clear();
        return true;
    }

    std::string& raw(const std::string& name) { return names[name]->now; }  // to damage a file

    // Puts a file there, as if deleting it had never reached the disk.
    void bring_back(const std::string& name, const std::string& data) {
        write_file(name, data, std::vector<char>());
        sync_names();
    }

private:
    struct File {
        std::string now, safe;
    };
    typedef std::shared_ptr<File> Ptr;

    bool use() {
        dying = false;
        if (!power) return false;
        if (ops_left < 0) return true;
        if (ops_left-- > 0) return true;
        power = false;
        dying = true;  // the power fails during this call
        return false;
    }

    void set_name(const std::string& name, Ptr f) {
        names[name] = f;
        changes.push_back({name, f, ""});
    }

    void lose(File& f) {
        if (f.now.compare(0, f.safe.size(), f.safe) != 0) {  // it was cut
            if (rng() % 2) f.now = f.safe;
        } else {
            size_t extra = f.now.size() - f.safe.size();
            f.now.resize(f.safe.size() + rng() % (extra + 1));
            // Blocks of 512 bytes are written in any order. Some never were.
            for (size_t i = f.safe.size(); i < f.now.size(); i++) {
                if (i == f.safe.size() || i % 512 == 0) hole = rng() % 3 == 0;
                if (hole) f.now[i] = 0;
            }
        }
        f.safe = f.now;
    }

    std::mt19937_64 rng;
    std::map<std::string, Ptr> names, safe_names;
    struct Change {
        std::string name;  // appears
        Ptr file;
        std::string old;   // disappears
    };
    std::vector<Change> changes;  // not safe yet
    bool dying = false, hole = false;
};
