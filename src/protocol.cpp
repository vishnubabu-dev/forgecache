#include "forgecache/protocol.hpp"
#include "forgecache/cache.hpp"
#include "forgecache/wal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

namespace forgecache {
namespace {

std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

// Splits off the first whitespace-delimited token; rest keeps inner spaces
// (so SET values may contain spaces).
bool take_token(const std::string& in, std::string& token, std::string& rest) {
    std::size_t i = 0;
    while (i < in.size() && std::isspace(static_cast<unsigned char>(in[i]))) ++i;
    if (i >= in.size()) return false;
    std::size_t j = i;
    while (j < in.size() && !std::isspace(static_cast<unsigned char>(in[j]))) ++j;
    token = in.substr(i, j - i);
    std::size_t k = j;
    while (k < in.size() && std::isspace(static_cast<unsigned char>(in[k]))) ++k;
    rest = (k < in.size()) ? in.substr(k) : "";
    return true;
}

bool parse_i64(const std::string& s, std::int64_t& out) {
    if (s.empty()) return false;
    try {
        std::size_t pos = 0;
        long long v = std::stoll(s, &pos);
        if (pos != s.size()) return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}

std::string err(const std::string& msg) { return "-ERR " + msg + "\r\n"; }
std::string integer(std::int64_t v) { return ":" + std::to_string(v) + "\r\n"; }
std::string bulk(const std::string& v) {
    return "$" + std::to_string(v.size()) + "\r\n" + v + "\r\n";
}

}  // namespace

std::string format_stats(Cache& cache) {
    Stats st = cache.stats();
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "hits=%llu\nmisses=%llu\nhit_rate=%.4f\nsets=%llu\ndeletes=%llu\n"
                  "evictions=%llu\nexpirations=%llu\nentries=%zu\ncapacity=%zu\n"
                  "shards=%zu\nuptime_sec=%llu\n",
                  static_cast<unsigned long long>(st.hits),
                  static_cast<unsigned long long>(st.misses), st.hit_rate,
                  static_cast<unsigned long long>(st.sets),
                  static_cast<unsigned long long>(st.deletes),
                  static_cast<unsigned long long>(st.evictions),
                  static_cast<unsigned long long>(st.expirations), st.entries,
                  st.capacity, st.shards,
                  static_cast<unsigned long long>(st.uptime_sec));
    return buf;
}

std::string Executor::execute(const std::string& line) {
    std::string cmd, rest;
    if (!take_token(line, cmd, rest)) return err("empty command");
    cmd = upper(cmd);

    if (cmd == "PING") return rest.empty() ? "+PONG\r\n" : bulk(rest);

    if (cmd == "GET") {
        std::string key, extra;
        if (!take_token(rest, key, extra) || !extra.empty())
            return err("usage: GET key");
        auto v = cache_.get(key);
        return v ? bulk(*v) : "$-1\r\n";
    }

    if (cmd == "SET" || cmd == "SETEX") {
        std::string key, after_key;
        if (!take_token(rest, key, after_key) || after_key.empty())
            return err(cmd == "SET" ? "usage: SET key value" : "usage: SETEX key seconds value");
        std::int64_t ttl_ms = 0;
        std::string value = after_key;
        if (cmd == "SETEX") {
            std::string secs, after_secs;
            if (!take_token(after_key, secs, after_secs) || after_secs.empty())
                return err("usage: SETEX key seconds value");
            std::int64_t s = 0;
            if (!parse_i64(secs, s) || s <= 0) return err("seconds must be a positive integer");
            ttl_ms = s * 1000;
            value = after_secs;
        }
        if (wal_) wal_->log_set(key, value, ttl_ms > 0 ? now_epoch_ms() + ttl_ms : 0);
        cache_.set(key, value, ttl_ms);
        return "+OK\r\n";
    }

    if (cmd == "DEL") {
        std::string key, extra;
        if (!take_token(rest, key, extra) || !extra.empty()) return err("usage: DEL key");
        if (wal_) wal_->log_del(key);
        return integer(cache_.del(key) ? 1 : 0);
    }

    if (cmd == "EXPIRE") {
        std::string key, after_key, secs, extra;
        if (!take_token(rest, key, after_key) || !take_token(after_key, secs, extra) ||
            !extra.empty())
            return err("usage: EXPIRE key seconds");
        std::int64_t s = 0;
        if (!parse_i64(secs, s)) return err("seconds must be an integer");
        if (s <= 0) {  // Redis semantics: non-positive expiry deletes the key
            if (wal_) wal_->log_del(key);
            return integer(cache_.del(key) ? 1 : 0);
        }
        if (wal_) wal_->log_expire(key, now_epoch_ms() + s * 1000);
        return integer(cache_.expire(key, s * 1000) ? 1 : 0);
    }

    if (cmd == "TTL") {
        std::string key, extra;
        if (!take_token(rest, key, extra) || !extra.empty()) return err("usage: TTL key");
        std::int64_t ms = cache_.ttl_ms(key);
        return integer(ms < 0 ? ms : ms / 1000);
    }

    if (cmd == "STATS") {
        if (!rest.empty()) return err("usage: STATS");
        return bulk(format_stats(cache_));
    }

    return err("unknown command '" + cmd + "'");
}

}  // namespace forgecache
