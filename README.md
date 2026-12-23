# forgecache

A thread-safe, sharded in-memory cache server in C++17 — LRU eviction, per-key TTL, write-ahead-log durability, and a Redis-flavoured TCP line protocol. Zero external dependencies: standard library + POSIX sockets only.

**Benchmark report:** https://vishnubabu-dev.github.io/forgecache/

**Problem:** applications re-query the database for hot data on every request. forgecache sits in front of that path and serves hot keys from RAM in sub-microsecond time, survives restarts via WAL replay, and exposes hit-rate/eviction metrics so cache behaviour is observable instead of guessed.

## Architecture

```mermaid
flowchart LR
    C1[TCP clients] -->|line protocol| TP[Bounded thread pool<br/>8 workers]
    HC[Health check] -->|HTTP /health /metrics| HTTP[HTTP responder<br/>PORT env]
    TP --> EX[Executor<br/>parse + WAL-first writes]
    EX --> S0[Shard 0<br/>mutex + hash map + LRU list]
    EX --> S1[Shard 1]
    EX --> SN[Shard 15]
    EX -->|append before ack| WAL[(WAL file<br/>hex records, fsync policy)]
    WAL -->|replay on boot| EX
    HTTP --> M[Atomic metrics<br/>hits/misses/evictions]
```

Key routed to a shard by `hash(key) % 16`. Each shard owns its mutex, `unordered_map`, and intrusive doubly-linked LRU list (head = MRU, tail = eviction victim), so unrelated keys never contend.

## Protocol

One command per line, Redis-style replies (`+OK`, `$len` bulk, `:int`, `-ERR`):

| Command | Reply | Notes |
|---|---|---|
| `PING [msg]` | `+PONG` / bulk msg | |
| `GET key` | bulk value / `$-1` | miss or expired |
| `SET key value...` | `+OK` | value may contain spaces |
| `SETEX key seconds value...` | `+OK` | atomic set + TTL |
| `DEL key` | `:1` / `:0` | |
| `EXPIRE key seconds` | `:1` / `:0` | `seconds <= 0` deletes (Redis semantics) |
| `TTL key` | `:seconds` / `:-1` no expiry / `:-2` absent | |
| `STATS` | bulk `key=value` lines | hits, misses, hit_rate, evictions, expirations, entries, uptime |

HTTP (when `PORT`/`--http-port` set): `GET /health` → `{"status":"ok"}`, `GET /metrics` → same stats as `STATS`.

## Build & run

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cd build && ctest --output-on-failure   # 65 checks
./build/forgecache --port 6380 --max-entries 100000 --shards 16 --wal forgecache.wal --fsync always
```

```bash
nc localhost 6380
SET user:1 Vishnu Babu
GET user:1
STATS
```

Config: CLI flags `--port --http-port --max-entries --shards --threads --wal --fsync always|no`, or env `CACHE_PORT`, `PORT`, `MAX_ENTRIES`, `WAL_PATH`, `FSYNC`.

Benchmark: `./build/forgecache-bench [ops_per_thread] [threads]` — see [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## Measured performance

In-process, 80/20 read/write, Zipf-ish keys (10k keyspace, 5k capacity), 64-byte values, 8 threads, shared cloud VM (AMD EPYC, 4 vCPU):

| Config | Ops/sec | p50 | p99 | Hit rate |
|---|---|---|---|---|
| 1 shard (global lock) | 570,310 | 1.17 µs | 63.95 µs | 0.848 |
| 16 shards | 1,630,554 | 0.47 µs | 29.57 µs | 0.848 |

Sharding = **2.86× throughput** at identical hit rate. Full methodology + caveats in [docs/BENCHMARKS.md](docs/BENCHMARKS.md).

## Design tradeoffs

- **Sharding vs global lock:** 16 shards cut lock contention ~3×, but capacity is enforced per-shard — a skewed hash evicts early while other shards sit under-full. Acceptable: `std::hash<string>` spreads real keys well.
- **Bounded thread pool vs epoll:** cache ops are sub-microsecond and lock-bound, not I/O-bound; worker threads parallelise across shards with far simpler connection state than a reactor. Pool bound caps memory under connection floods.
- **WAL fsync:** `--fsync always` = acknowledged writes survive power loss, at disk-latency cost per write. `--fsync no` = OS-buffered, faster, may lose last writes on crash. WAL is appended *before* the mutation is acked; torn final lines are skipped on replay.
- **Lazy TTL expiry:** expired keys are reaped on access, not by a sweeper thread — zero background CPU, but dead keys occupy capacity until touched or evicted.
- **LRU vs LFU:** LRU is O(1) with an intrusive list and no counters; it can be polluted by one-off scans. LFU/TinyLFU is on the roadmap.

## Roadmap

- [ ] LFU / TinyLFU admission policy, benchmarked against LRU
- [ ] WAL compaction (snapshot + truncate) to bound replay time
- [ ] RESP protocol compatibility (real `redis-cli` support)
- [ ] Active expiry sweeper + memory-based (`maxmemory`) eviction
- [ ] Replication / consistent-hashing client for multi-node

## License

MIT © Vishnu Babu
