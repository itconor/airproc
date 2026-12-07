// Login for the tuning page.
//
// A browser on the computer AirProc runs on never has to log in.  Anything
// else must: a password is set on the page, kept in access.txt as a salted
// PBKDF2-HMAC-SHA256 hash (never the password itself), and a successful
// login gets a random session cookie.  Wrong passwords are slowed down per
// address.  There is no TLS here: on a network you do not trust, put the
// page behind a VPN or an https reverse proxy.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <string>

namespace auth {

struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char buf[64];
    uint64_t len = 0;
    size_t fill = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const unsigned char* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void add(const void* data, size_t n) {
        const unsigned char* p = static_cast<const unsigned char*>(data);
        len += n;
        while (n) {
            size_t take = 64 - fill < n ? 64 - fill : n;
            std::memcpy(buf + fill, p, take);
            fill += take; p += take; n -= take;
            if (fill == 64) { block(buf); fill = 0; }
        }
    }
    void finish(unsigned char out[32]) {
        uint64_t bits = len * 8;
        unsigned char pad = 0x80;
        add(&pad, 1);
        pad = 0;
        while (fill != 56) add(&pad, 1);
        unsigned char lb[8];
        for (int i = 0; i < 8; ++i) lb[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        add(lb, 8);
        for (int i = 0; i < 8; ++i) { out[4 * i] = static_cast<unsigned char>(h[i] >> 24); out[4 * i + 1] = static_cast<unsigned char>(h[i] >> 16); out[4 * i + 2] = static_cast<unsigned char>(h[i] >> 8); out[4 * i + 3] = static_cast<unsigned char>(h[i]); }
    }
};

inline std::string sha256(const std::string& s) {
    Sha256 c;
    unsigned char o[32];
    c.add(s.data(), s.size());
    c.finish(o);
    return std::string(reinterpret_cast<char*>(o), 32);
}
inline std::string hmac(const std::string& key, const std::string& msg) {
    std::string k = key.size() > 64 ? sha256(key) : key;
    k.resize(64, '\0');
    std::string ip(64, '\0'), op(64, '\0');
    for (int i = 0; i < 64; ++i) { ip[size_t(i)] = char(k[size_t(i)] ^ 0x36); op[size_t(i)] = char(k[size_t(i)] ^ 0x5c); }
    return sha256(op + sha256(ip + msg));
}
// One 32-byte block is all that is needed.
inline std::string pbkdf2(const std::string& password, const std::string& salt, int iterations) {
    std::string u = hmac(password, salt + std::string("\0\0\0\1", 4)), out = u;
    for (int i = 1; i < iterations; ++i) {
        u = hmac(password, u);
        for (size_t j = 0; j < 32; ++j) out[j] = char(out[j] ^ u[j]);
    }
    return out;
}
inline std::string hex(const std::string& in) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : in) { o += d[c >> 4]; o += d[c & 15]; }
    return o;
}
inline std::string unhex(const std::string& in) {
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0; };
    std::string o;
    for (size_t i = 0; i + 1 < in.size(); i += 2) o += char(v(in[i]) * 16 + v(in[i + 1]));
    return o;
}
inline std::string randomBytes(size_t n) {
    static std::mutex mu;
    static std::random_device rd;                 // the system's own generator on macOS, Windows and Linux
    std::lock_guard<std::mutex> g(mu);
    std::string o;
    while (o.size() < n) { unsigned v = rd(); o.append(reinterpret_cast<const char*>(&v), sizeof v); }
    o.resize(n);
    return o;
}
// Same time whatever the contents.
inline bool sameBytes(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char d = 0;
    for (size_t i = 0; i < a.size(); ++i) d |= static_cast<unsigned char>(a[i] ^ b[i]);
    return d == 0;
}

class Access {
public:
    static constexpr int kIterations = 100000;
    static constexpr int kMinLength = 8;
    static constexpr int kViewer = 1, kEngineer = 2;

    void open(const std::string& dir) {
        std::lock_guard<std::mutex> g(mu_);
        file_ = dir + "/access.txt";
        std::ifstream f(file_, std::ios::binary);
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "network") network_ = v == "1";
            else if (k == "salt") salt_ = unhex(v);
            else if (k == "hash") hash_ = unhex(v);
            else if (k == "iterations") iters_ = std::atoi(v.c_str());
            else if (k == "vsalt") vsalt_ = unhex(v);
            else if (k == "vhash") vhash_ = unhex(v);
        }
        if (vsalt_.empty() || vhash_.size() != 32) { vsalt_.clear(); vhash_.clear(); }
        if (salt_.empty() || hash_.size() != 32 || iters_ < 1000) { salt_.clear(); hash_.clear(); iters_ = kIterations; network_ = false; }
    }
    bool passwordSet() { std::lock_guard<std::mutex> g(mu_); return !hash_.empty(); }
    bool network() { std::lock_guard<std::mutex> g(mu_); return network_ && !hash_.empty(); }

    bool check(const std::string& password) {
        std::string salt, hash;
        int iters;
        { std::lock_guard<std::mutex> g(mu_); salt = salt_; hash = hash_; iters = iters_; }
        if (hash.empty() || password.empty() || password.size() > 256) return false;
        return sameBytes(pbkdf2(password, salt, iters), hash);         // slow on purpose, so not under the lock
    }
    // 2 = the engineer's password, 1 = the view-only password, 0 = neither.
    int role(const std::string& password) {
        if (check(password)) return kEngineer;
        std::string salt, hash;
        int iters;
        { std::lock_guard<std::mutex> g(mu_); salt = vsalt_; hash = vhash_; iters = iters_; }
        if (hash.empty() || password.empty() || password.size() > 256) return 0;
        return sameBytes(pbkdf2(password, salt, iters), hash) ? kViewer : 0;
    }
    bool viewerSet() { std::lock_guard<std::mutex> g(mu_); return !vhash_.empty(); }
    // An empty password takes the view-only login away.  Either way everyone using it is logged out.
    bool setViewerPassword(const std::string& password) {
        std::string salt, hash;
        int iters;
        { std::lock_guard<std::mutex> g(mu_); iters = iters_; }
        if (!password.empty()) { salt = randomBytes(16); hash = pbkdf2(password, salt, iters); }
        std::lock_guard<std::mutex> g(mu_);
        vsalt_ = salt; vhash_ = hash;
        for (auto it = sessions_.begin(); it != sessions_.end();) it = it->second.role == kViewer ? sessions_.erase(it) : std::next(it);
        return save();
    }
    bool setPassword(const std::string& password) {
        std::string salt = randomBytes(16), hash = pbkdf2(password, salt, kIterations);
        std::lock_guard<std::mutex> g(mu_);
        salt_ = salt; hash_ = hash; iters_ = kIterations;
        sessions_.clear();
        basicOk_.clear();
        return save();
    }
    bool setNetwork(bool on) { std::lock_guard<std::mutex> g(mu_); network_ = on; return save(); }

    std::string newSession(int role = kEngineer) {
        std::string t = hex(randomBytes(32));
        std::lock_guard<std::mutex> g(mu_);
        if (sessions_.size() >= 64) sessions_.erase(sessions_.begin());
        sessions_[t] = Sess{std::chrono::steady_clock::now() + std::chrono::hours(24 * 7), role};
        return t;
    }
    // 0 = not logged in, otherwise kViewer or kEngineer.
    int sessionRole(const std::string& token) {
        if (token.size() != 64) return 0;
        std::lock_guard<std::mutex> g(mu_);
        auto it = sessions_.find(token);
        if (it == sessions_.end()) return 0;
        if (it->second.until < std::chrono::steady_clock::now()) { sessions_.erase(it); return 0; }
        return it->second.role;
    }
    bool sessionOk(const std::string& token) { return sessionRole(token) > 0; }
    void dropSession(const std::string& token) { std::lock_guard<std::mutex> g(mu_); sessions_.erase(token); }

    // For programs that cannot log in with a cookie (a playout system sending
    // now-playing text): the password as HTTP Basic, any user name.  A header
    // that has been checked once is remembered so that each request is quick.
    bool basicOk(const std::string& header, const std::string& password) {
        std::string key = sha256(header);
        { std::lock_guard<std::mutex> g(mu_); if (basicOk_ == key) return true; }
        if (!check(password)) return false;
        std::lock_guard<std::mutex> g(mu_);
        basicOk_ = key;
        return true;
    }

    // Wrong passwords: five in a row from one address, then a minute's wait that each further one renews.
    int lockedFor(const std::string& peer) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = fails_.find(peer);
        if (it == fails_.end() || it->second.count < 5) return 0;
        auto left = std::chrono::duration_cast<std::chrono::seconds>(it->second.until - std::chrono::steady_clock::now()).count();
        if (left <= 0) { fails_.erase(it); return 0; }
        return int(left);
    }
    void failed(const std::string& peer) {
        std::lock_guard<std::mutex> g(mu_);
        if (fails_.size() > 2000) fails_.clear();
        Fail& f = fails_[peer];
        ++f.count;
        f.until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    }
    void succeeded(const std::string& peer) { std::lock_guard<std::mutex> g(mu_); fails_.erase(peer); }

private:
    bool save() {
        std::string tmp = file_ + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return false;
            f << "network=" << (network_ ? 1 : 0) << "\nsalt=" << hex(salt_) << "\nhash=" << hex(hash_) << "\niterations=" << iters_ << "\n";
            if (!vhash_.empty()) f << "vsalt=" << hex(vsalt_) << "\nvhash=" << hex(vhash_) << "\n";
            if (!f) return false;
        }
        std::error_code ec;
        std::filesystem::rename(std::filesystem::path(tmp), std::filesystem::path(file_), ec);
        return !ec;
    }
    struct Fail { int count = 0; std::chrono::steady_clock::time_point until; };
    std::mutex mu_;
    struct Sess { std::chrono::steady_clock::time_point until; int role = kEngineer; };
    std::string file_, salt_, hash_, basicOk_, vsalt_, vhash_;
    int iters_ = kIterations;
    bool network_ = false;
    std::map<std::string, Sess> sessions_;
    std::map<std::string, Fail> fails_;
};

} // namespace auth
