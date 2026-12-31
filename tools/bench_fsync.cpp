// How long does this disk take to really save data?
// Run it in a folder on the disk you want to test: ./bench_fsync [folder]
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using namespace std;

// Wait until the data is really on the disk.
static bool sync_file(int fd) {
#ifdef __APPLE__
    return fcntl(fd, F_FULLFSYNC) == 0;  // on a Mac, plain fsync does not wait for the disk
#else
    return fdatasync(fd) == 0;
#endif
}

int main(int argc, char** argv) {
    string path = string(argc > 1 ? argv[1] : ".") + "/fsync_test.tmp";
    const int rounds = 1000;
    vector<char> block(4096, 'x');

    int fd = open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
        perror(path.c_str());
        return 1;
    }

    // Fill the file first, like a real log would, so its size does not change later.
    bool ok = true;
    for (int i = 0; i < rounds && ok; i++) ok = write(fd, block.data(), block.size()) == 4096;
    ok = ok && sync_file(fd);

    vector<double> ms;
    for (int i = 0; i < rounds && ok; i++) {
        auto t0 = chrono::steady_clock::now();
        ok = pwrite(fd, block.data(), block.size(), (off_t)i * 4096) == 4096 && sync_file(fd);
        auto t1 = chrono::steady_clock::now();
        ms.push_back(chrono::duration<double, milli>(t1 - t0).count());
    }
    if (!ok) perror("disk test failed");
    close(fd);
    unlink(path.c_str());
    if (!ok) return 1;

    sort(ms.begin(), ms.end());
    printf("4 KB write + sync to disk, %d times\n", rounds);
    printf("p50 %.3f ms, p99 %.3f ms, max %.3f ms\n", ms[rounds / 2], ms[rounds * 99 / 100], ms.back());
}
