// Sound-card input and output through miniaudio.
//
//   inputs   48 kHz stereo, any number       -> the input router
//   outputs  any number, each carrying one of:
//              fm      48 kHz stereo, as an FM receiver hears it
//              dab     48 kHz stereo for a DAB encoder
//              stream  48 kHz stereo for a streaming encoder
//              mpx     192 kHz composite for an FM exciter (both channels)
//
// Each device has a lock-free ring between its callback and the processing
// thread.  Devices on different clocks drift against each other; when a ring
// runs dry or fills up the event is counted (xruns) and the ring re-primes.
#pragma once
#include "airproc/processor.h"
#include "miniaudio.h"
#include "ring.h"
#include <atomic>
#include <cctype>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

class AudioIo {
public:
    enum Source { kFm = 0, kStream = 1, kDab = 2, kMpx = 3, kMic1 = 4, kMicMix = 8, kCue = 9 };   // 4..7 = microphones 1 to 4
    struct OutSpec { std::string device; int source = kFm; };
    struct Config {
        std::string backend;                 // "" = system default, "null" = no hardware (testing)
        std::vector<std::string> inDevices;  // name, part of a name, or index
        std::vector<OutSpec> outs;
    };
    static const char* sourceName(int s) {
        static const char* mic[5] = {"Microphone 1", "Microphone 2", "Microphone 3", "Microphone 4", "Microphone mix"};
        if (s >= kMic1 && s <= kMicMix) return mic[s - kMic1];
        if (s == kCue) return "Presenter monitor";
        return s == kMpx ? "MPX" : s == kStream ? "Streaming" : s == kDab ? "DAB" : "FM monitor";
    }
    // The two channels of one output signal (not MPX).  A microphone is the same on both.
    static void stereoOf(const airproc::Output& o, int source, const std::vector<float>*& L, const std::vector<float>*& R) {
        if (source >= kMic1 && source <= kMicMix) { L = R = source == kMicMix ? &o.micMix : &o.mic[source - kMic1]; return; }
        if (source == kCue) { L = &o.cueL; R = &o.cueR; return; }
        L = source == kStream ? &o.streamL : source == kDab ? &o.dabL : &o.monL;
        R = source == kStream ? &o.streamR : source == kDab ? &o.dabR : &o.monR;
    }
    static bool parseSource(const std::string& s, int& out) {
        if (s == "fm") out = kFm; else if (s == "stream") out = kStream; else if (s == "dab") out = kDab; else if (s == "mpx") out = kMpx;
        else if (s == "micmix") out = kMicMix;
        else if (s == "cue") out = kCue;
        else if (s.size() == 4 && s.compare(0, 3, "mic") == 0 && s[3] >= '1' && s[3] <= '4') out = kMic1 + (s[3] - '1');
        else return false;
        return true;
    }

    ~AudioIo() { stop(); }

    static bool openContext(const std::string& backend, ma_context& ctx, std::string& err) {
        ma_backend nullOnly[] = {ma_backend_null};
        ma_result r = backend == "null" ? ma_context_init(nullOnly, 1, nullptr, &ctx) : ma_context_init(nullptr, 0, nullptr, &ctx);
        if (r != MA_SUCCESS) { err = std::string("audio system: ") + ma_result_description(r); return false; }
        return true;
    }

    static int listDevices(const std::string& backend) {
        ma_context ctx;
        std::string err;
        if (!openContext(backend, ctx, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
        ma_device_info *play, *cap;
        ma_uint32 nPlay, nCap;
        if (ma_context_get_devices(&ctx, &play, &nPlay, &cap, &nCap) != MA_SUCCESS) { ma_context_uninit(&ctx); return 1; }
        std::printf("Inputs (for --input device:<name or number>):\n");
        for (ma_uint32 i = 0; i < nCap; ++i) std::printf("  %u  %s%s\n", i, cap[i].name, cap[i].isDefault ? "  (default)" : "");
        std::printf("Outputs (for --output <fm|dab|stream|mpx>:<name or number>):\n");
        for (ma_uint32 i = 0; i < nPlay; ++i) std::printf("  %u  %s%s\n", i, play[i].name, play[i].isDefault ? "  (default)" : "");
        ma_context_uninit(&ctx);
        return 0;
    }

    // Opens what it can.  A device that cannot be opened stays in the list,
    // marked as not available, and is described in problems().
    void start(const Config& c) {
        std::string err;
        haveCtx_ = openContext(c.backend, ctx_, err);
        if (!haveCtx_ && (!c.inDevices.empty() || !c.outs.empty())) problems_.push_back(err);
        if (haveCtx_) {
            ma_device_info *play, *cap;
            ma_uint32 nPlay, nCap;
            if (ma_context_get_devices(&ctx_, &play, &nPlay, &cap, &nCap) == MA_SUCCESS) {
                for (ma_uint32 i = 0; i < nCap; ++i) inNames_.push_back(cap[i].name);
                for (ma_uint32 i = 0; i < nPlay; ++i) outNames_.push_back(play[i].name);
            }
        }
        for (const std::string& d : c.inDevices) {
            ins_.emplace_back(new Port(48000, 2, 24000));                  // 0.5 s
            Port& p = *ins_.back();
            p.capture = true;
            if (!haveCtx_ || !openDevice(p, d, true, err)) { p.name = d + " (not available)"; if (haveCtx_) problems_.push_back(err); }
        }
        for (const OutSpec& o : c.outs) {
            unsigned rate = o.source == kMpx ? 192000 : 48000;
            outs_.emplace_back(new Port(rate, 2, rate));                   // 1 s
            Port& p = *outs_.back();
            p.source = o.source;
            if (!haveCtx_ || !openDevice(p, o.device, false, err)) { p.name = o.device + " (not available)"; if (haveCtx_) problems_.push_back(err); continue; }
            if (o.source == kMpx && p.nativeRate != 192000)
                std::fprintf(stderr, "WARNING: the MPX device runs at %u Hz, not 192000. It is being resampled, which removes the\n"
                                     "         stereo subcarrier and RDS. Set the device to 192 kHz before using it on air.\n", p.nativeRate);
        }
        for (auto* v : {&ins_, &outs_})
            for (auto& p : *v)
                if (p->open && ma_device_start(&p->dev) != MA_SUCCESS) {
                    problems_.push_back("cannot start " + p->name);
                    ma_device_uninit(&p->dev);
                    p->open = false;
                    p->name += " (not available)";
                }
        for (size_t i = 0; i < outs_.size() && pace_ < 0; ++i) if (outs_[i]->open) pace_ = int(i);
    }
    const std::vector<std::string>& problems() const { return problems_; }
    const std::vector<std::string>& inputNames() const { return inNames_; }
    const std::vector<std::string>& outputNames() const { return outNames_; }

    void stop() {
        for (auto* v : {&ins_, &outs_})
            for (auto& p : *v)
                if (p->open) { ma_device_uninit(&p->dev); p->open = false; }
        if (haveCtx_) { ma_context_uninit(&ctx_); haveCtx_ = false; }
    }

    size_t captures() const { return ins_.size(); }
    const std::string& captureName(size_t i) const { return ins_[i]->name; }
    bool hasOutput() const { return pace_ >= 0; }
    long long xruns() const {
        long long n = 0;
        for (auto* v : {&ins_, &outs_}) for (auto& p : *v) n += p->xruns.load();
        return n;
    }
    struct OutInfo { std::string device, source; long long xruns; double peak; unsigned nativeRate; bool open; };
    // Names of the outputs that are not open.  Unlike outputs(), leaves the level readings alone.
    std::vector<std::string> closedOutputs() const {
        std::vector<std::string> v;
        for (auto& p : outs_) if (!p->open) v.push_back(p->name);
        return v;
    }
    std::vector<OutInfo> outputs() const {
        std::vector<OutInfo> v;
        for (auto& p : outs_) v.push_back({p->name, sourceName(p->source), p->xruns.load(), double(p->peak.exchange(0)), p->nativeRate, p->open});
        return v;
    }

    // One line per device: what the callbacks have actually carried.
    std::string stats() const {
        std::string s;
        char b[200];
        for (auto* v : {&ins_, &outs_})
            for (auto& p : *v) {
                if (!p->open) continue;
                std::snprintf(b, sizeof b, "%s%s: %lld frames, %lld silent, native %u Hz, period %u frames",
                              s.empty() ? "" : " ; ", p->name.c_str(), p->frames.load(), p->silent.load(), p->nativeRate,
                              p->capture ? p->dev.capture.internalPeriodSizeInFrames : p->dev.playback.internalPeriodSizeInFrames);
                s += b;
            }
        return s;
    }

    // Takes n frames from capture device idx.  The processing loop runs on
    // another clock (an output device or the system clock), so the ring is
    // kept between a small cushion and a quarter of a second: when it runs
    // dry we wait for the cushion again, when it grows we skip ahead.
    bool readCapture(size_t idx, float* l, float* r, size_t n) {
        Port& p = *ins_[idx];
        if (!p.open) return false;
        size_t av = p.ring.avail() / 2;
        if (!p.readPrimed) {
            if (av < n + 960) return false;
            p.readPrimed = true;
        }
        if (av > 12000) { p.ring.drop((av - 2400) * 2); ++p.xruns; }
        tmp_.resize(n * 2);
        if (!p.ring.read(tmp_.data(), n * 2)) { p.readPrimed = false; ++p.xruns; return false; }
        for (size_t i = 0; i < n; ++i) { l[i] = tmp_[2 * i]; r[i] = tmp_[2 * i + 1]; }
        return true;
    }
    // Frames the pace output's sound card has asked for so far.  A card that has stopped (unplugged, driver gone) stops asking.
    long long paceAsked() const { return pace_ < 0 ? 0 : outs_[size_t(pace_)]->frames.load(); }
    // Frames queued for the first output, which sets the pace (48 kHz frames).
    size_t queuedFrames() const {
        if (pace_ < 0) return 0;
        const Port& p = *outs_[size_t(pace_)];
        return p.ring.avail() / 2 / (p.rate / 48000);
    }
    void write(const airproc::Output& o) {
        for (auto& p : outs_) {
            if (!p->open) continue;
            if (p->source == kMpx) {
                tmp_.resize(o.mpx.size() * 2);
                for (size_t i = 0; i < o.mpx.size(); ++i) tmp_[2 * i] = tmp_[2 * i + 1] = o.mpx[i];
            } else {
                const std::vector<float> *pl, *pr;
                stereoOf(o, p->source, pl, pr);
                const std::vector<float> &L = *pl, &R = *pr;
                tmp_.resize(L.size() * 2);
                for (size_t i = 0; i < L.size(); ++i) { tmp_[2 * i] = L[i]; tmp_[2 * i + 1] = R[i]; }
            }
            push(*p, tmp_);
        }
    }

private:
    struct Port {
        Port(unsigned rate_, unsigned ch_, size_t frames) : rate(rate_), ch(ch_), ring(frames * ch_) {}
        unsigned rate, ch, nativeRate = 0;
        SampleRing ring;
        ma_device dev;
        bool open = false, capture = false, readPrimed = false;
        int source = 0;
        std::atomic<bool> primed{false};
        std::atomic<bool> skip{false};          // the queue overflowed: the callback drops half of it
        std::atomic<long long> xruns{0};
        std::atomic<long long> frames{0};       // frames the device has asked for
        std::atomic<long long> silent{0};       // of those, frames we filled with silence
        mutable std::atomic<float> peak{0};             // largest sample handed to / taken from the device
        std::string name;
    };

    void push(Port& p, const std::vector<float>& data) {
        if (!p.ring.write(data.data(), data.size())) {         // device is slower than we are: skip ahead
            // Only the reading side may move the ring's read position, so the
            // device callback is asked to do the skipping; this block is lost.
            p.skip.store(true, std::memory_order_release);
            ++p.xruns;
        }
    }

    static void callback(ma_device* dev, void* output, const void* input, ma_uint32 frames) {
        Port* p = static_cast<Port*>(dev->pUserData);
        size_t n = size_t(frames) * p->ch;
        p->frames += frames;
        auto notePeak = [p, n](const float* d) {
            float m = p->peak.load(std::memory_order_relaxed);
            for (size_t i = 0; i < n; ++i) { float v = d[i] < 0 ? -d[i] : d[i]; if (v > m) m = v; }
            p->peak.store(m, std::memory_order_relaxed);
        };
        if (p->capture) {
            if (input) { notePeak(static_cast<const float*>(input)); if (!p->ring.write(static_cast<const float*>(input), n)) ++p->xruns; }
            return;
        }
        float* out = static_cast<float*>(output);
        if (p->skip.exchange(false, std::memory_order_acq_rel)) p->ring.drop(p->ring.avail() / 2 / p->ch * p->ch);
        size_t prime = size_t(p->rate) * p->ch * 40 / 1000;     // 40 ms before (re)starting
        if (!p->primed.load(std::memory_order_relaxed)) {
            if (p->ring.avail() < prime + n) { for (size_t i = 0; i < n; ++i) out[i] = 0; p->silent += frames; return; }
            p->primed = true;
        }
        if (!p->ring.read(out, n)) {
            for (size_t i = 0; i < n; ++i) out[i] = 0;
            p->silent += frames;
            p->primed = false;
            ++p->xruns;
            return;
        }
        notePeak(out);
    }

    static std::string lower(std::string s) { for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c))); return s; }

    bool openDevice(Port& p, const std::string& want, bool capture, std::string& err) {
        ma_device_info *play, *cap;
        ma_uint32 nPlay, nCap;
        if (ma_context_get_devices(&ctx_, &play, &nPlay, &cap, &nCap) != MA_SUCCESS) { err = "cannot list audio devices"; return false; }
        ma_device_info* list = capture ? cap : play;
        ma_uint32 count = capture ? nCap : nPlay;
        int pick = -1;
        bool digits = !want.empty();
        for (char ch : want) if (!std::isdigit(static_cast<unsigned char>(ch))) digits = false;
        if (digits && ma_uint32(std::atoi(want.c_str())) < count) pick = std::atoi(want.c_str());
        for (ma_uint32 i = 0; pick < 0 && i < count; ++i)
            if (lower(list[i].name) == lower(want)) pick = int(i);
        for (ma_uint32 i = 0; pick < 0 && i < count; ++i)
            if (lower(list[i].name).find(lower(want)) != std::string::npos) pick = int(i);
        if (want == "default")
            for (ma_uint32 i = 0; i < count; ++i) if (list[i].isDefault) pick = int(i);
        if (pick < 0) { err = "no " + std::string(capture ? "input" : "output") + " device matches \"" + want + "\" (see --list-devices)"; return false; }

        ma_device_config cfg = ma_device_config_init(capture ? ma_device_type_capture : ma_device_type_playback);
        cfg.sampleRate = p.rate;
        cfg.periodSizeInMilliseconds = 10;
        cfg.dataCallback = callback;
        cfg.pUserData = &p;
        if (capture) { cfg.capture.pDeviceID = &list[pick].id; cfg.capture.format = ma_format_f32; cfg.capture.channels = p.ch; }
        else         { cfg.playback.pDeviceID = &list[pick].id; cfg.playback.format = ma_format_f32; cfg.playback.channels = p.ch; }
        p.capture = capture;
        p.name = list[pick].name;
        ma_result r = ma_device_init(&ctx_, &cfg, &p.dev);
        if (r != MA_SUCCESS) { err = "cannot open " + p.name + ": " + ma_result_description(r); return false; }
        p.open = true;
        p.nativeRate = capture ? p.dev.capture.internalSampleRate : p.dev.playback.internalSampleRate;
        return true;
    }

    ma_context ctx_;
    bool haveCtx_ = false;
    int pace_ = -1;                              // the open output that sets the pace
    std::vector<std::string> problems_, inNames_, outNames_;
    std::vector<std::unique_ptr<Port>> ins_, outs_;
    std::vector<float> tmp_;
};
