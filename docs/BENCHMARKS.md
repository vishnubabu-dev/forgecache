# Benchmarks

Measured 2026-12-23 with `./build/forgecache-bench 200000 <threads>` (Release, `-O3` via CMake Release, g++ 13.3).

**Machine/context:** shared cloud VM, AMD EPYC 9D25 host, 4 vCPU visible, Linux 7.0. Numbers are indicative, not bare-metal: neighbours + hypervisor add tail latency (visible in p99). Re-run on your machine before quoting.

**Workload:** in-process cache calls (no network), 80% GET (read-through fill on miss) / 20% SET, Zipf-ish key distribution (exponent 0.9) over 10,000 keys, capacity 5,000 entries (eviction pressure), 64-byte values, 200k ops/thread. Latency measured per-op with `steady_clock` (includes timer overhead ~tens of ns).

## Results

8 threads:

| Config | Threads | Ops/sec | p50 (us) | p99 (us) | Hit rate |
|---|---|---|---|---|---|
| 1 shard(s) | 8 | 570310 | 1.17 | 63.95 | 0.848 |
| 16 shard(s) | 8 | 1630554 | 0.47 | 29.57 | 0.848 |

4 threads:

| Config | Threads | Ops/sec | p50 (us) | p99 (us) | Hit rate |
|---|---|---|---|---|---|
| 1 shard(s) | 4 | 697966 | 0.97 | 23.10 | 0.847 |
| 16 shard(s) | 4 | 1625343 | 0.47 | 8.33 | 0.847 |

## Reading the numbers

- Sharding gives **2.86×** (8 threads) / **2.33×** (4 threads) throughput over a single global lock, at identical hit rate — the gain is pure contention removal, not changed eviction behaviour.
- Single-shard throughput *drops* from 4→8 threads (698k→570k): classic lock convoying. Sharded stays flat because 4 vCPUs are the ceiling.
- Hit rate 0.848 with capacity = 50% of keyspace under Zipf 0.9: the hot head fits in cache; the long tail churns. This is the number to beat with LFU/TinyLFU admission (roadmap).
- p99 is dominated by scheduler/hypervisor noise on this VM, not cache work (p50 = 0.47 µs). Treat p99 as an upper bound.
