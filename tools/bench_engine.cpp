// Speed of the engine alone, in memory, on one core.
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "../engine/engine.h"
#include "../tests/random_orders.h"

using namespace std;

int main(int argc, char** argv) {
    int n = argc > 1 ? atoi(argv[1]) : 3000000;
    const int users = 100;
    if (n <= 0) {
        printf("usage: bench_engine [requests]\n");
        return 1;
    }

    Engine eng;
    vector<int64_t> shares(STOCKS, 1000000);
    for (uint32_t u = 1; u <= users; u++) eng.add_user(u, 100000000000, shares);

    // Make all requests first, so only the engine is timed.
    RandomOrders gen(1, users);
    vector<Request> reqs;
    reqs.reserve(n);
    for (int i = 0; i < n; i++) reqs.push_back(gen.next());

    vector<Event> out;
    long trades = 0;
    auto t0 = chrono::steady_clock::now();
    for (int i = 0; i < n; i++) {
        eng.apply(i + 1, reqs[i], out);
        for (const Event& e : out) trades += e.kind == FILLED && e.req != 0;
    }
    auto t1 = chrono::steady_clock::now();
    double sec = chrono::duration<double>(t1 - t0).count();
    printf("%d requests, %ld trades, %zu orders open\n", n, trades, eng.open_orders());
    printf("%.2f s, %.2f million requests/s\n", sec, n / sec / 1e6);

    t0 = chrono::steady_clock::now();
    vector<char> buf;
    eng.save(buf);
    t1 = chrono::steady_clock::now();
    printf("snapshot: %.1f MB in %.1f ms\n", buf.size() / 1e6,
           chrono::duration<double, milli>(t1 - t0).count());
}
