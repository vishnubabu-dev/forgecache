#include "forgecache/cache.hpp"

#include <algorithm>
#include <functional>

namespace forgecache {

Cache::Cache(std::size_t max_entries, std::size_t shard_count)
    : max_entries_(max_entries == 0 ? 1 : max_entries),
      started_(std::chrono::steady_clock::now()) {
    if (shard_count == 0) shard_count = 1;
    shard_count = std::min(shard_count, max_entries_);
    std::size_t per = (max_entries_ + shard_count - 1) / shard_count;
    for (std::size_t i = 0; i < shard_count; ++i) {
        auto s = std::make_unique<Shard>();
        s->capacity = per;
        s->map.reserve(per * 2);
        shards_.push_back(std::move(s));
    }
}

Cache::~Cache() = default;

Cache::Shard& Cache::shard_for(const std::string& key) {
    return *shards_[std::hash<std::string>{}(key) % shards_.size()];
}
const Cache::Shard& Cache::shard_for(const std::string& key) const {
    return *shards_[std::hash<std::string>{}(key) % shards_.size()];
}

bool Cache::expired(const Node& n, std::chrono::steady_clock::time_point now) {
    return n.has_expiry && now >= n.expires_at;
}

void Cache::unlink(Shard& s, Node* n) {
    if (n->prev) n->prev->next = n->next; else s.head = n->next;
    if (n->next) n->next->prev = n->prev; else s.tail = n->prev;
    n->prev = n->next = nullptr;
}

void Cache::push_front(Shard& s, Node* n) {
    n->prev = nullptr;
    n->next = s.head;
    if (s.head) s.head->prev = n;
    s.head = n;
    if (!s.tail) s.tail = n;
}

void Cache::erase_locked(Shard& s, Node* n) {
    unlink(s, n);
    s.map.erase(n->key);
}

void Cache::set(const std::string& key, const std::string& value, std::int64_t ttl_ms) {
    Shard& s = shard_for(key);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.map.find(key);
    Node* n;
    if (it != s.map.end()) {
        n = it->second.get();
        n->value = value;
        unlink(s, n);
    } else {
        auto node = std::make_unique<Node>();
        node->key = key;
        node->value = value;
        n = node.get();
        s.map.emplace(key, std::move(node));
    }
    n->has_expiry = ttl_ms > 0;
    if (n->has_expiry) n->expires_at = now + std::chrono::milliseconds(ttl_ms);
    push_front(s, n);
    metrics_.sets.fetch_add(1, std::memory_order_relaxed);
    while (s.map.size() > s.capacity && s.tail && s.tail != n) {
        erase_locked(s, s.tail);
        metrics_.evictions.fetch_add(1, std::memory_order_relaxed);
    }
}

std::optional<std::string> Cache::get(const std::string& key) {
    Shard& s = shard_for(key);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.map.find(key);
    if (it == s.map.end()) {
        metrics_.misses.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    Node* n = it->second.get();
    if (expired(*n, now)) {
        erase_locked(s, n);
        metrics_.expirations.fetch_add(1, std::memory_order_relaxed);
        metrics_.misses.fetch_add(1, std::memory_order_relaxed);
        return std::nullopt;
    }
    unlink(s, n);
    push_front(s, n);
    metrics_.hits.fetch_add(1, std::memory_order_relaxed);
    return n->value;
}

bool Cache::del(const std::string& key) {
    Shard& s = shard_for(key);
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.map.find(key);
    if (it == s.map.end()) return false;
    erase_locked(s, it->second.get());
    metrics_.deletes.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool Cache::expire(const std::string& key, std::int64_t ttl_ms) {
    Shard& s = shard_for(key);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.map.find(key);
    if (it == s.map.end()) return false;
    Node* n = it->second.get();
    if (expired(*n, now)) {
        erase_locked(s, n);
        metrics_.expirations.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    n->has_expiry = ttl_ms > 0;
    if (n->has_expiry) n->expires_at = now + std::chrono::milliseconds(ttl_ms);
    return true;
}

std::int64_t Cache::ttl_ms(const std::string& key) {
    Shard& s = shard_for(key);
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(s.mu);
    auto it = s.map.find(key);
    if (it == s.map.end()) return -2;
    Node* n = it->second.get();
    if (expired(*n, now)) {
        erase_locked(s, n);
        metrics_.expirations.fetch_add(1, std::memory_order_relaxed);
        return -2;
    }
    if (!n->has_expiry) return -1;
    return std::chrono::duration_cast<std::chrono::milliseconds>(n->expires_at - now).count();
}

std::size_t Cache::size() const {
    std::size_t total = 0;
    for (const auto& s : shards_) {
        std::lock_guard<std::mutex> lock(s->mu);
        total += s->map.size();
    }
    return total;
}

Stats Cache::stats() const {
    Stats st;
    st.hits = metrics_.hits.load(std::memory_order_relaxed);
    st.misses = metrics_.misses.load(std::memory_order_relaxed);
    st.sets = metrics_.sets.load(std::memory_order_relaxed);
    st.deletes = metrics_.deletes.load(std::memory_order_relaxed);
    st.evictions = metrics_.evictions.load(std::memory_order_relaxed);
    st.expirations = metrics_.expirations.load(std::memory_order_relaxed);
    st.entries = size();
    st.capacity = max_entries_;
    st.shards = shards_.size();
    std::uint64_t lookups = st.hits + st.misses;
    st.hit_rate = lookups ? static_cast<double>(st.hits) / static_cast<double>(lookups) : 0.0;
    st.uptime_sec = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - started_).count());
    return st;
}

}  // namespace forgecache
