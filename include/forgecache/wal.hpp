#pragma once
#include <cstdint>
#include <mutex>
#include <string>

namespace forgecache {

class Cache;

enum class FsyncPolicy { Always, Never };

// Append-only write-ahead log. One record per line, hex-encoded key/value so
// arbitrary bytes (spaces, newlines) survive round-trip:
//   S <hexkey> <hexvalue> <expiry_epoch_ms|0>
//   D <hexkey>
//   E <hexkey> <expiry_epoch_ms|0>
// Replay applies records in order; expired records are skipped.
class Wal {
public:
    Wal(std::string path, FsyncPolicy policy);
    ~Wal();
    Wal(const Wal&) = delete;
    Wal& operator=(const Wal&) = delete;

    bool open();  // opens for append (creates file + parent must exist)
    // Replays into cache. Returns records applied, or -1 on hard error.
    // Missing file is not an error (returns 0).
    long replay(Cache& cache);
    void log_set(const std::string& key, const std::string& value, std::int64_t expiry_epoch_ms);
    void log_del(const std::string& key);
    void log_expire(const std::string& key, std::int64_t expiry_epoch_ms);
    const std::string& path() const { return path_; }

private:
    void append_line(const std::string& line);
    std::string path_;
    FsyncPolicy policy_;
    int fd_ = -1;
    std::mutex mu_;
};

std::string hex_encode(const std::string& in);
bool hex_decode(const std::string& in, std::string& out);
std::int64_t now_epoch_ms();

}  // namespace forgecache
