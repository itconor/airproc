// PTP follower (IEEE 1588-2008, the clock AES67 uses).
//
// Listens to the grandmaster on the network and works out how its clock
// relates to this computer's own monotonic clock: an offset and a rate.
// Nothing on this computer is adjusted; the AES67 sender asks this object
// what the grandmaster's time is and stamps and paces its packets from that.
//
// Timestamps are taken in software, so each one is late by however long the
// packet sat in a queue.  The least-delayed Sync of every second is kept and
// a straight line is fitted through the last minute of those, which
// brings the error down to tens of microseconds on a quiet network.  The
// path delay is measured with Delay_Req when the grandmaster answers them.
//
// This is a follower only.  It never announces itself as a clock.
#pragma once
#include "http.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

class PtpClock {
public:
    PtpClock(std::string iface, int domain, std::string group = "224.0.1.129", int eventPort = 319)
        : iface_(std::move(iface)), group_(std::move(group)), domain_(domain), eventPort_(eventPort) {}
    ~PtpClock() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        for (sock_t s : {ev_, gen_, tx_}) if (s != kBadSock) closeSock(s);
    }

    static int64_t localNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    bool start(std::string& err) {
        netInit();
        ev_ = open(eventPort_, err);
        if (ev_ == kBadSock) return false;
        gen_ = open(eventPort_ + 1, err);
        if (gen_ == kBadSock) return false;
        tx_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (tx_ != kBadSock) {
            unsigned char ttl = 1;
            ::setsockopt(tx_, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
            if (!iface_.empty()) { in_addr a = addr(iface_); ::setsockopt(tx_, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&a), sizeof a); }
        }
        // our identity for Delay_Req: random, marked as not derived from a MAC address
        uint64_t seed = uint64_t(localNs()) * 6364136223846793005ULL + 1442695040888963407ULL;
        for (int i = 0; i < 8; ++i) { seed = seed * 6364136223846793005ULL + 1442695040888963407ULL; self_[i] = static_cast<unsigned char>(seed >> 56); }
        self_[3] = 0xFF; self_[4] = 0xFE;
        thread_ = std::thread([this] { run(); });
        return true;
    }

    // True once a grandmaster has been followed; stays true through a loss
    // (the last known rate carries on) until another one is found.
    bool valid() const { return valid_.load(); }
    // Changes whenever the relation was started afresh (new grandmaster, clock step).
    unsigned generation() const { return gen_no_.load(); }

    bool toMaster(int64_t local, int64_t& master) {
        std::lock_guard<std::mutex> g(mu_);
        if (!valid_) return false;
        master = local + y0_ + int64_t(std::llround(slope_ * double(local - x0_))) + delay_;
        return true;
    }
    bool toLocal(int64_t master, int64_t& local) {
        std::lock_guard<std::mutex> g(mu_);
        if (!valid_) return false;
        // master = local + y0 + slope*(local - x0) + delay
        double l = double(master - y0_ - delay_ - x0_) / (1.0 + slope_);
        local = x0_ + int64_t(std::llround(l));
        return true;
    }

    struct Status { bool locked, valid; std::string grandmaster; int domain; double ratePpm, jitterUs, delayUs; bool delayMeasured; };
    Status status() {
        std::lock_guard<std::mutex> g(mu_);
        bool locked = valid_ && localNs() - lastSync_ < 3000000000LL && pts_.size() >= kMinPoints;
        return {locked, valid_.load(), gm_, domain_, slope_ * 1e6, jitterNs_ / 1000.0, double(delay_) / 1000.0, delayMeasured_};
    }
    std::string grandmaster() { std::lock_guard<std::mutex> g(mu_); return gm_; }
    int domain() const { return domain_; }

private:
    static constexpr size_t kMinPoints = 4, kMaxPoints = 60;

    static in_addr addr(const std::string& ip) {
        in_addr a{};
        if (ip.empty() || ::inet_pton(AF_INET, ip.c_str(), &a) != 1) a.s_addr = htonl(INADDR_ANY);
        return a;
    }
    sock_t open(int port, std::string& err) {
        sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == kBadSock) { err = "cannot make a network socket"; return s; }
        int one = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#ifdef SO_REUSEPORT
        ::setsockopt(s, SOL_SOCKET, SO_REUSEPORT, reinterpret_cast<const char*>(&one), sizeof one);
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(port));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
        a.sin_addr = addr(group_);
#endif
        bool bound = ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (!bound) {                                    // macOS lets an ordinary user take a low port only on "any address"
            a.sin_addr.s_addr = htonl(INADDR_ANY);
            bound = ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        }
        if (!bound) {
            err = "PTP: cannot listen on UDP port " + std::to_string(port) + (port < 1024 ? " (on Linux this needs root, or: setcap cap_net_bind_service+ep airproc)" : "");
            closeSock(s);
            return kBadSock;
        }
        ip_mreq m{};
        m.imr_multiaddr = addr(group_);
        m.imr_interface = addr(iface_);
        if (::setsockopt(s, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&m), sizeof m) != 0) {
            err = "PTP: cannot join " + group_ + (iface_.empty() ? " (try --net-interface)" : " on " + iface_);
            closeSock(s);
            return kBadSock;
        }
        return s;
    }

    static int64_t stamp(const unsigned char* p) {       // 6 bytes of seconds, 4 of nanoseconds
        int64_t s = 0;
        for (int i = 0; i < 6; ++i) s = (s << 8) | p[i];
        uint32_t ns = (uint32_t(p[6]) << 24) | (uint32_t(p[7]) << 16) | (uint32_t(p[8]) << 8) | p[9];
        return s * 1000000000LL + ns;
    }
    static int64_t correction(const unsigned char* p) {  // nanoseconds, scaled by 65536
        int64_t c = 0;
        for (int i = 0; i < 8; ++i) c = (c << 8) | p[8 + i];
        return c >> 16;
    }
    static std::string idText(const unsigned char* p) {
        char b[32];
        std::snprintf(b, sizeof b, "%02X-%02X-%02X-%02X-%02X-%02X-%02X-%02X", p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        return b;
    }

    void reset() {                                       // mu_ held
        pts_.clear();
        haveBucket_ = false;
        delays_.clear();
        delay_ = 0;
        delayMeasured_ = false;
        badRun_ = 0;
        ++gen_no_;
    }

    // One Sync: master time t1 at local time t2.
    void sample(int64_t t1, int64_t t2) {
        std::lock_guard<std::mutex> g(mu_);
        lastSync_ = t2;
        int64_t y = t1 - t2;                             // offset minus path delay minus queueing
        if (pts_.size() >= kMinPoints) {
            int64_t want = y0_ + int64_t(std::llround(slope_ * double(t2 - x0_)));
            if (std::llabs(y - want) > 2000000) {        // 2 ms away from the line
                if (y < want) { if (++badRun_ < 40) return; }   // late packet; a long run of them means the clock stepped
                else if (++badRun_ < 8) return;
                reset();
            } else badRun_ = 0;
        }
        int64_t bucket = t2 / 1000000000LL;
        if (!haveBucket_ || bucket != bucket_) {
            if (haveBucket_) { pts_.push_back({bx_, by_}); if (pts_.size() > kMaxPoints) pts_.pop_front(); fit(); }
            haveBucket_ = true; bucket_ = bucket; bx_ = t2; by_ = y;
        } else if (y > by_) { bx_ = t2; by_ = y; }      // least-delayed Sync of this second
    }

    void fit() {                                         // mu_ held
        size_t n = pts_.size();
        if (n < kMinPoints) return;
        int64_t xr = pts_.back().x, yr = pts_.back().y;
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (const Pt& p : pts_) { double x = double(p.x - xr), y = double(p.y - yr); sx += x; sy += y; sxx += x * x; sxy += x * y; }
        double den = double(n) * sxx - sx * sx;
        if (den <= 0) return;
        double m = (double(n) * sxy - sx * sy) / den, b = (sy - m * sx) / double(n);
        if (std::fabs(m) > 0.002) return;                // 2000 ppm: not a clock, a fault
        double res = 0;
        for (const Pt& p : pts_) { double e = double(p.y - yr) - (b + m * double(p.x - xr)); res += e * e; }
        jitterNs_ = std::sqrt(res / double(n));
        x0_ = xr; y0_ = yr + int64_t(std::llround(b)); slope_ = m;
        if (!valid_) { std::printf("PTP: following grandmaster %s, domain %d\n", gm_.c_str(), domain_); std::fflush(stdout); }
        valid_ = true;
    }

    void run() {
        unsigned char pkt[512];
        unsigned char master[10] = {0};
        bool haveMaster = false;
        int pendingSeq = -1;
        int64_t pendingT2 = 0, pendingCorr = 0;
        uint16_t reqSeq = 0;
        int64_t reqT3 = 0, nextReq = localNs() + 2000000000LL;
        bool reqOpen = false;
        while (!stop_) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(ev_, &set);
            FD_SET(gen_, &set);
            timeval tv{0, 100000};
            int nf = int((ev_ > gen_ ? ev_ : gen_) + 1);
            int ready = ::select(nf, &set, nullptr, nullptr, &tv);
            int64_t now = localNs();
            for (sock_t s : {ev_, gen_}) {
                if (ready <= 0 || !FD_ISSET(s, &set)) continue;
                io_t got = ::recv(s, reinterpret_cast<char*>(pkt), int(sizeof pkt), 0);
                if (got < 44 || (pkt[1] & 0x0F) != 2 || pkt[4] != static_cast<unsigned char>(domain_)) continue;
                int type = pkt[0] & 0x0F, seq = (pkt[30] << 8) | pkt[31];
                const unsigned char* src = pkt + 20;
                if (type == 0x0B && got >= 64) {         // Announce
                    std::lock_guard<std::mutex> g(mu_);
                    if (!haveMaster || std::memcmp(src, master, 10) == 0) gm_ = idText(pkt + 53);
                } else if (type == 0) {                  // Sync
                    if (!haveMaster || std::memcmp(src, master, 10) != 0) {
                        std::lock_guard<std::mutex> g(mu_);
                        if (haveMaster && now - lastSync_ < 3000000000LL) continue;   // another clock while ours is alive
                        std::memcpy(master, src, 10);
                        haveMaster = true;
                        if (gm_.empty()) gm_ = idText(src);
                        reset();
                    }
                    if (pkt[6] & 0x02) { pendingSeq = seq; pendingT2 = now; pendingCorr = correction(pkt); }   // two-step: time follows
                    else sample(stamp(pkt + 34) + correction(pkt), now);
                } else if (type == 8) {                  // Follow_Up
                    if (haveMaster && std::memcmp(src, master, 10) == 0 && seq == pendingSeq) {
                        sample(stamp(pkt + 34) + correction(pkt) + pendingCorr, pendingT2);
                        pendingSeq = -1;
                    }
                } else if (type == 9 && got >= 54) {     // Delay_Resp
                    if (reqOpen && std::memcmp(pkt + 44, self_, 8) == 0 && seq == reqSeq) {
                        reqOpen = false;
                        std::lock_guard<std::mutex> g(mu_);
                        if (pts_.size() >= kMinPoints) {
                            int64_t t4 = stamp(pkt + 34) - correction(pkt);
                            int64_t yfit = y0_ + int64_t(std::llround(slope_ * double(reqT3 - x0_)));
                            int64_t d = ((t4 - reqT3) - yfit) / 2;
                            if (d >= -200000 && d < 5000000) {            // believable on a LAN
                                delays_.push_back(d < 0 ? 0 : d);
                                if (delays_.size() > 16) delays_.pop_front();
                                int64_t best = delays_.front();
                                for (int64_t v : delays_) if (v < best) best = v;
                                delay_ = best;
                                delayMeasured_ = true;
                            }
                        }
                    }
                }
            }
            if (haveMaster && tx_ != kBadSock && now >= nextReq) {      // ask for the path delay about once a second
                unsigned char rq[44] = {0};
                rq[0] = 1; rq[1] = 2; rq[3] = 44; rq[4] = static_cast<unsigned char>(domain_);
                std::memcpy(rq + 20, self_, 8); rq[29] = 1;
                ++reqSeq;
                rq[30] = static_cast<unsigned char>(reqSeq >> 8); rq[31] = static_cast<unsigned char>(reqSeq);
                rq[32] = 1; rq[33] = 0x7F;
                sockaddr_in to{};
                to.sin_family = AF_INET;
                to.sin_port = htons(uint16_t(eventPort_));
                to.sin_addr = addr(group_);
                reqT3 = localNs();
                ::sendto(tx_, reinterpret_cast<const char*>(rq), sizeof rq, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
                reqOpen = true;
                nextReq = now + 1000000000LL + int64_t(reqSeq % 7) * 30000000LL;
            }
        }
    }

    struct Pt { int64_t x, y; };
    std::string iface_, group_;
    int domain_, eventPort_;
    sock_t ev_ = kBadSock, gen_ = kBadSock, tx_ = kBadSock;
    unsigned char self_[8] = {0};
    std::thread thread_;
    std::atomic<bool> stop_{false}, valid_{false};
    std::atomic<unsigned> gen_no_{0};
    std::mutex mu_;
    std::deque<Pt> pts_;
    std::deque<int64_t> delays_;
    bool haveBucket_ = false, delayMeasured_ = false;
    int64_t bucket_ = 0, bx_ = 0, by_ = 0;
    int64_t x0_ = 0, y0_ = 0, delay_ = 0, lastSync_ = 0;
    double slope_ = 0, jitterNs_ = 0;
    int badRun_ = 0;
    std::string gm_;
};
