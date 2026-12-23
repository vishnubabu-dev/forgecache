#pragma once
#include <string>

namespace forgecache {

class Cache;
class Wal;

// Executes one line-protocol command, returns the wire response.
// WAL (if non-null) is appended before the mutation is applied/acked,
// so an acknowledged write is always recoverable after a crash.
class Executor {
public:
    Executor(Cache& cache, Wal* wal) : cache_(cache), wal_(wal) {}
    std::string execute(const std::string& line);

private:
    Cache& cache_;
    Wal* wal_;
};

std::string format_stats(Cache& cache);

}  // namespace forgecache
