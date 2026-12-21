// Web stream input: an http:// or https:// audio stream (Icecast, Shoutcast,
// HLS, anything ffmpeg can open) decoded to 48 kHz stereo.
//
// ffmpeg does the fetching and decoding and is read through a pipe.  It is
// stopped and started again when it ends or when nothing has arrived for
// eight seconds: left alone it can sit on a dead connection for ever.  An
// https server's certificate is checked.
//
// The station at the other end runs on its own clock, and a web stream comes
// in bursts: many seconds at once on connecting, then a block or a segment at
// a time.  Everything that arrives is kept here (up to 40 s), the level it
// settles at in the first half minute becomes the level held, and the audio
// is resampled by a few parts per million to hold it there (drift.h), slowly:
// the level is averaged over a minute.
#pragma once
#include "child.h"
#include "drift.h"
#include "ring.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class WebStreamIn {
public:
    static bool isWeb(const std::string& s) { return s.compare(0, 7, "http://") == 0 || s.compare(0, 8, "https://") == 0; }
    static bool valid(const std::string& s, std::string& err) {
        for (unsigned char c : s) if (c <= ' ' || c == '"' || c >= 0x7F) { err = "the stream address cannot contain spaces or quote marks: " + s; return false; }
        if (s.size() < 12) { err = "the stream address is too short: " + s; return false; }
        return true;
    }
    static std::string labelOf(const std::string& url) {
        std::string s = url.substr(url.find("//") + 2);
        size_t at = s.find('@'), slash = s.find('/');
        if (at != std::string::npos && (slash == std::string::npos || at < slash)) s.erase(0, at + 1);      // never show a password
        size_t q = s.find('?');
        if (q != std::string::npos) s.erase(q);
        return "Web stream " + s;
    }

    WebStreamIn(std::string url, std::string ffmpeg) : url_(std::move(url)), ffmpeg_(std::move(ffmpeg)), ring_(48000 * 2 * 40), follow_(DriftReader::webOpt()) {}
    ~WebStreamIn() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    void start() { thread_ = std::thread([this] { run(); }); }
    std::string label() const { return labelOf(url_); }

    bool pull(float* l, float* r, size_t n) {
        return follow_.pull(ring_, l, r, n, playing_.load(), true);
    }

    struct Info { std::string name, state; long long restarts; bool receiving; long long slips; double ppm, heldMs; };
    Info info() { std::lock_guard<std::mutex> g(mu_); return {label(), state_, restarts_.load(), playing_.load(), follow_.slips(), follow_.ppm(), follow_.heldMs()}; }

private:
    void setState(const std::string& s) { std::lock_guard<std::mutex> g(mu_); state_ = s; }
    void run() {
        std::vector<unsigned char> buf(16384 + 4);
        std::vector<float> pcm;
        while (!stop_) {
            PipedChild child;
            setState("Connecting");
            std::vector<std::string> cmd = {ffmpeg_, "-hide_banner", "-loglevel", "fatal", "-nostdin", "-reconnect", "1", "-reconnect_streamed", "1",
                                            "-reconnect_delay_max", "5"};
            // Only a secure address takes the certificate option: ffmpeg 6 refuses
            // to open a plain http one with it ("Option tls_verify not found").
            if (url_.compare(0, 6, "https:") == 0) { cmd.push_back("-tls_verify"); cmd.push_back("1"); }
            // A server that sends ffmpeg back to this computer's own page is not the operator (see otherSite in main.cpp).
            for (const char* a : {"-headers", "Sec-Fetch-Site: cross-site\r\n", "-i", url_.c_str(), "-vn", "-f", "s16le", "-ar", "48000", "-ac", "2", "pipe:1"}) cmd.push_back(a);
            if (!child.start(cmd, PipedChild::kRead)) setState("Cannot start ffmpeg");
            else {
                auto last = std::chrono::steady_clock::now();
                size_t held = 0;                           // bytes of an unfinished frame
                while (!stop_) {
                    long got = child.read(buf.data() + held, 16384, 500);
                    auto now = std::chrono::steady_clock::now();
                    if (got < 0) break;
                    if (got == 0) { if (now - last > std::chrono::seconds(8)) break; continue; }
                    last = now;
                    size_t bytes = held + size_t(got), frames = bytes / 4;
                    pcm.resize(frames * 2);
                    for (size_t i = 0; i < frames * 2; ++i) pcm[i] = float(int16_t(uint16_t(buf[2 * i]) | (uint16_t(buf[2 * i + 1]) << 8))) / 32768.0f;
                    held = bytes - frames * 4;
                    std::copy(buf.begin() + std::ptrdiff_t(frames * 4), buf.begin() + std::ptrdiff_t(bytes), buf.begin());
                    // A full ring means we are ahead of the processor: wait, and ffmpeg waits behind us.
                    while (!stop_ && !ring_.write(pcm.data(), pcm.size())) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    if (!playing_) { playing_ = true; follow_.resettle(); setState("Playing"); }
                }
                if (!stop_) { ++restarts_; setState(playing_ ? "Stream stopped, reconnecting" : "Cannot open the stream, trying again"); }
                playing_ = false;
            }
            for (int i = 0; i < 30 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    std::string url_, ffmpeg_;
    SampleRing ring_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, playing_{false};
    std::atomic<long long> restarts_{0};
    DriftReader follow_;
    std::mutex mu_;
    std::string state_ = "Starting";
};
