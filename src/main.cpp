#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "forgecache/cache.hpp"
#include "forgecache/protocol.hpp"
#include "forgecache/server.hpp"
#include "forgecache/wal.hpp"

namespace {
forgecache::Server* g_server = nullptr;
void on_signal(int) {
    if (g_server) g_server->stop();
}

std::string env_or(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return v && *v ? v : fallback;
}

void usage(const char* argv0) {
    std::printf(
        "Usage: %s [options]\n"
        "  --port N          cache protocol port   (env CACHE_PORT, default 6380)\n"
        "  --http-port N     HTTP /health+/metrics (env PORT, default off)\n"
        "  --max-entries N   total capacity        (env MAX_ENTRIES, default 100000)\n"
        "  --shards N        lock shards           (default 16)\n"
        "  --threads N       worker threads        (default 8)\n"
        "  --wal PATH        WAL file              (env WAL_PATH, default forgecache.wal; 'none' disables)\n"
        "  --fsync always|no WAL fsync policy      (env FSYNC, default always)\n",
        argv0);
}
}  // namespace

int main(int argc, char** argv) {
    int cache_port = std::atoi(env_or("CACHE_PORT", "6380").c_str());
    int http_port = std::atoi(env_or("PORT", "0").c_str());
    std::size_t max_entries = static_cast<std::size_t>(std::atoll(env_or("MAX_ENTRIES", "100000").c_str()));
    std::size_t shards = 16;
    std::size_t threads = 8;
    std::string wal_path = env_or("WAL_PATH", "forgecache.wal");
    std::string fsync = env_or("FSYNC", "always");

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", flag);
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "--port") cache_port = std::atoi(next("--port"));
        else if (a == "--http-port") http_port = std::atoi(next("--http-port"));
        else if (a == "--max-entries") max_entries = static_cast<std::size_t>(std::atoll(next("--max-entries")));
        else if (a == "--shards") shards = static_cast<std::size_t>(std::atoll(next("--shards")));
        else if (a == "--threads") threads = static_cast<std::size_t>(std::atoll(next("--threads")));
        else if (a == "--wal") wal_path = next("--wal");
        else if (a == "--fsync") fsync = next("--fsync");
        else if (a == "--help" || a == "-h") { usage(argv[0]); return 0; }
        else { std::fprintf(stderr, "unknown flag: %s\n", a.c_str()); usage(argv[0]); return 2; }
    }
    if (fsync != "always" && fsync != "no") {
        std::fprintf(stderr, "--fsync must be 'always' or 'no'\n");
        return 2;
    }

    forgecache::Cache cache(max_entries, shards);

    std::unique_ptr<forgecache::Wal> wal;
    if (wal_path != "none") {
        wal = std::make_unique<forgecache::Wal>(
            wal_path, fsync == "always" ? forgecache::FsyncPolicy::Always
                                         : forgecache::FsyncPolicy::Never);
        long replayed = wal->replay(cache);
        if (!wal->open()) {
            std::fprintf(stderr, "forgecache: cannot open WAL at %s\n", wal_path.c_str());
            return 1;
        }
        std::printf("forgecache: replayed %ld WAL records from %s\n", replayed, wal_path.c_str());
    }

    forgecache::Executor exec(cache, wal.get());
    forgecache::ServerConfig cfg;
    cfg.cache_port = cache_port;
    cfg.http_port = http_port;
    cfg.workers = threads == 0 ? 1 : threads;
    forgecache::Server server(cache, exec, cfg);
    g_server = &server;
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    if (!server.start()) return 1;
    std::printf("forgecache: cache port %d, http port %d, capacity %zu, shards %zu, workers %zu, fsync %s\n",
                cache_port, http_port, max_entries, shards, cfg.workers, fsync.c_str());
    std::fflush(stdout);
    server.run();
    std::printf("forgecache: stopped\n");
    return 0;
}
