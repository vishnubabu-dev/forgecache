#include "forgecache/server.hpp"
#include "forgecache/cache.hpp"
#include "forgecache/protocol.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace forgecache {
namespace {
constexpr std::size_t kMaxLine = 64 * 1024;

bool send_all(int fd, const std::string& data) {
    const char* p = data.data();
    std::size_t left = data.size();
    while (left > 0) {
        ssize_t w = ::send(fd, p, left, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += w;
        left -= static_cast<std::size_t>(w);
    }
    return true;
}
}  // namespace

Server::Server(Cache& cache, Executor& exec, ServerConfig cfg)
    : cache_(cache), exec_(exec), cfg_(cfg) {}

Server::~Server() { stop(); }

int Server::make_listener(int port) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int yes = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 128) < 0) {
        std::perror("forgecache: bind/listen");
        ::close(fd);
        return -1;
    }
    return fd;
}

bool Server::start() {
    cache_fd_ = make_listener(cfg_.cache_port);
    if (cache_fd_ < 0) return false;
    if (cfg_.http_port > 0) {
        http_fd_ = make_listener(cfg_.http_port);
        if (http_fd_ < 0) return false;
    }
    running_ = true;
    for (std::size_t i = 0; i < cfg_.workers; ++i)
        threads_.emplace_back(&Server::worker_loop, this);
    threads_.emplace_back(&Server::accept_loop, this, cache_fd_, false);
    if (http_fd_ >= 0) threads_.emplace_back(&Server::accept_loop, this, http_fd_, true);
    return true;
}

void Server::run() {
    while (running_) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

void Server::stop() {
    if (!running_.exchange(false)) return;
    if (cache_fd_ >= 0) { ::shutdown(cache_fd_, SHUT_RDWR); ::close(cache_fd_); cache_fd_ = -1; }
    if (http_fd_ >= 0) { ::shutdown(http_fd_, SHUT_RDWR); ::close(http_fd_); http_fd_ = -1; }
    q_cv_.notify_all();
    for (auto& t : threads_) if (t.joinable()) t.join();
    threads_.clear();
    std::lock_guard<std::mutex> lock(q_mu_);
    while (!fd_queue_.empty()) { ::close(fd_queue_.front()); fd_queue_.pop(); }
}

void Server::accept_loop(int listen_fd, bool http) {
    while (running_) {
        int fd = ::accept(listen_fd, nullptr, nullptr);
        if (fd < 0) {
            if (!running_) break;
            if (errno == EINTR) continue;
            break;
        }
        if (http) {
            handle_http(fd);  // health checks are tiny; serve inline
            ::close(fd);
        } else {
            {
                std::lock_guard<std::mutex> lock(q_mu_);
                fd_queue_.push(fd);
            }
            q_cv_.notify_one();
        }
    }
}

void Server::worker_loop() {
    while (true) {
        int fd;
        {
            std::unique_lock<std::mutex> lock(q_mu_);
            q_cv_.wait(lock, [&] { return !running_ || !fd_queue_.empty(); });
            if (!running_ && fd_queue_.empty()) return;
            if (fd_queue_.empty()) continue;
            fd = fd_queue_.front();
            fd_queue_.pop();
        }
        handle_conn(fd);
        ::close(fd);
    }
}

void Server::handle_conn(int fd) {
    std::string buf;
    char chunk[8192];
    while (running_) {
        std::size_t nl;
        while ((nl = buf.find('\n')) == std::string::npos) {
            if (buf.size() > kMaxLine) {
                send_all(fd, "-ERR line too long\r\n");
                return;
            }
            ssize_t r = ::recv(fd, chunk, sizeof(chunk), 0);
            if (r <= 0) return;
            buf.append(chunk, static_cast<std::size_t>(r));
        }
        std::string line = buf.substr(0, nl);
        buf.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!send_all(fd, exec_.execute(line))) return;
    }
}

void Server::handle_http(int fd) {
    char chunk[4096];
    ssize_t r = ::recv(fd, chunk, sizeof(chunk) - 1, 0);
    if (r <= 0) return;
    std::string req(chunk, static_cast<std::size_t>(r));
    std::string path = "/";
    std::size_t sp1 = req.find(' ');
    std::size_t sp2 = sp1 == std::string::npos ? sp1 : req.find(' ', sp1 + 1);
    if (sp1 != std::string::npos && sp2 != std::string::npos)
        path = req.substr(sp1 + 1, sp2 - sp1 - 1);

    std::string body;
    const char* status = "200 OK";
    const char* ctype = "text/plain";
    if (path == "/health" || path == "/") {
        body = "{\"status\":\"ok\"}\n";
        ctype = "application/json";
    } else if (path == "/metrics") {
        body = format_stats(cache_);
    } else {
        status = "404 Not Found";
        body = "not found\n";
    }
    std::string resp = "HTTP/1.1 " + std::string(status) + "\r\nContent-Type: " + ctype +
                       "\r\nContent-Length: " + std::to_string(body.size()) +
                       "\r\nConnection: close\r\n\r\n" + body;
    send_all(fd, resp);
}

}  // namespace forgecache
