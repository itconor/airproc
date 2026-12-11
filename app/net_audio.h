// Audio over the network: AES67 and Livewire, in and out.
//
// Both are RTP carrying uncompressed big-endian PCM at 48 kHz.  An AES67
// stream is usually 24-bit stereo in 1 ms packets; a Livewire channel number
// maps to the multicast group 239.192.<high byte>.<low byte>, port 5004.
//
//   aes67:<address>[:port]      for example aes67:239.69.83.1:5004
//   livewire:<channel>          for example livewire:1234
//   optional endings:  /l16  force 16-bit,  /l24  force 24-bit,  /ch<n>  channels in the stream
//
// A unicast address also works: the receiver then just listens on the port.
//
// The receiver follows the sender's packet rate and slips a few milliseconds
// when its ring drifts.  The sender is locked to a PTP grandmaster when one
// is being followed (see ptp.h): packet timestamps are the grandmaster's time
// in samples and packets leave at that rate.  Without PTP it runs from this
// computer's clock, which equipment that insists on PTP will not accept.
// Either way the audio is resampled by a few parts per million so that the
// processing loop's clock (a sound card, usually) and the stream's clock
// never drift apart.
#pragma once
#include "http.h"
#include "ptp.h"
#include "ring.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <iphlpapi.h>
#include <timeapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#endif

struct NetSpec {
    std::string ip;
    int port = 5004;
    bool livewire = false;
    int channel = 0;            // Livewire channel number
    int forceBytes = 0;         // 2 or 3 when given
    int forceCh = 0;
    std::string label;          // "AES67 239.69.83.1:5004" or "Livewire 1234"

    static bool isNet(const std::string& s) { return s.compare(0, 6, "aes67:") == 0 || s.compare(0, 9, "livewire:") == 0; }
    bool multicast() const { int a = std::atoi(ip.c_str()); return a >= 224 && a <= 239; }

    static bool parse(const std::string& in, NetSpec& o, std::string& err) {
        std::string s = in;
        for (size_t slash; (slash = s.rfind('/')) != std::string::npos; s.erase(slash)) {
            std::string opt = s.substr(slash + 1);
            for (char& c : opt) c = char(std::tolower(static_cast<unsigned char>(c)));
            if (opt == "l16") o.forceBytes = 2;
            else if (opt == "l24") o.forceBytes = 3;
            else if (opt.compare(0, 2, "ch") == 0 && std::atoi(opt.c_str() + 2) >= 1 && std::atoi(opt.c_str() + 2) <= 16) o.forceCh = std::atoi(opt.c_str() + 2);
            else { err = "unknown option /" + opt + " in " + in + " (use /l16, /l24 or /ch<n>)"; return false; }
        }
        if (s.compare(0, 9, "livewire:") == 0) {
            int ch = std::atoi(s.c_str() + 9);
            if (ch < 1 || ch > 32767) { err = "Livewire channel must be 1 to 32767: " + in; return false; }
            o.livewire = true;
            o.channel = ch;
            o.ip = "239.192." + std::to_string((ch >> 8) & 0xFF) + "." + std::to_string(ch & 0xFF);
            o.port = 5004;
            o.label = "Livewire " + std::to_string(ch);
            return true;
        }
        std::string rest = s.substr(6);
        size_t colon = rest.rfind(':');
        if (colon != std::string::npos) { o.port = std::atoi(rest.c_str() + colon + 1); rest.erase(colon); }
        in_addr a;
        if (::inet_pton(AF_INET, rest.c_str(), &a) != 1 || o.port < 1 || o.port > 65535) { err = "expected aes67:<ip address>[:port], got " + in; return false; }
        o.ip = rest;
        o.label = "AES67 " + rest + ":" + std::to_string(o.port);
        return true;
    }
};

namespace netaudio {

inline bool setOpt(sock_t s, int level, int name, int value) {
    return ::setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value) == 0;
}
inline in_addr addrOf(const std::string& ip) {
    in_addr a{};
    if (ip.empty() || ::inet_pton(AF_INET, ip.c_str(), &a) != 1) a.s_addr = htonl(INADDR_ANY);
    return a;
}

// This computer's IPv4 interfaces that are up, for picking the one on the
// audio network (which is often not the one the page is reached on).
struct Iface { std::string name, addr; };
inline std::vector<Iface> interfaces() {
    std::vector<Iface> out;
#ifdef _WIN32
    ULONG len = 16384;
    std::vector<unsigned char> buf;
    for (int tries = 0; tries < 3; ++tries) {
        buf.resize(len);
        ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                       reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &len);
        if (r == ERROR_BUFFER_OVERFLOW) continue;
        if (r != NO_ERROR) return out;
        for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            char name[256] = "";
            WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, name, sizeof name, nullptr, nullptr);
            for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
                if (u->Address.lpSockaddr->sa_family != AF_INET) continue;
                char b[32] = "";
                ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr, b, sizeof b);
                out.push_back({name, b});
            }
        }
        break;
    }
#else
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return out;
    for (ifaddrs* i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        char b[32] = "";
        ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(i->ifa_addr)->sin_addr, b, sizeof b);
        out.push_back({i->ifa_name ? i->ifa_name : "", b});
    }
    ::freeifaddrs(list);
#endif
    return out;
}

// What a payload of this size holds.  Sizes are those used by Livewire and
// AES67 senders; anything else is worked out from what divides evenly.
struct Format { int bytes = 3, ch = 2; std::string name; };
inline Format detect(size_t psz, int pt) {
    auto ms = [](double frames) { char b[24]; std::snprintf(b, sizeof b, "%.3g ms", frames / 48.0); return std::string(b); };
    if (pt == 10) return {2, 2, "16-bit stereo, " + ms(double(psz) / 4)};
    if (pt == 11) return {2, 1, "16-bit mono, " + ms(double(psz) / 2)};
    switch (psz) {
        case 72:   return {3, 2, "Livewire live stereo, 0.25 ms"};
        case 144:  return {3, 2, "24-bit stereo, 0.5 ms"};
        case 288:  return {3, 2, "AES67 24-bit stereo, 1 ms"};
        case 1440: return {3, 2, "Livewire standard stereo, 5 ms"};
        case 576:  return {3, 4, "24-bit, 4 channels, 1 ms"};
        case 864:  return {3, 6, "24-bit, 6 channels, 1 ms"};
        case 1152: return {3, 8, "24-bit, 8 channels, 1 ms"};
    }
    if (psz % 6 == 0) return {3, 2, "24-bit stereo, " + ms(double(psz) / 6)};
    if (psz % 4 == 0) return {2, 2, "16-bit stereo, " + ms(double(psz) / 4)};
    return {3, 2, "unknown"};
}

// The size alone can mislead: 192 bytes is 16-bit stereo in 1 ms or 24-bit
// stereo in 0.667 ms.  The RTP timestamp settles it, because it counts
// samples: the step from one packet to the next is the frames in a packet.
// False when the step does not fit the size (then the size guess stands).
inline bool fromStep(size_t psz, uint32_t frames, const Format& bySize, Format& f) {
    if (frames == 0 || frames > 2400 || psz % frames) return false;
    size_t per = psz / frames;                          // bytes in one frame, all channels
    if (per == size_t(bySize.bytes * bySize.ch)) { f = bySize; return true; }   // it agrees: keep the size's name
    if (per % 3 == 0 && per / 3 <= 16) f = {3, int(per / 3), ""};
    else if (per % 2 == 0 && per / 2 <= 16) f = {2, int(per / 2), ""};
    else return false;
    char b[80];
    std::snprintf(b, sizeof b, "%d-bit %s, %.3g ms", f.bytes * 8,
                  f.ch == 1 ? "mono" : f.ch == 2 ? "stereo" : (std::to_string(f.ch) + " channels").c_str(), double(frames) / 48.0);
    f.name = b;
    return true;
}

}  // namespace netaudio

// Receives one stream and hands it to the input router as 48 kHz stereo.
class RtpReceiver {
public:
    RtpReceiver(const NetSpec& spec, const std::string& iface) : spec_(spec), iface_(iface), ring_(48000) {}   // half a second

    bool start(std::string& err) {
        netInit();
        fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd_ == kBadSock) { err = "cannot make a network socket"; return false; }
        netaudio::setOpt(fd_, SOL_SOCKET, SO_REUSEADDR, 1);
#ifdef SO_REUSEPORT
        netaudio::setOpt(fd_, SOL_SOCKET, SO_REUSEPORT, 1);
#endif
        netaudio::setOpt(fd_, SOL_SOCKET, SO_RCVBUF, 1 << 20);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(spec_.port));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
        // Bound to the group itself, the socket only gets that group's packets.
        // (Windows refuses this bind and already filters by membership.)
        if (spec_.multicast()) a.sin_addr = netaudio::addrOf(spec_.ip);
#endif
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { err = "cannot listen on UDP port " + std::to_string(spec_.port) + " for " + spec_.label; return false; }
        if (spec_.multicast()) {
            ip_mreq m{};
            m.imr_multiaddr = netaudio::addrOf(spec_.ip);
            m.imr_interface = netaudio::addrOf(iface_);
            if (::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&m), sizeof m) != 0) {
                err = "cannot join " + spec_.ip + " for " + spec_.label + (iface_.empty() ? " (try --net-interface <this computer's address on the audio network>)" : " on interface " + iface_);
                return false;
            }
        }
#ifdef _WIN32
        DWORD tv = 1000;
#else
        timeval tv{1, 0};
#endif
        ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
        thread_ = std::thread([this] { run(); });
        return true;
    }
    ~RtpReceiver() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (fd_ != kBadSock) closeSock(fd_);
    }

    // n frames for the processing thread.  False (silence) while nothing is arriving.
    bool pull(float* l, float* r, size_t n) {
        size_t av = ring_.avail() / 2;
        if (!primed_) {
            if (av < n + 960) return false;               // 20 ms cushion before (re)starting
            primed_ = true;
        }
        if (av > 12000) { ring_.drop((av - 2400) * 2); ++slips_; }
        tmp_.resize(n * 2);
        if (!ring_.read(tmp_.data(), n * 2)) { primed_ = false; if (packets_.load() > 0) ++slips_; return false; }
        for (size_t i = 0; i < n; ++i) { l[i] = tmp_[2 * i]; r[i] = tmp_[2 * i + 1]; }
        return true;
    }

    const NetSpec& spec() const { return spec_; }
    struct Info { std::string name, format; long long packets, lost, slips; bool receiving; };
    // RTP timestamp of the newest packet and when it arrived (local clock, ns).
    void lastPacket(uint32_t& ts, int64_t& at) const { ts = lastTs_.load(); at = lastAt_.load(); }
    Info info() {
        std::lock_guard<std::mutex> g(mu_);
        auto now = std::chrono::steady_clock::now();
        return {spec_.label, format_, packets_.load(), lost_.load(), slips_.load(), packets_.load() > 0 && now - last_ < std::chrono::seconds(2)};
    }

private:
    void run() {
        std::vector<unsigned char> pkt(4096);
        std::vector<float> pcm;
        int lastSeq = -1;
        size_t lastSize = 0;
        int lastPt = -1;
        uint32_t stepSeen = 0;
        int stepRun = 0;
        bool byStep = false;
        netaudio::Format f;
        uint32_t ssrc = 0;
        auto lastGood = std::chrono::steady_clock::now() - std::chrono::hours(1);
        while (!stop_) {
            io_t got = ::recv(fd_, reinterpret_cast<char*>(pkt.data()), int(pkt.size()), 0);
            if (got <= 12) continue;                       // timeout or not RTP
            if ((pkt[0] >> 6) != 2) continue;
            size_t hdr = 12 + size_t(pkt[0] & 0x0F) * 4;
            if ((pkt[0] & 0x10) && size_t(got) >= hdr + 4) hdr += 4 + ((size_t(pkt[hdr + 2]) << 8) | pkt[hdr + 3]) * 4;
            if (size_t(got) <= hdr) continue;
            size_t psz = size_t(got) - hdr;
            if (pkt[0] & 0x20) {                           // padding: last byte says how much
                size_t pad = pkt[size_t(got) - 1];
                if (pad < psz) psz -= pad;
            }
            int pt = pkt[1] & 0x7F, seq = (pkt[2] << 8) | pkt[3];
            if (pt >= 72 && pt <= 76) continue;            // RTCP sharing the port
            // One sender at a time: another stream on the same address is
            // ignored until the one we follow has been gone for a second.
            uint32_t from = (uint32_t(pkt[8]) << 24) | (uint32_t(pkt[9]) << 16) | (uint32_t(pkt[10]) << 8) | pkt[11];
            auto now = std::chrono::steady_clock::now();
            if (from != ssrc) {
                if (now - lastGood < std::chrono::seconds(1)) continue;
                ssrc = from;
                lastSeq = -1;
                lastSize = 0;                              // a new sender: work its format out again
            }
            lastGood = now;
            const uint32_t ts = (uint32_t(pkt[4]) << 24) | (uint32_t(pkt[5]) << 16) | (uint32_t(pkt[6]) << 8) | pkt[7];
            uint32_t step = 0;                             // frames since the packet before, when it was the one before
            if (lastSeq >= 0) {
                int ahead = (seq - lastSeq) & 0xFFFF;
                if (ahead == 0 || ahead > 0xFC00) continue;    // a second copy or a late packet: already played past it
                if (ahead > 1 && ahead < 1000) lost_ += ahead - 1;
                if (ahead == 1) step = ts - lastTs_.load();
            }
            lastSeq = seq;
            lastTs_ = ts;
            lastAt_ = PtpClock::localNs();
            // The size gives a first guess at once; three timestamp steps that
            // agree confirm it or correct it (unless the address forces a format).
            bool fresh = psz != lastSize || pt != lastPt;
            if (fresh) { stepSeen = 0; stepRun = 0; byStep = false; }
            if (!fresh && !byStep && step && pt != 10 && pt != 11 && !spec_.forceBytes && !spec_.forceCh) {
                stepRun = step == stepSeen ? stepRun + 1 : 1;
                stepSeen = step;
                netaudio::Format g;
                if (stepRun >= 3 && netaudio::fromStep(psz, step, netaudio::detect(psz, pt), g)) {
                    byStep = true;
                    if (g.bytes != f.bytes || g.ch != f.ch) {
                        f = g;
                        { std::lock_guard<std::mutex> lk(mu_); format_ = f.name; }
                        std::printf("%s: the timestamps say %s, not what the packet size suggested (payload type %d, %zu bytes)\n", spec_.label.c_str(), f.name.c_str(), pt, psz);
                        std::fflush(stdout);
                    }
                }
            }
            if (fresh) {
                lastSize = psz; lastPt = pt;
                f = netaudio::detect(psz, pt);
                if (spec_.forceBytes) f.bytes = spec_.forceBytes;
                if (spec_.forceCh) f.ch = spec_.forceCh;
                if (spec_.forceBytes || spec_.forceCh) {
                    char b[64];
                    std::snprintf(b, sizeof b, "%d-bit, %d channel%s, %.3g ms", f.bytes * 8, f.ch, f.ch == 1 ? "" : "s", double(psz) / (f.bytes * f.ch) / 48.0);
                    f.name = b;
                }
                std::lock_guard<std::mutex> g(mu_);
                format_ = f.name;
                std::printf("%s: receiving %s (payload type %d, %zu bytes)\n", spec_.label.c_str(), f.name.c_str(), pt, psz);
                std::fflush(stdout);
            }
            const unsigned char* d = pkt.data() + hdr;
            size_t frames = psz / size_t(f.bytes * f.ch);
            pcm.resize(frames * 2);
            for (size_t i = 0; i < frames; ++i) {
                for (int c = 0; c < 2; ++c) {
                    const unsigned char* s = d + (i * size_t(f.ch) + size_t(c < f.ch ? c : 0)) * size_t(f.bytes);
                    float v;
                    if (f.bytes == 3) { int32_t x = (int32_t(s[0]) << 16) | (int32_t(s[1]) << 8) | s[2]; if (x & 0x800000) x -= 0x1000000; v = float(x) / 8388608.0f; }
                    else { int32_t x = (int32_t(s[0]) << 8) | s[1]; if (x & 0x8000) x -= 0x10000; v = float(x) / 32768.0f; }
                    pcm[2 * i + size_t(c)] = v;
                }
            }
            ring_.write(pcm.data(), pcm.size());           // full ring: the reader is not taking it, drop
            ++packets_;
            std::lock_guard<std::mutex> g(mu_);
            last_ = now;
        }
    }

    NetSpec spec_;
    std::string iface_;
    SampleRing ring_;
    sock_t fd_ = kBadSock;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    bool primed_ = false;
    std::vector<float> tmp_;
    std::atomic<long long> packets_{0}, lost_{0}, slips_{0};
    std::atomic<uint32_t> lastTs_{0};
    std::atomic<int64_t> lastAt_{0};
    std::mutex mu_;
    std::string format_ = "waiting for the stream";
    std::chrono::steady_clock::time_point last_{};
};

// Changes the sample rate by a tiny, slowly varying amount (a windowed-sinc
// interpolator, 48 taps).  Used to keep two clocks together without ever
// dropping or repeating audio.
class DriftResampler {
public:
    DriftResampler(unsigned ch) : ch_(ch) {
        static const std::vector<float> table = make();
        table_ = table.data();
    }
    // Frames of input that must be in the buffer to make n output frames at this ratio.
    size_t need(size_t n, double ratio) const { return size_t(pos_ + double(n) * ratio) + kTaps + 1; }
    size_t have() const { return buf_.size() / ch_; }
    void feed(const float* p, size_t frames) { buf_.insert(buf_.end(), p, p + frames * ch_); }
    // ratio = input frames used per output frame.
    void make(float* out, size_t n, double ratio) {
        for (size_t i = 0; i < n; ++i) {
            size_t base = size_t(pos_);
            double frac = pos_ - double(base), ph = frac * kPhases;
            size_t p0 = size_t(ph);
            float w = float(ph - double(p0));
            const float *c0 = table_ + p0 * kTaps, *c1 = c0 + kTaps;
            for (unsigned c = 0; c < ch_; ++c) {
                const float* x = buf_.data() + base * ch_ + c;
                float a = 0, b = 0;
                for (int t = 0; t < kTaps; ++t) { float v = x[size_t(t) * ch_]; a += v * c0[t]; b += v * c1[t]; }
                out[i * ch_ + c] = a + (b - a) * w;
            }
            pos_ += ratio;
        }
        size_t used = size_t(pos_);
        buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(used * ch_));
        pos_ -= double(used);
    }
    void clear() { buf_.clear(); pos_ = 0; }

private:
    static constexpr int kTaps = 48, kPhases = 512;
    static double bessel0(double x) { double s = 1, t = 1; for (int k = 1; k < 40; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; }
    static std::vector<float> make() {
        std::vector<float> t(size_t(kPhases + 1) * kTaps);
        const double beta = 9.0, pi = 3.14159265358979323846;
        for (int p = 0; p <= kPhases; ++p) {
            double frac = double(p) / kPhases, sum = 0;
            std::vector<double> c(kTaps);
            for (int k = 0; k < kTaps; ++k) {
                double x = double(k - (kTaps / 2 - 1)) - frac;          // distance from the wanted instant
                double w = 1 - (x / (kTaps / 2)) * (x / (kTaps / 2));
                double win = w <= 0 ? 0 : bessel0(beta * std::sqrt(w)) / bessel0(beta);
                c[size_t(k)] = (std::fabs(x) < 1e-9 ? 1.0 : std::sin(pi * x) / (pi * x)) * win;
                sum += c[size_t(k)];
            }
            for (int k = 0; k < kTaps; ++k) t[size_t(p) * kTaps + size_t(k)] = float(c[size_t(k)] / sum);
        }
        return t;
    }
    unsigned ch_;
    const float* table_;
    std::vector<float> buf_;
    double pos_ = 0;
};

// Sends one of the processed signals as 24-bit RTP.  AES67 addresses get
// 1 ms packets, Livewire channels the 5 ms "standard stream" size.
class RtpSender {
public:
    // rate/ch: 48000/2 for audio, 192000/1 for composite MPX.  ptp may be null.
    // bufferMs: how much audio is kept between the processing loop and the
    // wire, so a processing loop that is held up for less than that (a busy
    // computer, a virtual machine losing its CPU for a moment) does not cut the
    // stream.  It is also the delay this output adds.
    RtpSender(const NetSpec& spec, const std::string& iface, int source, const std::string& sourceName, unsigned rate, unsigned ch, int ttl, PtpClock* ptp = nullptr, int bufferMs = 150)
        : spec_(spec), iface_(iface), source_(source), sourceName_(sourceName), rate_(rate), ch_(ch), ttl_(ttl), ptp_(ptp),
          buf_(std::max(20, std::min(1000, bufferMs)) / 1000.0), ring_(size_t(double(rate) * ch * std::max(0.5, 4 * buf_))) {
        pktFrames_ = spec.livewire ? rate / 200 : rate / 1000;
    }

    bool start(std::string& err) {
        netInit();
        fd_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd_ == kBadSock) { err = "cannot make a network socket"; return false; }
        dest_.sin_family = AF_INET;
        dest_.sin_port = htons(uint16_t(spec_.port));
        dest_.sin_addr = netaudio::addrOf(spec_.ip);
        if (spec_.multicast()) {
            unsigned char ttl = static_cast<unsigned char>(ttl_);
            ::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char*>(&ttl), sizeof ttl);
            if (!iface_.empty()) {
                in_addr a = netaudio::addrOf(iface_);
                if (::setsockopt(fd_, IPPROTO_IP, IP_MULTICAST_IF, reinterpret_cast<const char*>(&a), sizeof a) != 0) { err = "cannot send on interface " + iface_; return false; }
            }
        }
        netaudio::setOpt(fd_, IPPROTO_IP, IP_TOS, 34 << 2);            // AF41, the AES67 media class; ignored where not allowed
        {   // which of our addresses the stream leaves from (for the announcement)
            sock_t probe = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            sockaddr_in me{};
            socklen_t len = sizeof me;
            if (probe != kBadSock) {
                if (::connect(probe, reinterpret_cast<sockaddr*>(&dest_), sizeof dest_) == 0 && ::getsockname(probe, reinterpret_cast<sockaddr*>(&me), &len) == 0) {
                    char b[32] = "";
                    ::inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
                    origin_ = b;
                }
                closeSock(probe);
            }
            if (!iface_.empty()) origin_ = iface_;
            if (origin_.empty()) origin_ = "0.0.0.0";
        }
        ssrc_ = uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()) * 2654435761u + uint32_t(spec_.port);
        thread_ = std::thread([this] { run(); });
        return true;
    }
    ~RtpSender() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
        if (fd_ != kBadSock) closeSock(fd_);
    }

    int source() const { return source_; }
    unsigned rate() const { return rate_; }
    unsigned channels() const { return ch_; }

    // Interleaved samples from the processing thread.
    void write(const float* p, size_t samples) {
        float m = peak_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < samples; ++i) { float v = std::fabs(p[i]); if (v > m) m = v; }
        peak_.store(m, std::memory_order_relaxed);
        int64_t now = PtpClock::localNs(), last = lastWrite_.exchange(now);
        if (last && now - last > maxWriteGap_.load(std::memory_order_relaxed)) maxWriteGap_.store(now - last, std::memory_order_relaxed);
        if (!ring_.write(p, samples)) { ++xruns_; slipNote("ring full, block dropped", 0, 0); }   // sender thread stalled
    }

    // Session description for receivers that want one typed or pasted in.
    std::string sdp() const {
        char b[700];
        int n = std::snprintf(b, sizeof b,
                      "v=0\r\no=- %u %u IN IP4 %s\r\ns=AirProc %s\r\nc=IN IP4 %s%s\r\nt=0 0\r\nm=audio %d RTP/AVP 96\r\n"
                      "a=rtpmap:96 L24/%u/%u\r\na=ptime:%g\r\na=recvonly\r\n",
                      ssrc_, sdpVersion_.load(), origin_.c_str(), sourceName_.c_str(), spec_.ip.c_str(), spec_.multicast() ? ("/" + std::to_string(ttl_)).c_str() : "",
                      spec_.port, rate_, ch_, 1000.0 * pktFrames_ / rate_);
        if (n < 0) n = 0;
        if (n >= int(sizeof b)) n = int(sizeof b) - 1;       // snprintf reports what it wanted to write, not what fitted
        std::string s(b, size_t(n));
        if (locked_.load() && ptp_) {
            // The timestamps are the grandmaster's time in samples, with no offset.
            s += "a=ts-refclk:ptp=IEEE1588-2008:" + ptp_->grandmaster() + ":" + std::to_string(ptp_->domain()) + "\r\na=mediaclk:direct=0\r\n";
        }
        return s;
    }

    struct Info { std::string device, source; long long xruns, packets; double peak, ppm; unsigned rate; bool ptp; };
    Info info() const { return {spec_.label, sourceName_, xruns_.load(), packets_.load(), double(peak_.exchange(0)), ppm_.load(), rate_, locked_.load()}; }
    long long xruns() const { return xruns_.load(); }

private:
    // Grandmaster time <-> sample count, without overflowing 64 bits.
    int64_t samplesAt(int64_t ns) const { return (ns / 1000000000LL) * int64_t(rate_) + (ns % 1000000000LL) * int64_t(rate_) / 1000000000LL; }
    int64_t nsAt(int64_t samples) const { return (samples / int64_t(rate_)) * 1000000000LL + (samples % int64_t(rate_)) * 1000000000LL / int64_t(rate_); }

    void run() {
#ifdef _WIN32
        timeBeginPeriod(1);                                           // 1 ms sleeps instead of 15 ms
#endif
        const size_t n = size_t(pktFrames_) * ch_;
        std::vector<float> pcm(n), in;
        std::vector<unsigned char> pkt(12 + n * 3);
        DriftResampler rs(ch_);
        uint16_t seq = 0;
        uint32_t ts = 0;
        int64_t sample = 0;                                           // first sample of the next packet on the grandmaster's timeline
        bool primed = false, onPtp = false;
        unsigned ptpGen = 0;
        // Fill control: hold buf_ between the processing loop and the wire.  The
        // level it settles at in its first two seconds becomes the level it holds.
        double target = buf_;
        const double high = std::max(0.200, 3 * buf_), burstMargin = std::max(0.025, buf_ / 2);
        int settle = 0;                                               // packets left of that measuring time
        double fillAvg = target, integ = 0, ratio = 1.0;
        // A held-up processing loop: the packets it missed go out as silence (one
        // slip), and the late audio, when it comes, is skipped for that long, so
        // the stream carries on where it should be with no second cut.
        bool dry = false;
        size_t owed = 0;                                              // frames sent as silence, still to skip
        int64_t dryEnd = 0;
        const double pktSecs = double(pktFrames_) / rate_;
        const int64_t stepNs = 1000000000LL * pktFrames_ / rate_;
        int64_t next = PtpClock::localNs(), nextAnnounce = next;
        const int64_t began = next;

        while (!stop_) {
            int64_t now = PtpClock::localNs();
            // ---- when the next packet leaves
            bool usePtp = ptp_ && ptp_->valid();
            if (usePtp) {
                int64_t mnow = 0, due = 0;
                ptp_->toMaster(now, mnow);
                if (!onPtp || ptp_->generation() != ptpGen || !ptp_->toLocal(nsAt(sample), due) || due < now - 100000000LL || due > now + 100000000LL) {
                    sample = (samplesAt(mnow) / int64_t(pktFrames_) + 1) * int64_t(pktFrames_);       // (re)join the grandmaster's timeline
                    ptpGen = ptp_->generation();
                    ptp_->toLocal(nsAt(sample), due);
                    if (!onPtp) { onPtp = true; locked_ = true; ++sdpVersion_; nextAnnounce = now; }
                }
                next = due;
                ts = uint32_t(uint64_t(sample));
            } else {
                if (onPtp) { onPtp = false; locked_ = false; ++sdpVersion_; nextAnnounce = now; next = now; }
                next += stepNs;
                if (next < now - 100000000LL) next = now;             // stalled: do not send a burst to catch up
            }
            if (spec_.multicast() && now >= nextAnnounce) { announce(); nextAnnounce = now + 30000000000LL; }
            if (next > now) std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(next))));
            {   // how late this packet leaves, for the slip notes
                int64_t late = PtpClock::localNs() - next;
                if (late > maxSendLate_.load(std::memory_order_relaxed)) maxSendLate_.store(late, std::memory_order_relaxed);
            }

            // ---- audio for it, resampled so the ring neither empties nor fills
            double fill = (double(ring_.avail() / ch_) + double(rs.have())) / rate_;
            if (!primed && fill >= target + pktSecs) {                // start from the target exactly, so there is nothing to correct
                size_t extra = size_t((fill - target - pktSecs) * rate_);
                ring_.drop(std::min(extra, ring_.avail() / ch_) * ch_);
                fill = (double(ring_.avail() / ch_) + double(rs.have())) / rate_;
                primed = true; fillAvg = fill; integ = 0; ratio = 1.0;
                target = buf_;
                settle = int(2.0 / pktSecs);
            }
            if (primed && owed > 0) {                                 // the late audio after a dry spell
                if (fill > target) {
                    size_t skip = std::min({owed, size_t((fill - target) * rate_), ring_.avail() / ch_});
                    ring_.drop(skip * ch_);
                    owed -= skip;
                    fill = (double(ring_.avail() / ch_) + double(rs.have())) / rate_;
                    fillAvg = fill;
                }
                if (!dry && now - dryEnd > 2000000000LL) owed = 0;  // it never came: the processing skipped it
            }
            if (primed && fill > high) {                              // far too much queued: drop back to the target
                size_t drop = size_t((fill - target) * rate_);
                size_t fromRing = std::min(drop, ring_.avail() / ch_);
                ring_.drop(fromRing * ch_);
                ++xruns_;
                slipNote("over " + std::to_string(int(high * 1000)) + " ms queued, dropped back", fill, target);
                fillAvg = target = buf_; integ = 0;
                settle = int(2.0 / pktSecs);
            }
            bool have = false;
            if (primed && dry) {
                // no measuring while it is dry: the dip is not drift
            } else if (primed && settle > 0) {                        // measuring: no correction yet
                fillAvg += (fill - fillAvg) * (pktSecs / 0.5);
                if (--settle == 0) target = std::max(buf_ / 2, std::min(buf_ * 2, fillAvg));
            } else if (primed) {
                fillAvg += (fill - fillAvg) * (pktSecs / 1.0);        // one-second average
                if (fillAvg - target > burstMargin) {                 // a burst left far more queued than drift ever would:
                    size_t drop = size_t((fill - target) * rate_);    // go back to the target now, not over minutes
                    double avgWas = fillAvg, targetWas = target;
                    ring_.drop(std::min(drop, ring_.avail() / ch_) * ch_);
                    fillAvg = target = buf_;
                    settle = int(2.0 / pktSecs);
                    if (now - began > 10000000000LL) { ++xruns_; slipNote("burst: 1 s average " + std::to_string(int(avgWas * 1000)) + " ms, dropped back", fill, targetWas); }   // not counted while everything is still starting
                }
            }
            if (primed) {
                double err = settle > 0 || dry ? 0.0 : fillAvg - target;     // seconds too full
                // Slow on purpose: a sound card is within about 100 ppm of true, and
                // the correction must stay small enough not to move the 19 kHz
                // pilot of a composite output (20 ms of error = 200 ppm).
                if (!dry) integ += err * pktSecs * 0.000025;
                if (integ > 0.0004) integ = 0.0004; else if (integ < -0.0004) integ = -0.0004;
                ratio = 1.0 + err * 0.01 + integ;
                if (ratio > 1.0006) ratio = 1.0006; else if (ratio < 0.9994) ratio = 0.9994;
                size_t want = rs.need(pktFrames_, ratio);
                if (rs.have() < want) {
                    size_t more = want - rs.have();
                    in.resize(more * ch_);
                    if (ring_.read(in.data(), more * ch_)) rs.feed(in.data(), more);
                }
                if (rs.have() >= want) {
                    rs.make(pcm.data(), pktFrames_, ratio); have = true;
                    if (dry) { dry = false; dryEnd = now; }
                } else {                                              // ran dry: silence for now, one slip for the whole spell
                    if (!dry) { dry = true; ++xruns_; slipNote("ran dry", fill, target); }
                    owed = std::min(owed + pktFrames_, size_t(rate_));
                }
            }
            if (!have) std::fill(pcm.begin(), pcm.end(), 0.0f);       // keep the stream running with silence
            ppm_ = (ratio - 1.0) * 1e6;

            pkt[0] = 0x80; pkt[1] = 96;
            pkt[2] = static_cast<unsigned char>(seq >> 8); pkt[3] = static_cast<unsigned char>(seq);
            pkt[4] = static_cast<unsigned char>(ts >> 24); pkt[5] = static_cast<unsigned char>(ts >> 16); pkt[6] = static_cast<unsigned char>(ts >> 8); pkt[7] = static_cast<unsigned char>(ts);
            pkt[8] = static_cast<unsigned char>(ssrc_ >> 24); pkt[9] = static_cast<unsigned char>(ssrc_ >> 16); pkt[10] = static_cast<unsigned char>(ssrc_ >> 8); pkt[11] = static_cast<unsigned char>(ssrc_);
            unsigned char* d = pkt.data() + 12;
            for (size_t i = 0; i < n; ++i) {
                float v = pcm[i] < -1.0f ? -1.0f : (pcm[i] > 1.0f ? 1.0f : pcm[i]);
                int32_t x = int32_t(std::lrintf(v * 8388607.0f));
                d[3 * i] = static_cast<unsigned char>(x >> 16); d[3 * i + 1] = static_cast<unsigned char>(x >> 8); d[3 * i + 2] = static_cast<unsigned char>(x);
            }
            ::sendto(fd_, reinterpret_cast<const char*>(pkt.data()), int(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&dest_), sizeof dest_);
            ++seq;
            ts += pktFrames_;
            sample += pktFrames_;
            ++packets_;
        }
    }

    // SAP announcement, sent every 30 s and when the description changes, so
    // receivers that browse for streams list this one.
    void announce() {
        sockaddr_in sap{};
        sap.sin_family = AF_INET;
        sap.sin_port = htons(9875);
        sap.sin_addr = netaudio::addrOf("239.255.255.255");
        std::string body = sdp(), pkt;
        in_addr o = netaudio::addrOf(origin_);
        unsigned hash = ssrc_ + sdpVersion_.load() * 31u;
        pkt += char(0x20); pkt += char(0);
        pkt += char((hash >> 8) & 0xFF); pkt += char(hash & 0xFF);
        pkt.append(reinterpret_cast<const char*>(&o), 4);
        pkt += "application/sdp";
        pkt += char(0);
        pkt += body;
        ::sendto(fd_, pkt.data(), int(pkt.size()), 0, reinterpret_cast<const sockaddr*>(&sap), sizeof sap);
    }

    NetSpec spec_;
    std::string iface_;
    int source_;
    std::string sourceName_, origin_;
    unsigned rate_, ch_, pktFrames_ = 48;
    int ttl_;
    PtpClock* ptp_;
    double buf_;                                                      // seconds held between processing and the wire
    SampleRing ring_;
    sock_t fd_ = kBadSock;
    sockaddr_in dest_{};
    std::thread thread_;
    std::atomic<bool> stop_{false}, locked_{false};
    std::atomic<unsigned> sdpVersion_{1};
    std::atomic<double> ppm_{0};
    uint32_t ssrc_ = 0;
    std::atomic<long long> xruns_{0}, packets_{0};
    // Slip notes: one log line per slip saying which kind it was, so a slip
    // can be traced to the processing loop (gap between blocks) or to this
    // thread (woke late).  Both maxima restart after each note.
    std::atomic<int64_t> lastWrite_{0}, maxWriteGap_{0};
    std::atomic<int64_t> maxSendLate_{0};
    void slipNote(const std::string& what, double fill, double target) {
        std::fprintf(stderr, "%s: slip (%s), queued %.1f ms, target %.1f ms, longest gap between processing blocks %.1f ms, sender up to %.1f ms late\n",
                     spec_.label.c_str(), what.c_str(), fill * 1000, target * 1000, maxWriteGap_.exchange(0) / 1e6, maxSendLate_.exchange(0) / 1e6);
        std::fflush(stderr);
    }
    mutable std::atomic<float> peak_{0};
};
