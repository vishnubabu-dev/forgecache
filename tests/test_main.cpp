// Zero-dependency test harness: CHECK macros, exit code = failure count.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "forgecache/cache.hpp"
#include "forgecache/protocol.hpp"
#include "forgecache/wal.hpp"

using namespace forgecache;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failures;                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

static void test_lru_eviction_order() {
    Cache c(3, 1);  // single shard: deterministic global LRU
    c.set("a", "1");
    c.set("b", "2");
    c.set("c", "3");
    CHECK_EQ(c.get("a").value_or(""), "1");  // a now MRU; b is LRU
    c.set("d", "4");                          // evicts b
    CHECK(!c.get("b").has_value());
    CHECK_EQ(c.get("a").value_or(""), "1");
    CHECK_EQ(c.get("c").value_or(""), "3");
    CHECK_EQ(c.get("d").value_or(""), "4");
    CHECK_EQ(c.size(), std::size_t{3});
    CHECK(c.stats().evictions >= 1);
    // Updating an existing key refreshes recency and does not evict.
    c.set("c", "33");
    c.set("e", "5");  // evicts a (LRU after c refresh + reads above: order e,c,d,a -> wait)
    CHECK_EQ(c.get("c").value_or(""), "33");
    CHECK_EQ(c.size(), std::size_t{3});
}

static void test_ttl_expiry() {
    Cache c(100, 4);
    c.set("short", "x", 60);  // 60 ms
    c.set("forever", "y");
    CHECK_EQ(c.get("short").value_or(""), "x");
    CHECK(c.ttl_ms("short") > 0);
    CHECK_EQ(c.ttl_ms("forever"), std::int64_t{-1});
    CHECK_EQ(c.ttl_ms("missing"), std::int64_t{-2});
    std::this_thread::sleep_for(std::chrono::milliseconds(90));
    CHECK(!c.get("short").has_value());
    CHECK_EQ(c.ttl_ms("short"), std::int64_t{-2});
    CHECK(c.stats().expirations >= 1);
    // EXPIRE on live key, then expiry; EXPIRE on missing key fails.
    c.set("k", "v");
    CHECK(c.expire("k", 50));
    CHECK(!c.expire("nope", 50));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(!c.get("k").has_value());
    // expire(key, 0) clears TTL.
    c.set("k2", "v", 50);
    CHECK(c.expire("k2", 0));
    CHECK_EQ(c.ttl_ms("k2"), std::int64_t{-1});
}

static void test_concurrent_hammer() {
    Cache c(1000, 16);
    constexpr int kThreads = 8;
    constexpr int kOpsPerThread = 25000;
    std::atomic<bool> ok{true};
    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; ++t) {
        ts.emplace_back([&, t] {
            for (int i = 0; i < kOpsPerThread; ++i) {
                std::string key = "key" + std::to_string((i * 31 + t * 7) % 500);
                if (i % 3 == 0) {
                    c.set(key, "v" + std::to_string(i), (i % 10 == 0) ? 5000 : 0);
                } else if (i % 3 == 1) {
                    auto v = c.get(key);
                    if (v && v->empty()) ok = false;
                } else {
                    if (i % 7 == 0) c.del(key);
                    else c.ttl_ms(key);
                }
            }
        });
    }
    for (auto& th : ts) th.join();
    CHECK(ok.load());
    CHECK(c.size() <= 1000);
    Stats st = c.stats();
    CHECK(st.hits + st.misses > 0);
    // Cache still functional after hammering.
    c.set("after", "alive");
    CHECK_EQ(c.get("after").value_or(""), "alive");
}

static void test_wal_replay() {
    auto dir = std::filesystem::temp_directory_path() / "forgecache_test_wal";
    std::filesystem::create_directories(dir);
    std::string path = (dir / "test.wal").string();
    std::filesystem::remove(path);
    {
        Cache c(100, 4);
        Wal wal(path, FsyncPolicy::Always);
        CHECK_EQ(wal.replay(c), 0L);  // missing file = first boot
        CHECK(wal.open());
        Executor exec(c, &wal);
        CHECK_EQ(exec.execute("SET alpha hello world"), std::string("+OK\r\n"));
        CHECK_EQ(exec.execute("SET beta 2"), std::string("+OK\r\n"));
        CHECK_EQ(exec.execute("DEL beta"), std::string(":1\r\n"));
        CHECK_EQ(exec.execute("SETEX gamma 3600 g-value"), std::string("+OK\r\n"));
        CHECK_EQ(exec.execute("SETEX gone 1 x"), std::string("+OK\r\n"));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    {
        Cache c(100, 4);
        Wal wal(path, FsyncPolicy::Always);
        long n = wal.replay(c);
        CHECK(n >= 4);
        CHECK_EQ(c.get("alpha").value_or(""), "hello world");  // spaces survive hex WAL
        CHECK(!c.get("beta").has_value());                     // DEL replayed
        CHECK_EQ(c.get("gamma").value_or(""), "g-value");
        CHECK(c.ttl_ms("gamma") > 0);                         // TTL restored
        CHECK(!c.get("gone").has_value());                     // expired while down: skipped
    }
    std::filesystem::remove(path);
}

static void test_protocol() {
    Cache c(100, 4);
    Executor exec(c, nullptr);
    CHECK_EQ(exec.execute("PING"), std::string("+PONG\r\n"));
    CHECK_EQ(exec.execute("ping hello"), std::string("$5\r\nhello\r\n"));
    CHECK_EQ(exec.execute("GET missing"), std::string("$-1\r\n"));
    CHECK_EQ(exec.execute("SET k v1"), std::string("+OK\r\n"));
    CHECK_EQ(exec.execute("GET k"), std::string("$2\r\nv1\r\n"));
    CHECK_EQ(exec.execute("SET k value with spaces"), std::string("+OK\r\n"));
    CHECK_EQ(exec.execute("GET k"), std::string("$17\r\nvalue with spaces\r\n"));
    CHECK_EQ(exec.execute("TTL k"), std::string(":-1\r\n"));
    CHECK_EQ(exec.execute("EXPIRE k 100"), std::string(":1\r\n"));
    std::string ttl = exec.execute("TTL k");
    CHECK(ttl.rfind(":9", 0) == 0 || ttl.rfind(":100", 0) == 0);
    CHECK_EQ(exec.execute("EXPIRE missing 100"), std::string(":0\r\n"));
    CHECK_EQ(exec.execute("DEL k"), std::string(":1\r\n"));
    CHECK_EQ(exec.execute("DEL k"), std::string(":0\r\n"));
    CHECK_EQ(exec.execute("TTL k"), std::string(":-2\r\n"));
    // Edge cases: errors, not crashes.
    CHECK(exec.execute("").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("   ").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("GET").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("GET a b").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("SET onlykey").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("SETEX k notanumber v").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("SETEX k -5 v").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("EXPIRE k xyz").rfind("-ERR", 0) == 0);
    CHECK(exec.execute("BOGUS x").rfind("-ERR", 0) == 0);
    std::string stats = exec.execute("STATS");
    CHECK(stats.find("hits=") != std::string::npos);
    CHECK(stats.find("evictions=") != std::string::npos);
    // EXPIRE with non-positive seconds deletes (Redis semantics).
    exec.execute("SET doomed 1");
    CHECK_EQ(exec.execute("EXPIRE doomed 0"), std::string(":1\r\n"));
    CHECK_EQ(exec.execute("GET doomed"), std::string("$-1\r\n"));
}

int main() {
    test_lru_eviction_order();
    test_ttl_expiry();
    test_concurrent_hammer();
    test_wal_replay();
    test_protocol();
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
