// Network audio test: sends tones as RTP and receives them back on this
// computer.  Exit code 0 only if every check passes.
#include "net_audio.h"
#include "cluster.h"
#include "ring.h"
#include <cmath>
#include <cstring>
#include <cstdio>

static int failures = 0;
static void check(const char* name, bool ok, const std::string& detail) {
    std::printf("%-4s %-44s %s\n", ok ? "ok" : "FAIL", name, detail.c_str());
    if (!ok) ++failures;
}
static double toneAmp(const std::vector<float>& x, double f) {
    double re = 0, im = 0;
    for (size_t i = 0; i < x.size(); ++i) { double a = 2 * 3.14159265358979323846 * f * double(i) / 48000.0; re += x[i] * std::cos(a); im += x[i] * std::sin(a); }
    return 2 * std::sqrt(re * re + im * im) / double(x.size());
}

// Amplitude of a steady tone from its RMS (does not mind a few ppm of pitch change).
static double rmsAmp(const std::vector<float>& x) {
    double s = 0;
    for (float v : x) s += double(v) * v;
    return std::sqrt(2 * s / double(x.size()));
}

// Sends 1 kHz left / 400 Hz right for three seconds and checks what arrives.
static void loopback(const char* name, const std::string& outSpec, const std::string& inSpec, const std::string& iface) {
    NetSpec so, si;
    std::string err;
    if (!NetSpec::parse(outSpec, so, err) || !NetSpec::parse(inSpec, si, err)) { check(name, false, err); return; }
    RtpReceiver rx(si, iface);
    RtpSender tx(so, iface, 0, "test", 48000, 2, 1);
    if (!rx.start(err) || !tx.start(err)) { check(name, false, err); return; }
    std::vector<float> blk(960), l(480), r(480), gotL, gotR;
    size_t pos = 0;
    auto next = std::chrono::steady_clock::now();
    for (int b = 0; b < 300; ++b) {
        for (size_t i = 0; i < 480; ++i, ++pos) {
            blk[2 * i] = float(0.5 * std::sin(2 * 3.14159265358979323846 * 1000.0 * double(pos) / 48000.0));
            blk[2 * i + 1] = float(0.25 * std::sin(2 * 3.14159265358979323846 * 400.0 * double(pos) / 48000.0));
        }
        tx.write(blk.data(), blk.size());
        if (rx.pull(l.data(), r.data(), 480)) { gotL.insert(gotL.end(), l.begin(), l.end()); gotR.insert(gotR.end(), r.begin(), r.end()); }
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
    }
    RtpReceiver::Info in = rx.info();
    char d[200];
    if (gotL.size() < 48000) {
        std::snprintf(d, sizeof d, "only %zu frames arrived (%lld packets)", gotL.size(), in.packets);
        check(name, false, d);
        return;
    }
    // the last second, away from start-up
    std::vector<float> tl(gotL.end() - 48000, gotL.end()), tr(gotR.end() - 48000, gotR.end());
    double al = rmsAmp(tl), ar = rmsAmp(tr), leak = toneAmp(tr, 1000), jump = 0;
    for (size_t i = 1; i < tl.size(); ++i) jump = std::max(jump, double(std::fabs(tl[i] - tl[i - 1])));
    bool ok = std::fabs(al - 0.5) < 1e-3 && std::fabs(ar - 0.25) < 1e-3 && leak < 2e-3 && jump < 0.0665 && in.lost == 0;
    std::snprintf(d, sizeof d, "L %.5f R %.5f, biggest step %.4f, %lld packets, %lld lost, %lld slips, %s", al, ar, jump, in.packets, in.lost, in.slips, in.format.c_str());
    check(name, ok, d);
}

// A stand-in grandmaster on a private group and ports: two-step Sync eight
// times a second, Announce every second, and answers to Delay_Req.  Its clock
// is this computer's clock made 80 ppm fast and moved to a date in 2023.
class TestMaster {
public:
    static constexpr double kPpm = 80.0;
    TestMaster(const std::string& group, int port) : group_(group), port_(port), l0_(PtpClock::localNs()) {
        netInit();
        tx_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        rx_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        netaudio::setOpt(rx_, SOL_SOCKET, SO_REUSEADDR, 1);
#ifdef SO_REUSEPORT
        netaudio::setOpt(rx_, SOL_SOCKET, SO_REUSEPORT, 1);
#endif
        sockaddr_in a{};
        a.sin_family = AF_INET; a.sin_port = htons(uint16_t(port));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
        a.sin_addr = netaudio::addrOf(group);
#endif
        ::bind(rx_, reinterpret_cast<sockaddr*>(&a), sizeof a);
        ip_mreq m{};
        m.imr_multiaddr = netaudio::addrOf(group); m.imr_interface.s_addr = htonl(INADDR_ANY);
        ::setsockopt(rx_, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char*>(&m), sizeof m);
#ifdef _WIN32
        DWORD tv = 20;
#else
        timeval tv{0, 20000};
#endif
        ::setsockopt(rx_, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
        thread_ = std::thread([this] { run(); });
    }
    ~TestMaster() { stop_ = true; thread_.join(); closeSock(tx_); closeSock(rx_); }
    int64_t timeAt(int64_t local) const { return 1700000037000000000LL + (local - l0_) + int64_t(double(local - l0_) * kPpm * 1e-6); }
    int answered() const { return answered_.load(); }

private:
    static void put(unsigned char* p, int64_t ns) {
        int64_t s = ns / 1000000000LL; uint32_t n = uint32_t(ns % 1000000000LL);
        for (int i = 5; i >= 0; --i) { p[i] = static_cast<unsigned char>(s); s >>= 8; }
        p[6] = static_cast<unsigned char>(n >> 24); p[7] = static_cast<unsigned char>(n >> 16); p[8] = static_cast<unsigned char>(n >> 8); p[9] = static_cast<unsigned char>(n);
    }
    void send(const unsigned char* p, size_t n, int port) {
        sockaddr_in to{};
        to.sin_family = AF_INET; to.sin_port = htons(uint16_t(port)); to.sin_addr = netaudio::addrOf(group_);
        ::sendto(tx_, reinterpret_cast<const char*>(p), int(n), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    }
    void header(unsigned char* p, int type, int len, uint16_t seq, int flags0) {
        static const unsigned char id[8] = {0x00, 0x11, 0x22, 0xFF, 0xFE, 0x33, 0x44, 0x55};
        std::memset(p, 0, size_t(len));
        p[0] = static_cast<unsigned char>(type); p[1] = 2; p[3] = static_cast<unsigned char>(len); p[6] = static_cast<unsigned char>(flags0);
        std::memcpy(p + 20, id, 8); p[29] = 1;
        p[30] = static_cast<unsigned char>(seq >> 8); p[31] = static_cast<unsigned char>(seq);
    }
    void run() {
        unsigned char b[128], in[256];
        uint16_t seq = 0;
        int64_t next = PtpClock::localNs();
        int tick = 0;
        while (!stop_) {
            io_t got = ::recv(rx_, reinterpret_cast<char*>(in), sizeof in, 0);
            int64_t now = PtpClock::localNs();
            if (got >= 44 && (in[0] & 0x0F) == 1) {                 // Delay_Req
                header(b, 9, 54, uint16_t((in[30] << 8) | in[31]), 0);
                put(b + 34, timeAt(now));
                std::memcpy(b + 44, in + 20, 10);
                send(b, 54, port_ + 1);
                ++answered_;
            }
            if (now < next) continue;
            next += 125000000LL;
            ++seq;
            header(b, 0, 44, seq, 0x02);                            // Sync, time to follow
            int64_t t1 = timeAt(PtpClock::localNs());
            send(b, 44, port_);
            header(b, 8, 44, seq, 0);                               // Follow_Up
            put(b + 34, t1);
            send(b, 44, port_ + 1);
            if (tick++ % 8 == 0) {
                header(b, 0x0B, 64, seq, 0);                        // Announce
                static const unsigned char gm[8] = {0x00, 0x11, 0x22, 0xFF, 0xFE, 0x33, 0x44, 0x55};
                std::memcpy(b + 53, gm, 8);
                send(b, 64, port_ + 1);
            }
        }
    }
    std::string group_;
    int port_;
    int64_t l0_;
    sock_t tx_, rx_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<int> answered_{0};
};

static void ptpTests() {
    char d[240];
    std::string err;
    TestMaster gm("239.69.83.170", 31319);
    PtpClock ptp("", 0, "239.69.83.170", 31319);
    if (!ptp.start(err)) { check("PTP follower starts", false, err); return; }
    for (int i = 0; i < 120 && !ptp.status().locked; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::this_thread::sleep_for(std::chrono::seconds(14));          // let the fit settle
    PtpClock::Status st = ptp.status();
    int64_t now = PtpClock::localNs(), m = 0;
    ptp.toMaster(now, m);
    double errUs = double(m - gm.timeAt(now)) / 1000.0;
    std::snprintf(d, sizeof d, "off by %.1f us, rate %+.1f ppm (true %+.0f), jitter %.1f us, path %.1f us, GM %s, %d delay answers",
                  errUs, st.ratePpm, TestMaster::kPpm, st.jitterUs, st.delayUs, st.grandmaster.c_str(), gm.answered());
    check("PTP follower locks to a grandmaster", st.locked && std::fabs(errUs) < 300 && std::fabs(st.ratePpm - TestMaster::kPpm) < 10 &&
          st.grandmaster == "00-11-22-FF-FE-33-44-55" && st.delayMeasured, d);

    // A sender locked to it: packet timestamps must be the grandmaster's time in samples.
    NetSpec spec;
    NetSpec::parse("aes67:127.0.0.1:35008", spec, err);
    RtpReceiver rx(spec, "");
    RtpSender tx(spec, "", 0, "test", 48000, 2, 1, &ptp);
    if (!rx.start(err) || !tx.start(err)) { check("PTP-locked AES67 output", false, err); return; }
    std::vector<float> blk(960), l(480), r(480), got;
    size_t pos = 0;
    double worst = 0;
    auto next = std::chrono::steady_clock::now();
    for (int b = 0; b < 400; ++b) {
        for (size_t i = 0; i < 480; ++i, ++pos) blk[2 * i] = blk[2 * i + 1] = float(0.5 * std::sin(2 * 3.14159265358979323846 * 1000.0 * double(pos) / 48000.0));
        tx.write(blk.data(), blk.size());
        if (rx.pull(l.data(), r.data(), 480)) got.insert(got.end(), l.begin(), l.end());
        if (b > 100) {
            uint32_t ts; int64_t at;
            rx.lastPacket(ts, at);
            int64_t mt = gm.timeAt(at);
            uint32_t want = uint32_t(uint64_t((mt / 1000000000LL) * 48000 + (mt % 1000000000LL) * 48000 / 1000000000LL));
            worst = std::max(worst, std::fabs(double(int32_t(want - ts))));
        }
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
    }
    RtpSender::Info ti = tx.info();
    RtpReceiver::Info ri = rx.info();
    std::string sdp = tx.sdp();
    bool sdpOk = sdp.find("a=ts-refclk:ptp=IEEE1588-2008:00-11-22-FF-FE-33-44-55:0") != std::string::npos && sdp.find("a=mediaclk:direct=0") != std::string::npos;
    double amp = got.size() >= 48000 ? rmsAmp(std::vector<float>(got.end() - 48000, got.end())) : 0;
    std::snprintf(d, sizeof d, "timestamps within %.0f samples (%.2f ms) of the grandmaster, tone %.4f, %lld lost, %lld sender slips, resampling %+.0f ppm",
                  worst, worst / 48.0, amp, ri.lost, ti.xruns, ti.ppm);
    check("PTP-locked AES67 output", ti.ptp && worst < 144 && std::fabs(amp - 0.5) < 2e-3 && ri.lost == 0 && ti.xruns == 0, d);
    check("stream description names the grandmaster", sdpOk, sdpOk ? "ts-refclk and mediaclk present" : sdp);
}

// The processing loop's clock 150 ppm fast against the stream's: the sender
// must absorb it by resampling, with no dropped or repeated audio.
static void driftTest() {
    NetSpec spec;
    std::string err;
    NetSpec::parse("aes67:127.0.0.1:35012", spec, err);
    RtpReceiver rx(spec, "");
    RtpSender tx(spec, "", 0, "test", 48000, 2, 1);
    if (!rx.start(err) || !tx.start(err)) { check("drift correction", false, err); return; }
    std::vector<float> blk(960), l(480), r(480), got;
    size_t pos = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < 2500; ++b) {
        for (size_t i = 0; i < 480; ++i, ++pos) blk[2 * i] = blk[2 * i + 1] = float(0.5 * std::sin(2 * 3.14159265358979323846 * 1000.0 * double(pos) / 48000.0));
        tx.write(blk.data(), blk.size());
        if (rx.pull(l.data(), r.data(), 480)) got.insert(got.end(), l.begin(), l.end());
        std::this_thread::sleep_until(t0 + std::chrono::nanoseconds(int64_t(double(b + 1) * 1e7 * (1 - 150e-6))));
    }
    RtpSender::Info ti = tx.info();
    double jump = 0;
    for (size_t i = got.size() > 240000 ? got.size() - 240000 : 1; i < got.size(); ++i) jump = std::max(jump, double(std::fabs(got[i] - got[i - 1])));
    char d[200];
    std::snprintf(d, sizeof d, "resampling %+.0f ppm (clock is +150), %lld sender slips, biggest step in the last 5 s %.4f", ti.ppm, ti.xruns, jump);
    check("drift correction by resampling", ti.xruns == 0 && ti.ppm > 10 && ti.ppm < 300 && jump < 0.0665, d);
}

// A sender whose clock is 500 ppm away from the processing loop's, for 50 s:
// 25 ms of drift, more than the 20 ms the input keeps in hand.  The input must
// follow it by resampling: no slip, no step in the tone, and the correction it
// reports is the drift.  Both directions at once.
static void inputDrift(const char* name, int port, double ppm, bool* ok, std::string* detail, double* heldUp) {
    NetSpec spec;
    std::string err;
    NetSpec::parse("aes67:127.0.0.1:" + std::to_string(port), spec, err);
    RtpReceiver rx(spec, "");
    RtpSender tx(spec, "", 0, "test", 48000, 2, 1);
    if (!rx.start(err) || !tx.start(err)) { *ok = false; *detail = err; return; }
    std::vector<float> blk(960), l(480), r(480), got;
    size_t pos = 0;
    auto t0 = std::chrono::steady_clock::now();
    auto fillTx = [&] {
        for (size_t i = 0; i < 480; ++i, ++pos) blk[2 * i] = blk[2 * i + 1] = float(0.5 * std::sin(2 * 3.14159265358979323846 * 1000.0 * double(pos) / 48000.0));
        tx.write(blk.data(), blk.size());
    };
    // the sender is fed on the true clock; the reader's blocks come ppm fast or slow
    // The correction moves about its average, so it is read over the last 10 s.
    // It can be no more than 600 ppm, and takes about 40 s to reach the drift:
    // until then the 20 ms in hand takes up the difference.
    // `late` is how long this test itself was held up: a computer that stops
    // for longer than the 20 ms kept in hand costs a slip whatever the input does.
    int fed = 0, readings = 0;
    double sum = 0, late = 0, lo = 1e9, hi = -1e9;
    for (int b = 0; b < 5000; ++b) {
        auto due = t0 + std::chrono::nanoseconds(int64_t(double(b + 1) * 1e7 * (1 + ppm * 1e-6)));
        while (t0 + std::chrono::milliseconds(10 * (fed + 1)) <= due) { fillTx(); ++fed; }
        if (rx.pull(l.data(), r.data(), 480)) got.insert(got.end(), l.begin(), l.end());
        if (b >= 4000 && b % 10 == 0) { double v = rx.info().ppm; sum += v; ++readings; lo = std::min(lo, v); hi = std::max(hi, v); }
        std::this_thread::sleep_until(due);
        late = std::max(late, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - due).count());
    }
    RtpReceiver::Info in = rx.info();
    const double mean = sum / readings;
    if (heldUp) *heldUp = late;
    RtpSender::Info ti = tx.info();
    double jump = 0;
    for (size_t i = got.size() > 2160000 ? got.size() - 2160000 : 1; i < got.size(); ++i) jump = std::max(jump, double(std::fabs(got[i] - got[i - 1])));
    char d[320];
    std::snprintf(d, sizeof d, "%s: correcting %+.0f ppm on average over the last 10 s (%+.0f to %+.0f; sender is %+.0f against the reader), %lld slips, %lld lost, %.0f ms held, biggest step in the last 45 s %.4f, sender slips %lld, test held up %.0f ms at most",
                  name, mean, lo, hi, ppm, in.slips, in.lost, in.bufMs, jump, ti.xruns, late);
    *detail = d;
    *ok = in.slips == 0 && in.lost == 0 && mean * ppm > 0 && std::fabs(mean) > 350 && std::fabs(mean) < 601 && jump < 0.0665 && got.size() > 2160000;
}
static void inputDriftTests() {
    bool okA = false, okB = false;
    std::string dA, dB;
    // This one runs against the real clock.  A run in which the computer held
    // the test itself up for 15 ms or more says nothing about the input, so it
    // is run again, three times at most; a run that was not held up counts.
    for (int go = 0; go < 3; ++go) {
        double lateA = 0, lateB = 0;
        std::thread a([&] { inputDrift("sender fast", 35014 + 4 * go, 500, &okA, &dA, &lateA); });
        std::thread b([&] { inputDrift("sender slow", 35016 + 4 * go, -500, &okB, &dB, &lateB); });
        a.join(); b.join();
        if ((okA && okB) || std::max(lateA, lateB) < 15) break;
        std::printf("     (the computer held the test up for %.0f ms: running it again)\n", std::max(lateA, lateB));
    }
    check("input follows a sender 500 ppm fast", okA, dA);
    check("input follows a sender 500 ppm slow", okB, dB);
}

// Sound cards on their own clocks, without a sound card: the queue is filled
// or emptied at a rate that is off by `ppm`, in the card's own period, for
// ten minutes of audio (run as fast as the computer goes).
static void cardInput(double ppm, int period) {
    SampleRing ring(48000);
    DriftReader rd(0.020);
    std::vector<float> l(480), r(480), in, got;
    double made = 0, phase = 0, sum = 0, lo = 1e9, hi = -1e9;
    long long written = 0;
    int silent = 0;
    for (int b = 0; b < 60000; ++b) {
        made += 480.0 * (1 + ppm * 1e-6);
        while (double(written + period) <= made) {                    // the card hands over one period at a time
            in.resize(size_t(period) * 2);
            for (int i = 0; i < period; ++i, phase += 2 * 3.14159265358979323846 * 1000.0 / 48000.0) in[size_t(2 * i)] = in[size_t(2 * i + 1)] = float(0.5 * std::sin(phase));
            ring.write(in.data(), in.size());
            written += period;
        }
        if (rd.pull(ring, l.data(), r.data(), 480, true, written > 0)) got.insert(got.end(), l.begin(), l.end());
        else if (b > 100) ++silent;
        if (b >= 30000) { sum += rd.ppm(); lo = std::min(lo, rd.ppm()); hi = std::max(hi, rd.ppm()); }
    }
    double jump = 0;
    for (size_t i = 1; i < got.size(); ++i) jump = std::max(jump, double(std::fabs(got[i] - got[i - 1])));
    char d[200], name[80];
    std::snprintf(name, sizeof name, "card input %+.0f ppm, %d-frame periods", ppm, period);
    const double mean = sum / 30000;                                  // over the last five minutes
    std::snprintf(d, sizeof d, "correcting %+.1f ppm on average (%+.0f to %+.0f), %lld slips, %d silent blocks, %.0f ms held, biggest step %.4f", mean, lo, hi, rd.slips(), silent, rd.heldMs(), jump);
    check(name, rd.slips() == 0 && silent == 0 && std::fabs(mean - ppm) < 10 && jump < 0.0665 * 1.01, d);
}
static void cardOutput(double ppm, int period, unsigned rate, double maxPpm) {
    const unsigned ch = 2;
    SampleRing ring(size_t(rate) * ch);
    DriftWriter wr(ch, rate, 0.050, maxPpm);
    const size_t blk = rate / 100;
    std::vector<float> in(blk * ch), out(size_t(period) * ch), got;
    double taken = 0, phase = 0, sum = 0, lo = 1e9, hi = -1e9, early = 0;
    long long played = 0, dry = 0;
    int skips = 0;
    bool primed = false;
    const double tone = rate == 192000 ? 19000.0 : 1000.0;
    for (int b = 0; b < 60000; ++b) {
        for (size_t i = 0; i < blk; ++i, phase += 2 * 3.14159265358979323846 * tone / rate) in[2 * i] = in[2 * i + 1] = float(0.5 * std::sin(phase));
        // on starting, the loop fills the pace card's queue at once: five blocks arrive together
        for (int k = b == 0 ? 5 : 0; k >= 0; --k)
            if (!wr.push(ring, in.data(), blk, primed, dry)) { ++skips; ring.drop(ring.avail()); primed = false; }
        if (b < 3000) early = std::max(early, std::fabs(wr.ppm()));
        if (b >= 30000) { sum += wr.ppm(); lo = std::min(lo, wr.ppm()); hi = std::max(hi, wr.ppm()); }
        taken += double(blk) * (1 - ppm * 1e-6);                      // +ppm = a slow card
        while (double(played + period) <= taken) {                    // the card asks for one period at a time
            played += period;
            size_t n = size_t(period) * ch;
            if (!primed) { if (ring.avail() < wr.heldFrames() * ch + n) continue; ring.drop((ring.avail() - (wr.heldFrames() * ch + n)) / ch * ch); primed = true; }
            if (!ring.read(out.data(), n)) { primed = false; ++dry; continue; }
            for (int i = 0; i < period; ++i) got.push_back(out[size_t(2 * i)]);
        }
    }
    // the tone the card played: its pitch moved by the correction and no more
    size_t tail = std::min(got.size(), size_t(rate) * 10);
    double jump = 0, biggest = 0.5 * 2 * std::sin(3.14159265358979323846 * tone / rate);
    for (size_t i = got.size() - tail + 1; i < got.size(); ++i) jump = std::max(jump, double(std::fabs(got[i] - got[i - 1])));
    char d[260], name[80];
    std::snprintf(name, sizeof name, "card output %+.0f ppm, %u Hz, %d-frame periods", ppm, rate, period);
    const double mean = sum / 30000;
    std::snprintf(d, sizeof d, "correcting %+.1f ppm on average (%+.0f to %+.0f), at most %.0f in the first 30 s, ran dry %lld times, %d skips, %.0f ms held, biggest step in the last 10 s %.4f (a clean tone: %.4f)", mean, lo, hi, early, dry, skips, wr.heldMs(), jump, biggest);
    check(name, dry == 0 && skips == 0 && early < 300 && std::fabs(mean - ppm) < 10 && hi - lo < (maxPpm < 600 ? 200.5 : 1000) && jump < biggest * 1.02, d);
}
static void cardTests() {
    cardInput(100, 480); cardInput(-100, 480); cardInput(60, 1024); cardInput(-60, 441);
    cardOutput(100, 480, 48000, 600); cardOutput(-100, 512, 48000, 600); cardOutput(40, 1024, 48000, 600);
    cardOutput(60, 1920, 192000, 100); cardOutput(-60, 2048, 192000, 100);
}

// A web stream from a station whose clock is `ppm` off, for an hour of audio:
// `burst` seconds at once on connecting, then `chunk` seconds at a time.
static void webInput(double ppm, double burst, double chunk, double within, bool* ok, std::string* detail) {
    SampleRing ring(48000 * 2 * 40);
    DriftReader rd(DriftReader::webOpt());
    std::vector<float> l(480), r(480), in;
    double made = burst * 48000, phase = 0, sum = 0, last = 0, jump = 0;
    long long written = 0, got = 0;
    int silent = 0, n = 0;
    const long long per = (long long)(chunk * 48000);
    auto put = [&](long long frames) {
        in.resize(size_t(frames) * 2);
        for (long long i = 0; i < frames; ++i, phase += 2 * 3.14159265358979323846 * 1000.0 / 48000.0) in[size_t(2 * i)] = in[size_t(2 * i + 1)] = float(0.5 * std::sin(phase));
        ring.write(in.data(), in.size());
        written += frames;
    };
    if (burst > 0) put((long long)(burst * 48000));
    for (int b = 0; b < 360000; ++b) {
        made += 480.0 * (1 + ppm * 1e-6);
        while (double(written + per) <= made) put(per);
        if (rd.pull(ring, l.data(), r.data(), 480, true, true)) {
            for (size_t i = 0; i < 480; ++i) { if (got++) jump = std::max(jump, double(std::fabs(l[i] - last))); last = l[i]; }
        } else if (b > 200) ++silent;
        if (b >= 240000) { sum += rd.ppm(); ++n; }
    }
    char d[220];
    std::snprintf(d, sizeof d, "%+.0f ppm, %.0f s burst, %.2g s at a time: correcting %+.0f ppm on average over the last 20 min, %lld slips, %d silent blocks, %.1f s held, biggest step %.4f",
                  ppm, burst, chunk, sum / n, rd.slips(), silent, rd.heldMs() / 1000, jump);
    *detail = d;
    *ok = rd.slips() == 0 && silent == 0 && std::fabs(sum / n - ppm) < within && jump < 0.0665 * 1.01;
}
static void webTests() {
    bool ok[3] = {false, false, false};
    std::string d[3];
    std::thread a([&] { webInput(-200, 0, 0.25, 30, &ok[0], &d[0]); });
    std::thread b([&] { webInput(150, 10, 6, 60, &ok[1], &d[1]); });
    std::thread c([&] { webInput(-100, 22, 0.1, 30, &ok[2], &d[2]); });
    a.join(); b.join(); c.join();
    check("web stream, slow station, no burst", ok[0], d[0]);
    check("web stream, fast station, 6 s segments", ok[1], d[1]);
    check("web stream, slow station, 22 s burst", ok[2], d[2]);
}

int main(int argc, char** argv) {
    std::string iface = argc > 1 ? argv[1] : "";
    {
        NetSpec s;
        std::string err;
        bool ok = NetSpec::parse("livewire:1234", s, err) && s.ip == "239.192.4.210" && s.port == 5004 && s.multicast();
        NetSpec a;
        ok = ok && NetSpec::parse("aes67:239.69.83.1:5006/l16/ch4", a, err) && a.ip == "239.69.83.1" && a.port == 5006 && a.forceBytes == 2 && a.forceCh == 4;
        NetSpec bad;
        ok = ok && !NetSpec::parse("aes67:nonsense", bad, err) && !NetSpec::parse("livewire:99999", bad, err);
        check("address parsing", ok, s.ip);
        netaudio::Format f1 = netaudio::detect(288, 96), f5 = netaudio::detect(1440, 96), f16 = netaudio::detect(192, 10);
        check("packet format detection", f1.bytes == 3 && f1.ch == 2 && f5.bytes == 3 && f16.bytes == 2 && f16.ch == 2, f1.name + " / " + f5.name + " / " + f16.name);
    }
    loopback("AES67 to this computer (unicast)", "aes67:127.0.0.1:35004", "aes67:127.0.0.1:35004", iface);
    loopback("AES67 multicast, 1 ms packets", "aes67:239.69.83.171:35006", "aes67:239.69.83.171:35006", iface);
    loopback("Livewire channel, 5 ms packets", "livewire:32171", "livewire:32171", iface);
    ptpTests();
    cardTests();
    webTests();
    driftTest();
    inputDriftTests();
    {   // requests between the servers of a group
        const std::string key = "0123456789abcdef0123456789abcdef";
        auto make = [&](const std::string& path, const std::string& body, const std::string& to, bool named) {
            std::vector<std::pair<std::string, std::string>> h;
            cluster::signHeaders(key, "POST", path, body, h, to, named);
            HttpRequest rq;
            rq.method = "POST"; rq.path = path; rq.body = body;
            for (auto& kv : h) { std::string k = kv.first; for (char& c : k) c = char(std::tolower(static_cast<unsigned char>(c))); rq.headers[k] = kv.second; }
            return rq;
        };
        cluster::Verifier a, b, c2;
        HttpRequest forA = make("/c/api/set", "tone=1", "Studio A", true);
        std::string first = a.check(key, forA, "Studio A", false), again = a.check(key, forA, "Studio A", false), other = b.check(key, forA, "Studio B", false);
        check("group: a signed request is taken once, by the server it names", first.empty() && again == "sent twice" && other == "the request is for another server", first + " / " + again + " / " + other);
        HttpRequest moved = forA;
        moved.headers["x-airproc-to"] = "=Studio B";
        check("group: changing the destination breaks the signature", c2.check(key, moved, "Studio B", false) == "wrong key", "");
        HttpRequest bare = make("/c/api/set", "tone=1", "", false), hello = make("/c/cluster/hello", "", "", false);
        cluster::Verifier d;
        check("group: only the hello may come without a destination", !d.check(key, bare, "Studio A", false).empty() && d.check(key, hello, "Studio A", true).empty(), "");
        std::string proof = cluster::replyProof(key, "aabbccddeeff001122334455", "{\"ok\":true}");
        check("group: an answer's proof fits one key, one request and one body",
              proof.size() == 64 && proof != cluster::replyProof(key, "aabbccddeeff001122334456", "{\"ok\":true}") && proof != cluster::replyProof(key, "aabbccddeeff001122334455", "{\"ok\":true }") &&
              proof != cluster::replyProof(key + "x", "aabbccddeeff001122334455", "{\"ok\":true}"), "");
    }
    {   // the sample ring
        SampleRing r(10);
        std::vector<float> in(6), out(6);
        bool good = true;
        float next = 0, want = 0;
        for (int round = 0; round < 1000 && good; ++round) {
            for (float& v : in) v = next++;
            if (!r.write(in.data(), 6)) good = false;
            if (r.avail() != 6 || !r.read(out.data(), 6)) good = false;
            for (float v : out) if (v != want++) good = false;
        }
        std::vector<float> big(11);
        check("ring: keeps its order round the end, refuses what does not fit", good && !r.write(big.data(), 11) && r.write(big.data(), 10) && !r.write(big.data(), 1) && r.avail() == 10, "");
    }
    std::printf("\n%s\n", failures ? "NETWORK TEST FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
