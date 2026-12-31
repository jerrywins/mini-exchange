#pragma once
#include <string>
#include <vector>

// The few file operations the exchange needs, all inside one folder.
// The real one is below. Tests use a fake one that can lose power (tests/fake_disk.h).
//
// Every call returns false if it failed. After a failure, stop using the disk:
// trying again can hide lost data.

class Disk {
public:
    virtual ~Disk() {}
    virtual bool list(std::vector<std::string>& names) = 0;
    virtual bool read(const std::string& name, std::string& data) = 0;
    // Makes the file if it is not there. Not safe on disk until sync().
    virtual bool append(const std::string& name, const std::string& data) = 0;
    virtual bool sync(const std::string& name) = 0;
    virtual bool cut(const std::string& name, size_t size) = 0;  // drop everything after size
    // Writes a whole new file and syncs it.
    virtual bool write_file(const std::string& name, const std::string& head, const std::vector<char>& body) = 0;
    virtual bool rename(const std::string& from, const std::string& to) = 0;
    virtual bool remove(const std::string& name) = 0;
    // New, renamed and removed names are only safe after this.
    virtual bool sync_names() = 0;
};

// Saves nothing. For a server without a data folder.
class NoDisk : public Disk {
public:
    bool list(std::vector<std::string>& names) override { names.clear(); return true; }
    bool read(const std::string&, std::string&) override { return false; }
    bool append(const std::string&, const std::string&) override { return true; }
    bool sync(const std::string&) override { return true; }
    bool cut(const std::string&, size_t) override { return true; }
    bool write_file(const std::string&, const std::string&, const std::vector<char>&) override { return true; }
    bool rename(const std::string&, const std::string&) override { return true; }
    bool remove(const std::string&) override { return true; }
    bool sync_names() override { return true; }
};

class RealDisk : public Disk {
public:
    ~RealDisk() override;
    // Makes the folder if needed. Only one program at a time can have it open.
    bool open(const std::string& folder, std::string& msg);

    bool list(std::vector<std::string>& names) override;
    bool read(const std::string& name, std::string& data) override;
    bool append(const std::string& name, const std::string& data) override;
    bool sync(const std::string& name) override;
    bool cut(const std::string& name, size_t size) override;
    bool write_file(const std::string& name, const std::string& head, const std::vector<char>& body) override;
    bool rename(const std::string& from, const std::string& to) override;
    bool remove(const std::string& name) override;
    bool sync_names() override;

private:
    bool use(const std::string& name);  // opens the file that append and sync work on

    std::string dir;
    int lock_fd = -1;
    int fd = -1;
    std::string open_name;
};
