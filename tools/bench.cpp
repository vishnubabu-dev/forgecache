// In-process benchmark: sharded vs single-shard, throughput + p50/p99,
// Zipf-ish hit rate. Usage: forgecache-bench [ops_per_thread] [threads]
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "forgecache/cache.hpp"

using namespace forgecache;
using Clock = std::chrono::steady_clock;

struct Result {
    double ops_per_sec = 0;
    double p50_us = 0, p99_us = 0;
    double hit_rate = 0;
};

// Zipf-ish key stream: rank r chosen with P(r) ~ 1/(r+1)^0.9 via inverse CDF
// approximation over a precomputed cumulative table.
static std::vector<int> zipf_stream(int keyspace, std::size_t n, unsigned seed) {
    std::vector<double> cdf(keyspace);
    double sum = 0;
    for (int i = 0; i < keyspace; ++i) {
        sum += 1.0 / std::pow(i + 1.0, 0.9);
        cdf[i] = sum;
    }
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(0.0, sum);
    std::vector<int> out(n);
    for (std::size_t i = 0; i < n; ++i)
        out[i] = static_cast<int>(std::lower_bound(cdf.begin(), cdf.end(), uni(rng)) - cdf.begin());
    return out;
}

static Result run(std::size_t shards, int threads, std::size_t ops_per_thread) {
    constexpr int kKeyspace = 10000;
    constexpr std::size_t kCapacity = 5000;  // half the keyspace: eviction pressure
    Cache cache(kCapacity, shards);
    for (int i = 0; i < kKeyspace; ++i)
        cache.set("key:" + std::to_string(i), std::string(64, 'x'));

    std::vector<std::vector<int>> streams(threads);
    for (int t = 0; t < threads; ++t)
        streams[t] = zipf_stream(kKeyspace, ops_per_thread, 1234 + t);

    std::vector<std::vector<double>> latencies(threads);
    std::atomic<bool> go{false};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            latencies[t].reserve(ops_per_thread);
            std::mt19937 rng(99 + t);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (std::size_t i = 0; i < ops_per_thread; ++i) {
                std::string key = "key:" + std::to_string(streams[t][i]);
                auto t0 = Clock::now();
                if (rng() % 100 < 80) {
                    auto v = cache.get(key);
                    if (!v) cache.set(key, std::string(64, 'y'));  // read-through fill
                } else {
                    cache.set(key, std::string(64, 'z'));
                }
                auto t1 = Clock::now();
                latencies[t].push_back(
                    std::chrono::duration<double, std::micro>(t1 - t0).count());
            }
        });
    }
    auto start = Clock::now();
    go.store(true, std::memory_order_release);
    for (auto& th : pool) th.join();
    double secs = std::chrono::duration<double>(Clock::now() - start).count();

    std::vector<double> all;
    for (auto& v : latencies) all.insert(all.end(), v.begin(), v.end());
    std::sort(all.begin(), all.end());
    Result r;
    r.ops_per_sec = static_cast<double>(ops_per_thread * threads) / secs;
    r.p50_us = all[all.size() / 2];
    r.p99_us = all[static_cast<std::size_t>(all.size() * 0.99)];
    r.hit_rate = cache.stats().hit_rate;
    return r;
}

int main(int argc, char** argv) {
    std::size_t ops = argc > 1 ? static_cast<std::size_t>(std::atoll(argv[1])) : 200000;
    int threads = argc > 2 ? std::atoi(argv[2]) : 8;
    std::printf("| Config | Threads | Ops/sec | p50 (us) | p99 (us) | Hit rate |\n");
    std::printf("|---|---|---|---|---|---|\n");
    for (std::size_t shards : {std::size_t{1}, std::size_t{16}}) {
        Result r = run(shards, threads, ops);
        std::printf("| %zu shard(s) | %d | %.0f | %.2f | %.2f | %.3f |\n", shards, threads,
                    r.ops_per_sec, r.p50_us, r.p99_us, r.hit_rate);
        std::fflush(stdout);
    }
    return 0;
}
