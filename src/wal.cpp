#include "forgecache/wal.hpp"
#include "forgecache/cache.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace forgecache {

std::int64_t now_epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string hex_encode(const std::string& in) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(in.size() * 2);
    for (unsigned char c : in) {
        out.push_back(digits[c >> 4]);
        out.push_back(digits[c & 0xF]);
    }
    return out;
}

bool hex_decode(const std::string& in, std::string& out) {
    if (in.size() % 2 != 0) return false;
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    out.clear();
    out.reserve(in.size() / 2);
    for (std::size_t i = 0; i < in.size(); i += 2) {
        int hi = val(in[i]), lo = val(in[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

Wal::Wal(std::string path, FsyncPolicy policy) : path_(std::move(path)), policy_(policy) {}

Wal::~Wal() {
    if (fd_ >= 0) ::close(fd_);
}

bool Wal::open() {
    fd_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    return fd_ >= 0;
}

long Wal::replay(Cache& cache) {
    std::ifstream in(path_);
    if (!in) return 0;  // first boot: no WAL yet
    long applied = 0;
    std::string line;
    std::int64_t now = now_epoch_ms();
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream ss(line);
        char op = 0;
        ss >> op;
        std::string hk, hv, key, value;
        std::int64_t expiry = 0;
        if (op == 'S' && ss >> hk >> hv >> expiry) {
            if (!hex_decode(hk, key) || !hex_decode(hv, value)) continue;
            if (expiry > 0 && expiry <= now) { cache.del(key); continue; }
            cache.set(key, value, expiry > 0 ? expiry - now : 0);
            ++applied;
        } else if (op == 'D' && ss >> hk) {
            if (!hex_decode(hk, key)) continue;
            cache.del(key);
            ++applied;
        } else if (op == 'E' && ss >> hk >> expiry) {
            if (!hex_decode(hk, key)) continue;
            if (expiry > 0 && expiry <= now) { cache.del(key); continue; }
            cache.expire(key, expiry > 0 ? expiry - now : 0);
            ++applied;
        }
        // Malformed/torn final line (crash mid-append) is skipped, not fatal:
        // that write was never acknowledged to the client.
    }
    return applied;
}

void Wal::append_line(const std::string& line) {
    std::lock_guard<std::mutex> lock(mu_);
    if (fd_ < 0) return;
    const char* p = line.data();
    std::size_t left = line.size();
    while (left > 0) {
        ssize_t w = ::write(fd_, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            std::perror("forgecache: wal write");
            return;
        }
        p += w;
        left -= static_cast<std::size_t>(w);
    }
    if (policy_ == FsyncPolicy::Always) ::fsync(fd_);
}

void Wal::log_set(const std::string& key, const std::string& value, std::int64_t expiry_epoch_ms) {
    append_line("S " + hex_encode(key) + " " + hex_encode(value) + " " +
                std::to_string(expiry_epoch_ms) + "\n");
}
void Wal::log_del(const std::string& key) { append_line("D " + hex_encode(key) + "\n"); }
void Wal::log_expire(const std::string& key, std::int64_t expiry_epoch_ms) {
    append_line("E " + hex_encode(key) + " " + std::to_string(expiry_epoch_ms) + "\n");
}

}  // namespace forgecache
