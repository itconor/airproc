// What the page shows beyond the live meters: a history of the last hour
// for the graphs, spectrum readings, and the event log with its alerts.
#pragma once
#include "child.h"
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace insight {

// ---------------------------------------------------------------- spectrum
// In-place radix-2 FFT (Cooley and Tukey, 1965).  The size must be a power of two.
inline void fft(std::vector<std::complex<float>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -2.0f * 3.14159265358979f / float(len);
        const std::complex<float> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (size_t k = 0; k < len / 2; ++k) {
                std::complex<float> u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

// Power in each half-spectrum bin of the newest n samples, scaled so that a
// full-scale sine reads 1.0 in total (Hann window).
inline std::vector<float> powerBins(const float* x, size_t have, size_t n) {
    std::vector<std::complex<float>> a(n);
    const float* p = x + (have - n);
    for (size_t i = 0; i < n; ++i) a[i] = p[i] * (0.5f - 0.5f * std::cos(2.0f * 3.14159265358979f * float(i) / float(n)));
    fft(a);
    std::vector<float> out(n / 2);
    const float scale = 1.0f / (float(n) * float(n) * 0.375f / 4.0f);
    for (size_t i = 0; i < n / 2; ++i) out[i] = std::norm(a[i]) * scale;
    return out;
}

// Programme audio: level in sixth-octave bands from 25 Hz to 20 kHz, dB
// relative to a full-scale sine.  Input is interleaved 16-bit stereo at 48 kHz.
inline std::string audioSpectrumJson(const std::vector<int16_t>& stereo) {
    const size_t n = 8192, frames = stereo.size() / 2;
    if (frames < n) return "{\"hz\":[],\"db\":[]}";
    std::vector<float> mono(frames);
    for (size_t i = 0; i < frames; ++i) mono[i] = (float(stereo[2 * i]) + float(stereo[2 * i + 1])) / 65536.0f;
    std::vector<float> pw = powerBins(mono.data(), frames, n);
    const double binHz = 48000.0 / double(n);
    std::string hz = "[", db = "[";
    for (int i = 0;; ++i) {
        double fc = 25.0 * std::pow(2.0, i / 6.0);
        if (fc > 20000.0) break;
        double lo = fc / std::pow(2.0, 1.0 / 12.0), hi = fc * std::pow(2.0, 1.0 / 12.0);
        size_t a = size_t(lo / binHz + 0.5), b = size_t(hi / binHz + 0.5);
        if (a < 1) a = 1;
        if (b <= a) b = a + 1;                       // the lowest bands are narrower than one bin: take the nearest
        if (b > pw.size()) b = pw.size();
        double sum = 0;
        for (size_t k = a; k < b; ++k) sum += pw[k];
        char buf[32];
        std::snprintf(buf, sizeof buf, "%s%.0f", i ? "," : "", fc);
        hz += buf;
        std::snprintf(buf, sizeof buf, "%s%.1f", i ? "," : "", 10.0 * std::log10(sum + 1e-12));
        db += buf;
    }
    return "{\"hz\":" + hz + "],\"db\":" + db + "]}";
}

// The FM multiplex: level in 500 Hz steps from 0 to 80 kHz, dB relative to a
// sine at full modulation.  Input is the 192 kHz composite, 1.0 = 100 %.
inline std::string mpxSpectrumJson(const std::vector<float>& x) {
    const size_t n = 16384;
    if (x.size() < n) return "{\"stepHz\":500,\"db\":[]}";
    std::vector<float> pw = powerBins(x.data(), x.size(), n);
    const double binHz = 192000.0 / double(n);
    std::string db = "[";
    for (int i = 0; i < 160; ++i) {
        size_t a = size_t(i * 500.0 / binHz + 0.5), b = size_t((i + 1) * 500.0 / binHz + 0.5);
        double sum = 0;
        for (size_t k = a; k < b && k < pw.size(); ++k) sum += pw[k];
        char buf[32];
        std::snprintf(buf, sizeof buf, "%s%.1f", i ? "," : "", 10.0 * std::log10(sum + 1e-12));
        db += buf;
    }
    return "{\"stepHz\":500,\"db\":" + db + "]}";
}

// ----------------------------------------------------------------- history
// One reading a second, the last hour kept.
struct Point {
    int64_t t = 0;
    float in = -120;
    float loud[3] = {-70, -70, -70}, gr[3] = {0, 0, 0}, agc[3] = {0, 0, 0};
};
class History {
public:
    static constexpr size_t kKeep = 3600;
    void push(const Point& p) {
        std::lock_guard<std::mutex> g(mu_);
        pts_.push_back(p);
        if (pts_.size() > kKeep) pts_.pop_front();
    }
    // Readings newer than `since` for one chain (0 FM, 1 DAB, 2 streaming).
    std::string json(int chain, int64_t since) {
        std::lock_guard<std::mutex> g(mu_);
        std::string t = "[", in = "[", loud = "[", gr = "[", agc = "[";
        bool first = true;
        char b[32];
        for (const Point& p : pts_) {
            if (p.t <= since) continue;
            const char* c = first ? "" : ",";
            first = false;
            std::snprintf(b, sizeof b, "%s%lld", c, static_cast<long long>(p.t)); t += b;
            std::snprintf(b, sizeof b, "%s%.1f", c, double(p.in)); in += b;
            std::snprintf(b, sizeof b, "%s%.1f", c, double(p.loud[chain])); loud += b;
            std::snprintf(b, sizeof b, "%s%.1f", c, double(p.gr[chain])); gr += b;
            std::snprintf(b, sizeof b, "%s%.1f", c, double(p.agc[chain])); agc += b;
        }
        return "{\"t\":" + t + "],\"in\":" + in + "],\"loud\":" + loud + "],\"gr\":" + gr + "],\"agc\":" + agc + "]}";
    }

private:
    std::mutex mu_;
    std::deque<Point> pts_;
};

// ------------------------------------------------------------------ events
// Level 0 is for the record, 1 wants a look, 2 means listeners are affected.
struct Event {
    int64_t t = 0;
    int level = 0;
    std::string text;
};
inline const char* levelName(int level) { return level >= 2 ? "alarm" : level == 1 ? "warning" : "info"; }
inline std::string jsonText(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + "\"";
}

// Where alerts go: a web address that is sent a small JSON message (a
// "webhook": chat systems, paging services and monitoring tools take them).
// Sent by the curl program, which macOS, Windows 10 and later, and nearly
// every Linux have.
struct AlertConfig {
    std::string url;
    int minLevel = 1;          // 1 = warnings and alarms, 2 = alarms only
};
inline void sendWebhook(const std::string& url, const std::string& station, const Event& e) {
    if (url.compare(0, 7, "http://") != 0 && url.compare(0, 8, "https://") != 0) return;
    char when[40];
    std::time_t tt = std::time_t(e.t);
    std::tm tmv{};
#ifdef _WIN32
    gmtime_s(&tmv, &tt);
#else
    gmtime_r(&tt, &tmv);
#endif
    std::strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tmv);
    std::string line = std::string("AirProc") + (station.empty() ? "" : " (" + station + ")") + " " + levelName(e.level) + ": " + e.text;
    // "text" is what Slack-style receivers show, "content" what Discord-style ones show.
    std::string body = "{\"source\":\"AirProc\",\"station\":" + jsonText(station) + ",\"level\":\"" + levelName(e.level) + "\",\"message\":" + jsonText(e.text) +
                       ",\"time\":\"" + when + "\",\"text\":" + jsonText(line) + ",\"content\":" + jsonText(line) + "}";
    std::thread([url, body] {
        PipedChild c;
        if (c.start({"curl", "-s", "-S", "-m", "15", "-X", "POST", "-H", "Content-Type: application/json", "--data-binary", body, "--", url}, PipedChild::kNeither)) c.wait(20000);
    }).detach();
}

class EventLog {
public:
    static constexpr size_t kKeep = 300;
    void open(const std::string& dir) {
        std::lock_guard<std::mutex> g(mu_);
        file_ = dir + "/events.log";
        cfgFile_ = dir + "/alerts.txt";
        std::ifstream f(file_, std::ios::binary);
        std::string line;
        size_t lines = 0;
        while (std::getline(f, line)) {
            ++lines;
            size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
            if (b == std::string::npos) continue;
            Event e;
            e.t = std::atoll(line.substr(0, a).c_str());
            e.level = std::atoi(line.substr(a + 1, b - a - 1).c_str());
            e.text = line.substr(b + 1);
            ev_.push_back(e);
            if (ev_.size() > kKeep) ev_.pop_front();
        }
        f.close();
        if (lines > 4 * kKeep) {                      // keep the file short: write back what is kept
            std::ofstream o(file_, std::ios::binary | std::ios::trunc);
            for (const Event& e : ev_) o << e.t << '\t' << e.level << '\t' << e.text << '\n';
        }
        std::ifstream c(cfgFile_, std::ios::binary);
        while (std::getline(c, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.compare(0, 4, "url=") == 0) cfg_.url = line.substr(4);
            else if (line.compare(0, 6, "level=") == 0) cfg_.minLevel = std::atoi(line.substr(6).c_str()) >= 2 ? 2 : 1;
        }
    }
    // `notify` is the level the alert goes out at when it differs from the
    // one in the log: "back to normal" is logged as information but sent to
    // whoever was told about the problem.
    void add(int level, const std::string& text, const std::string& station = std::string(), int notify = -1) {
        Event e;
        e.t = int64_t(std::time(nullptr));
        e.level = level;
        e.text = text;
        AlertConfig cfg;
        {
            std::lock_guard<std::mutex> g(mu_);
            ev_.push_back(e);
            if (ev_.size() > kKeep) ev_.pop_front();
            if (!file_.empty()) {
                std::ofstream o(file_, std::ios::binary | std::ios::app);
                o << e.t << '\t' << e.level << '\t' << e.text << '\n';
            }
            cfg = cfg_;
        }
        std::printf("%s: %s\n", levelName(level), text.c_str());
        std::fflush(stdout);
        if (!cfg.url.empty() && (notify < 0 ? level : notify) >= cfg.minLevel) sendWebhook(cfg.url, station, e);
    }
    std::string json() {
        std::lock_guard<std::mutex> g(mu_);
        std::string o = "[";
        for (auto it = ev_.rbegin(); it != ev_.rend(); ++it)             // newest first
            o += std::string(o.size() > 1 ? "," : "") + "{\"t\":" + std::to_string(it->t) + ",\"level\":" + std::to_string(it->level) + ",\"text\":" + jsonText(it->text) + "}";
        return o + "]";
    }
    AlertConfig config() { std::lock_guard<std::mutex> g(mu_); return cfg_; }
    bool setConfig(const AlertConfig& c) {
        std::lock_guard<std::mutex> g(mu_);
        cfg_ = c;
        std::ofstream o(cfgFile_, std::ios::binary | std::ios::trunc);
        o << "url=" << c.url << "\nlevel=" << c.minLevel << "\n";
        return bool(o);
    }

private:
    std::mutex mu_;
    std::deque<Event> ev_;
    std::string file_, cfgFile_;
    AlertConfig cfg_;
};

} // namespace insight
