#pragma once
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace forgecache {

class Cache;
class Executor;

struct ServerConfig {
    int cache_port = 6380;
    int http_port = 0;  // 0 = disabled; set from PORT env on Render
    std::size_t workers = 8;
};

// Bounded thread-pool TCP server for the line protocol + a minimal HTTP
// /health and /metrics responder (Render health checks need HTTP on PORT).
//
// Why a bounded pool over epoll: cache ops are sub-microsecond and
// lock-bound, not I/O-bound, so worker threads parallelise across shards
// with far simpler connection state than an epoll reactor. The pool bound
// caps memory/scheduling under connection floods; excess connections queue
// in the listen backlog + fd queue instead of spawning unbounded threads.
class Server {
public:
    Server(Cache& cache, Executor& exec, ServerConfig cfg);
    ~Server();
    bool start();   // binds listeners, spawns threads; false on bind error
    void run();     // blocks until stop()
    void stop();

private:
    void accept_loop(int listen_fd, bool http);
    void worker_loop();
    void handle_conn(int fd);
    void handle_http(int fd);
    static int make_listener(int port);

    Cache& cache_;
    Executor& exec_;
    ServerConfig cfg_;
    std::atomic<bool> running_{false};
    int cache_fd_ = -1;
    int http_fd_ = -1;
    std::vector<std::thread> threads_;
    std::mutex q_mu_;
    std::condition_variable q_cv_;
    std::queue<int> fd_queue_;
};

}  // namespace forgecache
