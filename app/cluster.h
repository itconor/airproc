// Several servers working as one group.
//
// Servers in a group share one key.  A request from one to another is
// signed with it (HMAC-SHA256 over the time, a one-off number, the method,
// the path and a hash of the body), so no password travels and a recorded
// request cannot be sent again.  Copies of a station's settings, which hold
// stream passwords, are also encrypted with the key before they leave.
//
// Nothing here is secret from somebody who can read the network: the page's
// own traffic is plain HTTP too.  Use it on a network you trust.
#pragma once
#include "auth.h"
#include "http.h"
#ifndef _WIN32
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#endif
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace cluster {

struct Reply {
    int status = 0;
    std::string type, disposition, body, proof;      // proof: the X-AirProc-Reply header, see replyProof()
    std::string next;                                // the X-Next header of /api/audio: the listener's place in the audio
};

// "host:port" -> parts.  The port defaults to 8740.
inline bool splitAddr(const std::string& addr, std::string& host, int& port) {
    size_t colon = addr.rfind(':');
    host = colon == std::string::npos ? addr : addr.substr(0, colon);
    port = colon == std::string::npos ? 8740 : std::atoi(addr.c_str() + colon + 1);
    if (host.empty() || host.size() > 200 || port < 1 || port > 65535) return false;
    for (char c : host) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) return false;
    return true;
}

// A connection that gives up after timeoutMs instead of waiting for the system to.
inline sock_t connectTo(const std::string& host, int port, int timeoutMs) {
    netInit();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) return kBadSock;
    sock_t c = ::socket(AF_INET, SOCK_STREAM, 0);
    if (c == kBadSock) { ::freeaddrinfo(res); return kBadSock; }
#ifdef _WIN32
    u_long nb = 1;
    ::ioctlsocket(c, FIONBIO, &nb);
#else
    int fl = ::fcntl(c, F_GETFL, 0);
    ::fcntl(c, F_SETFL, fl | O_NONBLOCK);
#endif
    int r = ::connect(c, res->ai_addr, int(res->ai_addrlen));
    ::freeaddrinfo(res);
    bool ok = r == 0;
    if (!ok) {
        fd_set w, e;
        FD_ZERO(&w); FD_SET(c, &w);
        FD_ZERO(&e); FD_SET(c, &e);
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
        if (::select(int(c) + 1, nullptr, &w, &e, &tv) > 0 && FD_ISSET(c, &w)) {
            int err = 0;
            socklen_t len = sizeof err;
            ok = ::getsockopt(c, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&err), &len) == 0 && err == 0;
        }
    }
    if (!ok) { closeSock(c); return kBadSock; }
#ifdef _WIN32
    nb = 0;
    ::ioctlsocket(c, FIONBIO, &nb);
    DWORD tv = DWORD(timeoutMs);
#else
    ::fcntl(c, F_SETFL, fl);
    timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
#endif
    ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    return c;
}

// One request, one answer.  target = path with its query.
inline bool call(const std::string& host, int port, const std::string& method, const std::string& target,
                 const std::vector<std::pair<std::string, std::string>>& headers, const std::string& body, Reply& out, int timeoutMs) {
    sock_t c = connectTo(host, port, timeoutMs < 3000 ? timeoutMs : 3000);
    if (c == kBadSock) return false;
    if (timeoutMs > 3000) {
#ifdef _WIN32
        DWORD tv = DWORD(timeoutMs);
#else
        timeval tv{timeoutMs / 1000, (timeoutMs % 1000) * 1000};
#endif
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
        ::setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
    }
    std::string msg = method + " " + target + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) + "\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    for (const auto& h : headers) msg += h.first + ": " + h.second + "\r\n";
    msg += "\r\n";
    msg += body;
    bool ok = true;
    const char* d = msg.data();
    size_t n = msg.size();
    while (ok && n) { io_t w = ::send(c, d, int(n > (1u << 20) ? (1u << 20) : n), 0); if (w <= 0) ok = false; else { d += w; n -= size_t(w); } }
    std::string in;
    size_t headEnd = std::string::npos, need = 0;
    char tmp[16384];
    while (ok) {
        if (headEnd == std::string::npos && (headEnd = in.find("\r\n\r\n")) != std::string::npos) {
            std::string head = in.substr(0, headEnd);
            for (char& ch : head) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            size_t cl = head.find("\r\ncontent-length:");
            need = headEnd + 4 + (cl == std::string::npos ? 0 : size_t(std::strtoul(head.c_str() + cl + 17, nullptr, 10)));
        }
        if (headEnd != std::string::npos && in.size() >= need) break;
        if (in.size() > (size_t(300) << 20)) { ok = false; break; }
        io_t r = ::recv(c, tmp, int(sizeof tmp), 0);
        if (r <= 0) ok = false; else in.append(tmp, size_t(r));
    }
    closeSock(c);
    if (!ok || in.size() < 12 || headEnd == std::string::npos) return false;
    out.status = std::atoi(in.c_str() + 9);
    std::string head = in.substr(0, headEnd), low = head;
    for (char& ch : low) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    auto field = [&](const char* name) {
        std::string key = std::string("\r\n") + name + ":";
        size_t at = low.find(key);
        if (at == std::string::npos) return std::string();
        size_t b = at + key.size(), e = head.find("\r\n", b);
        while (b < head.size() && head[b] == ' ') ++b;
        return head.substr(b, e == std::string::npos ? std::string::npos : e - b);
    };
    out.type = field("content-type");
    out.disposition = field("content-disposition");
    out.next = field("x-next");
    out.proof = field("x-airproc-reply");
    out.body = in.substr(headEnd + 4);
    return true;
}

// ---- signing ----
// `to` names the server the request is meant for ("=" + its name).  It is
// part of what is signed, so a request overheard on the network cannot be
// sent again to a different server of the group, which would not have seen
// its one-off number.  Only the hello, which changes nothing, goes without.
inline std::string signature(const std::string& key, const std::string& time, const std::string& once, const std::string& method, const std::string& target, const std::string& body, const std::string& to = std::string()) {
    return auth::hex(auth::hmac(key, time + "\n" + once + "\n" + method + "\n" + target + "\n" + auth::hex(auth::sha256(body)) + (to.empty() ? "" : "\n" + to)));
}
// Returns the one-off number, which the answer's proof is checked against.
inline std::string signHeaders(const std::string& key, const std::string& method, const std::string& target, const std::string& body, std::vector<std::pair<std::string, std::string>>& headers, const std::string& toName = std::string(), bool named = false) {
    std::string time = std::to_string(static_cast<long long>(std::time(nullptr))), once = auth::hex(auth::randomBytes(12)), to = named ? "=" + toName : std::string();
    headers.push_back({"X-AirProc-Time", time});
    headers.push_back({"X-AirProc-Once", once});
    if (named) headers.push_back({"X-AirProc-To", to});
    headers.push_back({"X-AirProc-Sign", signature(key, time, once, method, target, body, to)});
    return once;
}
// What a server puts on its answer to a signed request: only a holder of the
// group key can make it, and it fits this one request and this one answer.
inline std::string replyProof(const std::string& key, const std::string& once, const std::string& body) {
    return auth::hex(auth::hmac(key, "reply\n" + once + "\n" + auth::hex(auth::sha256(body))));
}

// Checks signed requests.  Each one-off number is accepted once.
class Verifier {
public:
    static constexpr int kWindow = 30;       // seconds the two clocks may differ
    // "" when good; otherwise why not.
    // `me` is this server's name; `open` = a request that may come without a named destination (the hello).
    std::string check(const std::string& key, const HttpRequest& rq, const std::string& me = std::string(), bool open = true) {
        if (key.empty()) return "this server is not in a group";
        std::string time = rq.header("x-airproc-time"), once = rq.header("x-airproc-once"), sign = rq.header("x-airproc-sign"), to = rq.header("x-airproc-to");
        if (time.empty() || once.size() != 24 || sign.empty()) return "not signed";
        long long t = std::atoll(time.c_str()), now = static_cast<long long>(std::time(nullptr));
        std::string target = rq.path + (rq.query.empty() ? "" : "?" + rq.query);
        if (!auth::sameBytes(sign, signature(key, time, once, rq.method, target, rq.body, to))) return "wrong key";
        if (t < now - kWindow || t > now + kWindow) return "clock " + std::to_string(t - now);
        if (to.empty() ? !open : to != "=" + me) return to.empty() ? "the request does not say which server it is for (update the other server)" : "the request is for another server";
        std::lock_guard<std::mutex> g(mu_);
        for (auto it = seen_.begin(); it != seen_.end(); ) { if (it->second < now - 2 * kWindow) it = seen_.erase(it); else ++it; }
        if (seen_.count(once)) return "sent twice";
        seen_[once] = now;
        return "";
    }

private:
    std::mutex mu_;
    std::map<std::string, long long> seen_;
};

// ---- settings copies ----
// Encrypt-then-sign with keys derived from the group key; the key stream is
// HMAC-SHA256 in counter mode.
inline std::string seal(const std::string& key, const std::string& plain) {
    std::string kEnc = auth::hmac(key, "airproc copy enc"), kMac = auth::hmac(key, "airproc copy mac"), iv = auth::randomBytes(16), out = plain;
    for (size_t off = 0, ctr = 0; off < out.size(); off += 32, ++ctr) {
        std::string ks = auth::hmac(kEnc, iv + std::to_string(ctr));
        for (size_t i = 0; i < 32 && off + i < out.size(); ++i) out[off + i] = char(out[off + i] ^ ks[i]);
    }
    std::string msg = "APC1" + iv + out;
    return msg + auth::hmac(kMac, msg);
}
inline bool unseal(const std::string& key, const std::string& sealed, std::string& plain) {
    if (sealed.size() < 4 + 16 + 32 || sealed.compare(0, 4, "APC1") != 0) return false;
    std::string kEnc = auth::hmac(key, "airproc copy enc"), kMac = auth::hmac(key, "airproc copy mac");
    std::string msg = sealed.substr(0, sealed.size() - 32);
    if (!auth::sameBytes(sealed.substr(sealed.size() - 32), auth::hmac(kMac, msg))) return false;
    std::string iv = msg.substr(4, 16);
    plain = msg.substr(20);
    for (size_t off = 0, ctr = 0; off < plain.size(); off += 32, ++ctr) {
        std::string ks = auth::hmac(kEnc, iv + std::to_string(ctr));
        for (size_t i = 0; i < 32 && off + i < plain.size(); ++i) plain[off + i] = char(plain[off + i] ^ ks[i]);
    }
    return true;
}

// A handful of small files in one string.
typedef std::vector<std::pair<std::string, std::string>> Files;
inline std::string pack(const Files& files) {
    std::string o = "AIRPROC-COPY 1\n";
    for (const auto& f : files) o += f.first + "\n" + std::to_string(f.second.size()) + "\n" + f.second + "\n";
    return o;
}
// A name that can only land inside the folder it is unpacked into.
inline bool safeName(const std::string& n) {
    if (n.empty() || n.size() > 200 || n[0] == '/' || n[0] == '.' || n.find("..") != std::string::npos) return false;
    int slashes = 0;
    for (char c : n) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u < 32 || c == '\\' || c == ':') return false;
        if (c == '/') ++slashes;
    }
    return slashes <= 1;
}
inline bool unpack(const std::string& text, Files& files) {
    size_t pos = text.find('\n');
    if (pos == std::string::npos || text.compare(0, pos, "AIRPROC-COPY 1") != 0) return false;
    ++pos;
    while (pos < text.size()) {
        size_t a = text.find('\n', pos);
        if (a == std::string::npos) return false;
        size_t b = text.find('\n', a + 1);
        if (b == std::string::npos) return false;
        std::string name = text.substr(pos, a - pos);
        size_t len = size_t(std::strtoull(text.substr(a + 1, b - a - 1).c_str(), nullptr, 10));
        if (!safeName(name) || len > text.size() || b + 1 + len + 1 > text.size()) return false;    // (a huge length must not wrap the sum)
        files.push_back({name, text.substr(b + 1, len)});
        pos = b + 1 + len + 1;
    }
    return true;
}

// The value of a simple field in one of our own JSON answers: "name":"x" or "n":12.
inline std::string jsonField(const std::string& j, const std::string& name, size_t from = 0) {
    size_t at = j.find("\"" + name + "\":", from);
    if (at == std::string::npos) return "";
    size_t b = at + name.size() + 3;
    if (b >= j.size()) return "";
    if (j[b] != '"') { size_t e = j.find_first_of(",}]", b); return j.substr(b, e == std::string::npos ? std::string::npos : e - b); }
    std::string o;
    for (size_t i = b + 1; i < j.size() && j[i] != '"'; ++i) {
        if (j[i] == '\\' && i + 1 < j.size()) { ++i; o += j[i] == 'n' ? '\n' : j[i]; }
        else o += j[i];
    }
    return o;
}

} // namespace cluster
