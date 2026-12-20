// Small HTTP/1.1 server for the control interface.  One thread per
// connection, keep-alive, no TLS.  Each request says where it came from, so
// the handler can ask anything not from this computer to log in.
#pragma once
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
typedef int io_t;
static const sock_t kBadSock = INVALID_SOCKET;
inline void closeSock(sock_t s) { ::closesocket(s); }
#else
#include <arpa/inet.h>
#include <csignal>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int sock_t;
typedef ssize_t io_t;
static const sock_t kBadSock = -1;
inline void closeSock(sock_t s) { ::close(s); }
#endif
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Call before the first socket is made.  Safe to call more than once.
inline bool netInit() {
#ifdef _WIN32
    static bool ok = [] { WSADATA wsa; return WSAStartup(MAKEWORD(2, 2), &wsa) == 0; }();
    return ok;
#else
    std::signal(SIGPIPE, SIG_IGN);
    return true;
#endif
}

struct HttpRequest {
    std::string method, path, query, body;
    std::map<std::string, std::string> headers;      // lower-case names
    std::string peer;                                // the address it came from
    bool local = false;                              // from this computer (loopback)

    std::string header(const std::string& name) const { auto it = headers.find(name); return it == headers.end() ? std::string() : it->second; }
    std::string cookie(const std::string& name) const {
        std::string c = header("cookie");
        size_t pos = 0;
        while (pos < c.size()) {
            size_t semi = c.find(';', pos);
            if (semi == std::string::npos) semi = c.size();
            size_t b = pos;
            while (b < semi && c[b] == ' ') ++b;
            size_t eq = c.find('=', b);
            if (eq != std::string::npos && eq < semi && c.compare(b, eq - b, name) == 0) return c.substr(eq + 1, semi - eq - 1);
            pos = semi + 1;
        }
        return "";
    }

    static std::string decode(const std::string& s) {
        std::string o;
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '+') o += ' ';
            else if (s[i] == '%' && i + 2 < s.size()) { o += char(std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16)); i += 2; }
            else o += s[i];
        }
        return o;
    }
    // Value of a query parameter ("" when absent).
    std::string param(const std::string& name) const { return find(query, name); }
    // Same, but also looks in a form-encoded body.
    std::string field(const std::string& name) const {
        std::string v = find(query, name);
        return v.empty() ? find(body, name) : v;
    }

private:
    static std::string find(const std::string& src, const std::string& name) {
        size_t pos = 0;
        while (pos < src.size()) {
            size_t amp = src.find('&', pos);
            if (amp == std::string::npos) amp = src.size();
            size_t eq = src.find('=', pos);
            if (eq != std::string::npos && eq < amp && src.compare(pos, eq - pos, name) == 0) return decode(src.substr(eq + 1, amp - eq - 1));
            pos = amp + 1;
        }
        return "";
    }
};

struct HttpResponse {
    int status = 200;
    std::string type = "application/json";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
};

class HttpServer {
public:
    using Handler = std::function<void(const HttpRequest&, HttpResponse&)>;
    // Asked, before the body is read, how large a body this request may carry
    // when it is over the usual 4 MB.  Set before start().
    std::function<size_t(const HttpRequest&)> bodyLimit;

    bool start(const std::string& bindAddr, int port, Handler h) {
        handler_ = std::move(h);
        if (!netInit()) return false;
        sock_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd == kBadSock) return false;
        int one = 1;
#ifndef _WIN32                // on Windows this option would let a second copy take the same port
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
        (void)one;
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(port));
        if (::inet_pton(AF_INET, bindAddr.c_str(), &a.sin_addr) != 1) { closeSock(fd); return false; }
        if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 32) != 0) { closeSock(fd); return false; }
        fd_ = fd;
        open_ = std::make_shared<std::atomic<bool>>(true);
        std::shared_ptr<std::atomic<bool>> open = open_;
        std::thread([this, fd, open] { acceptLoop(fd, open); }).detach();
        return true;
    }
    // Stops taking new connections, so that start() can be called again with
    // another address.  Connections already open carry on.
    void stop() {
        if (!open_) return;
        *open_ = false;
#ifdef _WIN32
        closeSock(fd_);
#else
        ::shutdown(fd_, SHUT_RDWR);
        closeSock(fd_);
#endif
        fd_ = kBadSock;
        open_.reset();
    }

private:
    void acceptLoop(sock_t fd, std::shared_ptr<std::atomic<bool>> open) {
        while (*open) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            sock_t c = ::accept(fd, reinterpret_cast<sockaddr*>(&from), &fl);
            if (c == kBadSock) { if (*open) std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }
            char name[INET_ADDRSTRLEN] = "";
            ::inet_ntop(AF_INET, &from.sin_addr, name, sizeof name);
            std::string peer = name;
            bool local = (ntohl(from.sin_addr.s_addr) >> 24) == 127;
            // Some places are kept for this computer itself (its own browser, a proxy, the
            // health check), so callers from elsewhere cannot shut the operator out by
            // holding connections open; and one address elsewhere cannot take every place.
            if (active_ >= (local ? kMaxConnections : kMaxConnections - kKeptForLocal)) { closeSock(c); continue; }
            if (!local) {
                std::lock_guard<std::mutex> g(peerMu_);
                int& n = perPeer_[peer];
                if (n >= kMaxPerPeer) { closeSock(c); continue; }
                ++n;
            }
            ++active_;
            std::thread([this, c, peer, local] {
                try { serve(c, peer, local); } catch (...) {}          // one bad request must never end the program
                closeSock(c);
                --active_;
                if (!local) { std::lock_guard<std::mutex> g(peerMu_); auto it = perPeer_.find(peer); if (it != perPeer_.end() && --it->second <= 0) perPeer_.erase(it); }
            }).detach();
        }
    }

    static bool sendAll(sock_t c, const char* p, size_t n) {
        while (n) {
            io_t w = ::send(c, p, int(n > (1u << 20) ? (1u << 20) : n), 0);
            if (w <= 0) return false;
            p += w; n -= size_t(w);
        }
        return true;
    }

    void serve(sock_t c, const std::string& peer, bool local) {
#ifdef _WIN32
        DWORD tv = 30000;
#else
        timeval tv{30, 0};
#endif
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
        ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);       // a reader that stops reading does not keep the place for ever
        using clock = std::chrono::steady_clock;
        int one = 1;
        ::setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
        std::string buf;
        char tmp[8192];
        bool first = true;
        for (;;) {
            size_t headEnd;
            // A request is given a fixed time as a whole, not 30 s for every byte:
            // 20 s for its headers from the first byte, then the body at no less than 16 kB/s.
            clock::time_point began{};
            // The first request's time runs from the moment of connecting, so a caller that
            // sends nothing does not hold a place; later ones on the same connection may wait.
            bool started = first || !buf.empty();
            if (started) began = clock::now();
            auto waitFor = [c](int seconds) {
#ifdef _WIN32
                DWORD t = DWORD(seconds) * 1000;
#else
                timeval t{seconds, 0};
#endif
                ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof t);
            };
            if (first) waitFor(10);            // somebody who connects and says nothing is gone in 10 s, not 30
            while ((headEnd = buf.find("\r\n\r\n")) == std::string::npos) {
                if (buf.size() > 16384) return;
                if (started && clock::now() - began > std::chrono::seconds(20)) return;
                io_t r = ::recv(c, tmp, int(sizeof tmp), 0);
                if (r <= 0) return;
                if (!started) { started = true; began = clock::now(); }
                buf.append(tmp, size_t(r));
            }
            if (first) { waitFor(30); first = false; }
            HttpRequest req;
            req.peer = peer;
            req.local = local;
            std::string head = buf.substr(0, headEnd);
            size_t lineEnd = head.find("\r\n");
            std::string first = head.substr(0, lineEnd);
            size_t s1 = first.find(' '), s2 = first.rfind(' ');
            if (s1 == std::string::npos || s2 <= s1) return;
            req.method = first.substr(0, s1);
            std::string target = first.substr(s1 + 1, s2 - s1 - 1);
            size_t qm = target.find('?');
            req.path = HttpRequest::decode(target.substr(0, qm));
            for (unsigned char ch : req.path) if (ch < 0x20 || ch == 0x7F) return;      // no line ends or NUL in a path, however they were written
            if (qm != std::string::npos) req.query = target.substr(qm + 1);
            size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
            while (pos < head.size()) {
                size_t e = head.find("\r\n", pos);
                if (e == std::string::npos) e = head.size();
                size_t colon = head.find(':', pos);
                if (colon != std::string::npos && colon < e) {
                    std::string k = head.substr(pos, colon - pos), v = head.substr(colon + 1, e - colon - 1);
                    for (char& ch : k) ch = char(std::tolower(static_cast<unsigned char>(ch)));
                    while (!v.empty() && v[0] == ' ') v.erase(0, 1);
                    req.headers[k] = v;
                }
                pos = e + 2;
            }
            size_t len = 0;
            auto cl = req.headers.find("content-length");
            if (cl != req.headers.end()) len = size_t(std::strtoul(cl->second.c_str(), nullptr, 10));
            size_t limit = 4u << 20;                               // a bigger body only where the program says so (it has the headers to decide by)
            if (len > limit && bodyLimit) limit = bodyLimit(req);
            if (len > limit) return;
            buf.erase(0, headEnd + 4);
            if (len > buf.size()) buf.reserve(len);
            // An ordinary body is small and gets little time; only an upload that was let through above gets the slow-line allowance.
            const clock::time_point bodyBy = clock::now() + std::chrono::seconds(len > (4u << 20) ? 30 + long(len / 16000) : 15 + long(len / 64000));
            while (buf.size() < len) {
                if (clock::now() > bodyBy) return;
                io_t r = ::recv(c, tmp, int(sizeof tmp), 0);
                if (r <= 0) return;
                buf.append(tmp, size_t(r));
            }
            if (buf.size() == len) { req.body.swap(buf); buf.clear(); }
            else { req.body = buf.substr(0, len); buf.erase(0, len); }

            HttpResponse res;
            handler_(req, res);
            const char* reason = res.status == 200 ? "OK" : res.status == 404 ? "Not Found" : res.status == 403 ? "Forbidden" : res.status == 401 ? "Unauthorized" : res.status == 429 ? "Too Many Requests" : "Error";
            std::string out = "HTTP/1.1 " + std::to_string(res.status) + " " + reason + "\r\nContent-Type: " + res.type +
                              "\r\nContent-Length: " + std::to_string(res.body.size()) +
                              "\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nContent-Security-Policy: frame-ancestors 'none'\r\nConnection: keep-alive\r\n";   // never inside another site's frame
            for (auto& h : res.headers) out += h.first + ": " + h.second + "\r\n";
            out += "\r\n";
            if (!sendAll(c, out.data(), out.size()) || !sendAll(c, res.body.data(), res.body.size())) return;
        }
    }

    sock_t fd_ = kBadSock;
    std::shared_ptr<std::atomic<bool>> open_;
    static constexpr int kMaxConnections = 160, kKeptForLocal = 32, kMaxPerPeer = 24;
    std::atomic<int> active_{0};
    std::mutex peerMu_;
    std::map<std::string, int> perPeer_;                 // connections open now, by address (not this computer's)
    Handler handler_;
};
