# Interview Defense Brief — forgecache

- **Problem:** hot-key database re-queries; forgecache serves them from RAM with LRU+TTL, WAL durability, and observable hit-rate/eviction metrics, in dependency-free C++17.
- **Sharding:** keys route by `hash(key) % 16` to shards that each own a mutex + `unordered_map` + intrusive LRU list, so unrelated keys never contend; measured 2.86× throughput vs one global lock at 8 threads, identical hit rate.
- **Per-shard capacity tradeoff:** eviction is shard-local, so hash skew can evict early while other shards are under-full; accepted because `std::hash<string>` spreads real keys and global LRU would reintroduce a global lock.
- **Intrusive LRU list:** nodes live in the hash map via `unique_ptr` and link themselves MRU→LRU, giving O(1) promote/evict with zero extra allocations per access, unlike `std::list` + iterator bookkeeping.
- **Bounded thread pool over epoll:** ops are sub-microsecond and lock-bound, not I/O-bound, so workers parallelise across shards with simple blocking connection state; the pool bound caps memory under connection floods, excess waits in the backlog.
- **WAL-first writes:** mutations append a hex-encoded record (arbitrary bytes survive) before being applied/acked, so acknowledged writes replay after crash; torn final lines are skipped because that write was never acked.
- **fsync policy:** `--fsync always` survives power loss at disk-latency cost per write; `--fsync no` is OS-buffered and faster but can lose tail writes — explicit durability/throughput knob, defaulting to safe.
- **Lazy TTL expiry:** expiry checked on access with `steady_clock` (immune to wall-clock jumps) while WAL stores epoch expiry for cross-restart correctness; no sweeper thread, at the cost of dead keys holding capacity until touched/evicted.
- **Metrics as atomics:** hits/misses/evictions/expirations are relaxed-order atomics — exact enough for observability, no lock on the hot path; `STATS` + HTTP `/metrics` expose hit rate so tuning is evidence-based.
- **What I'd do next:** TinyLFU admission to beat LRU's 0.848 Zipf hit rate, WAL compaction to bound replay time, RESP compatibility for `redis-cli`, and memory-based eviction — each benchmarked before/after like the sharding change.
