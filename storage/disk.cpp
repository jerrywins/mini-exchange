#include "disk.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace std;

// Wait until the data is really on the disk.
static bool sync_fd(int fd) {
#ifdef __APPLE__
    return fcntl(fd, F_FULLFSYNC) == 0;  // on a Mac, plain fsync does not wait for the disk
#else
    return fdatasync(fd) == 0;
#endif
}

static bool sync_folder(const string& path) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    bool ok = false;
#ifdef __APPLE__
    ok = fcntl(fd, F_FULLFSYNC) == 0;
#endif
    ok = ok || fsync(fd) == 0;
    close(fd);
    return ok;
}

static bool write_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t k = write(fd, p, n);
        if (k < 0 && errno == EINTR) continue;
        if (k <= 0) return false;
        p += k;
        n -= (size_t)k;
    }
    return true;
}

RealDisk::~RealDisk() {
    if (fd >= 0) close(fd);
    if (lock_fd >= 0) close(lock_fd);
}

bool RealDisk::open(const string& folder, string& msg) {
    dir = folder;
    if (mkdir(dir.c_str(), 0700) == 0) {
        string parent = filesystem::absolute(dir).lexically_normal().parent_path().string();
        if (dir.back() == '/') parent = filesystem::path(parent).parent_path().string();
        if (!sync_folder(parent)) {
            msg = "cannot sync " + parent;
            return false;
        }
    } else if (errno != EEXIST) {
        msg = "cannot make folder " + dir + ": " + strerror(errno);
        return false;
    }
    lock_fd = ::open((dir + "/lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (lock_fd < 0) {
        msg = "cannot use folder " + dir + ": " + strerror(errno);
        return false;
    }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
        msg = dir + " is already used by another server";
        return false;
    }
    return true;
}

bool RealDisk::list(vector<string>& names) {
    names.clear();
    error_code err;
    for (const auto& x : filesystem::directory_iterator(dir, err)) {
        string s = x.path().filename().string();
        if (s != "lock") names.push_back(s);
    }
    return !err;
}

bool RealDisk::read(const string& name, string& data) {
    ifstream in(dir + "/" + name, ios::binary);
    if (!in) return false;
    data.assign(istreambuf_iterator<char>(in), istreambuf_iterator<char>());
    return !in.bad();
}

bool RealDisk::use(const string& name) {
    if (fd >= 0 && open_name == name) return true;
    if (fd >= 0) close(fd);
    fd = ::open((dir + "/" + name).c_str(), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    open_name = name;
    return fd >= 0;
}

bool RealDisk::append(const string& name, const string& data) {
    return use(name) && write_all(fd, data.data(), data.size());
}

bool RealDisk::sync(const string& name) { return use(name) && sync_fd(fd); }

bool RealDisk::cut(const string& name, size_t size) { return use(name) && ftruncate(fd, (off_t)size) == 0; }

bool RealDisk::write_file(const string& name, const string& head, const vector<char>& body) {
    int f = ::open((dir + "/" + name).c_str(), O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0600);
    if (f < 0) return false;
    bool ok = write_all(f, head.data(), head.size()) && write_all(f, body.data(), body.size()) && sync_fd(f);
    return close(f) == 0 && ok;
}

bool RealDisk::rename(const string& from, const string& to) {
    return ::rename((dir + "/" + from).c_str(), (dir + "/" + to).c_str()) == 0;
}

bool RealDisk::remove(const string& name) { return unlink((dir + "/" + name).c_str()) == 0; }

bool RealDisk::sync_names() { return sync_folder(dir); }
