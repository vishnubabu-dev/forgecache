#pragma once
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace forgecache {

struct Metrics {
    std::atomic<std::uint64_t> hits{0};
    std::atomic<std::uint64_t> misses{0};
    std::atomic<std::uint64_t> sets{0};
    std::atomic<std::uint64_t> deletes{0};
    std::atomic<std::uint64_t> evictions{0};
    std::atomic<std::uint64_t> expirations{0};
};

struct Stats {
    std::uint64_t hits = 0, misses = 0, sets = 0, deletes = 0;
    std::uint64_t evictions = 0, expirations = 0;
    std::size_t entries = 0, capacity = 0, shards = 0;
    double hit_rate = 0.0;
    std::uint64_t uptime_sec = 0;
};

// Thread-safe sharded LRU cache with per-key TTL.
// Each shard owns: mutex + unordered_map + intrusive doubly-linked LRU list
// (head = most-recently-used, tail = eviction victim). Sharding means
// unrelated keys never contend on the same lock; the tradeoff is that
// capacity is enforced per-shard, so a skewed hash can evict early while
// other shards sit under-full.
class Cache {
public:
    Cache(std::size_t max_entries, std::size_t shard_count);
    ~Cache();
    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;

    // ttl_ms <= 0 means no expiry.
    void set(const std::string& key, const std::string& value, std::int64_t ttl_ms = 0);
    std::optional<std::string> get(const std::string& key);
    bool del(const std::string& key);
    // Returns false if key absent/expired. ttl_ms <= 0 removes expiry.
    bool expire(const std::string& key, std::int64_t ttl_ms);
    // -2 absent, -1 no expiry, else remaining ms.
    std::int64_t ttl_ms(const std::string& key);
    Stats stats() const;
    std::size_t size() const;

private:
    struct Node {
        std::string key;
        std::string value;
        std::chrono::steady_clock::time_point expires_at{};
        bool has_expiry = false;
        Node* prev = nullptr;  // towards MRU
        Node* next = nullptr;  // towards LRU
    };
    struct Shard {
        mutable std::mutex mu;
        std::unordered_map<std::string, std::unique_ptr<Node>> map;
        Node* head = nullptr;  // MRU
        Node* tail = nullptr;  // LRU
        std::size_t capacity = 0;
    };

    Shard& shard_for(const std::string& key);
    const Shard& shard_for(const std::string& key) const;
    static bool expired(const Node& n, std::chrono::steady_clock::time_point now);
    static void unlink(Shard& s, Node* n);
    static void push_front(Shard& s, Node* n);
    void erase_locked(Shard& s, Node* n);

    std::vector<std::unique_ptr<Shard>> shards_;
    std::size_t max_entries_;
    Metrics metrics_;
    std::chrono::steady_clock::time_point started_;
};

}  // namespace forgecache
