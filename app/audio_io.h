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
// thread.  The first output sets the pace of the processing.  Every other
// device is on a clock of its own: its audio is resampled by a few parts per
// million so that its ring stays at one level (drift.h).  A ring that still
// runs dry or fills up (the computer was held up) is counted (xruns) and
// re-primes.
#pragma once
#include "airproc/processor.h"
#include "miniaudio.h"
#include "drift.h"
#include "ring.h"
#include <chrono>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class AudioIo {
public:
    enum Source { kFm = 0, kStream = 1, kDab = 2, kMpx = 3, kMic1 = 4, kMicMix = 8, kCue = 9 };   // 4..7 = microphones 1 to 4
    // fastFrames > 0: this output and the input device fastCapture are opened
    // together as one device with a buffer of that many frames, and Config::fast
    // is called from the sound card's own thread to turn input into output.
    // Nothing is queued in between, which is what keeps the delay to a few
    // milliseconds.  One such output at most.
    struct OutSpec { std::string device; int source = kFm; std::string fastCapture; int fastFrames = 0; };
    struct FastInfo { bool wanted = false, open = false; std::string capture, playback, error; unsigned inPeriod = 0, outPeriod = 0, inRate = 0, outRate = 0; long long frames = 0; };
    struct Config {
        std::string backend;                 // "" = system default, "null" = no hardware (testing)
        std::vector<std::string> inDevices;  // name, part of a name, or index
        std::vector<OutSpec> outs;
        std::function<void(const float* in, float* out, size_t frames)> fast;    // both interleaved stereo, 48 kHz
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
            if (o.fastFrames > 0 && c.fast && !fast_) {
                fast_ = c.fast;
                fastInfo_.wanted = true;
                p.owner = this;
                if (haveCtx_ && openDuplex(p, o.device, o.fastCapture, o.fastFrames, err)) { p.fast = true; continue; }
                fastInfo_.error = haveCtx_ ? err : "no audio system";
                // The input it would have opened is opened the ordinary way instead.
                ins_.emplace_back(new Port(48000, 2, 24000));
                ins_.back()->capture = true;
                fastFallback_ = int(ins_.size()) - 1;
                if (!haveCtx_ || !openDevice(*ins_.back(), o.fastCapture, true, err)) { ins_.back()->name = o.fastCapture + " (not available)"; if (haveCtx_) problems_.push_back(err); }
                problems_.push_back("Low delay for the microphones could not be started (" + fastInfo_.error + "). They run the ordinary way, about a tenth of a second behind.");
                fast_ = nullptr;
            }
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
        for (size_t i = 0; i < outs_.size() && pace_ < 0; ++i) if (outs_[i]->open && !outs_[i]->fast) pace_ = int(i);
        // Every other output follows its own card's clock.  A composite output
        // is held to 100 ppm: more would move the 19 kHz pilot by over 2 Hz.
        for (size_t i = 0; i < outs_.size(); ++i) {
            Port& p = *outs_[i];
            if (!p.open || p.fast || int(i) == pace_) continue;
            p.writer.reset(new DriftWriter(p.ch, p.rate, 0.050, p.source == kMpx ? 100 : 600));
            p.prime.store(p.writer->heldFrames() * p.ch);
        }
        for (auto& p : outs_) if (p->fast && !p->open) { fastInfo_.open = false; fastInfo_.error = "the device would not start"; }
    }
    // The low-delay microphone path: whether it is running and the buffers the sound card gave it.
    FastInfo fastInfo() const {
        FastInfo f = fastInfo_;
        for (auto& p : outs_) if (p->fast) { f.open = p->open; f.frames = p->frames.load(); }
        return f;
    }
    int fastFallbackCapture() const { return fastFallback_; }
    bool fastRunning() const { for (auto& p : outs_) if (p->fast && p->open) return true; return false; }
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
        for (auto* v : {&ins_, &outs_}) for (auto& p : *v) n += p->xruns.load() + p->reader.slips();
        return n;
    }
    struct OutInfo { std::string device, source; long long xruns; double peak; unsigned nativeRate; bool open; bool follows; double ppm, heldMs; };
    struct InInfo { long long xruns; double ppm, heldMs; bool open; };
    InInfo captureInfo(size_t i) const { const Port& p = *ins_[i]; return {p.xruns.load() + p.reader.slips(), p.reader.ppm(), p.reader.heldMs(), p.open}; }
    // Names of the outputs that are not open.  Unlike outputs(), leaves the level readings alone.
    std::vector<std::string> closedOutputs() const {
        std::vector<std::string> v;
        for (auto& p : outs_) if (!p->open) v.push_back(p->name);
        return v;
    }
    std::vector<OutInfo> outputs() const {
        std::vector<OutInfo> v;
        for (auto& p : outs_) v.push_back({p->name, sourceName(p->source), p->xruns.load(), double(p->peak.exchange(0)), p->nativeRate, p->open,
                                           bool(p->writer), p->writer ? p->writer->ppm() : 0.0, p->writer ? p->writer->heldMs() : 0.0});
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

    // Takes n frames from capture device idx.  The card runs on its own clock:
    // its audio is resampled to the processing loop's (see DriftReader).
    bool readCapture(size_t idx, float* l, float* r, size_t n) {
        Port& p = *ins_[idx];
        if (!p.open) return false;
        bool arriving = nowNs() - p.lastCb.load(std::memory_order_relaxed) < 100000000LL;
        return p.reader.pull(p.ring, l, r, n, arriving, p.frames.load(std::memory_order_relaxed) > 0);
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
            if (!p->open || p->fast) continue;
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
        bool fast = false;                      // input and output in one: see OutSpec
        AudioIo* owner = nullptr;
        int source = 0;
        std::atomic<bool> primed{false};
        std::atomic<size_t> prime{0};           // samples queued before the device starts playing (0 = 40 ms)
        std::atomic<long long> dry{0};          // times the device found the queue empty
        std::atomic<int64_t> lastCb{0};         // when the capture callback last ran
        DriftReader reader{0.020};              // inputs
        std::unique_ptr<DriftWriter> writer;    // outputs that do not set the pace
        std::atomic<bool> skip{false};          // the queue overflowed: the callback drops half of it
        std::atomic<long long> xruns{0};
        std::atomic<long long> frames{0};       // frames the device has asked for
        std::atomic<long long> silent{0};       // of those, frames we filled with silence
        mutable std::atomic<float> peak{0};             // largest sample handed to / taken from the device
        std::string name;
    };

    static int64_t nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

    void push(Port& p, const std::vector<float>& data) {
        bool ok = p.writer ? p.writer->push(p.ring, data.data(), data.size() / p.ch, p.primed.load(std::memory_order_relaxed), p.dry.load(std::memory_order_relaxed))
                           : p.ring.write(data.data(), data.size());
        if (p.writer) p.prime.store(p.writer->heldFrames() * p.ch, std::memory_order_relaxed);
        if (!ok) {                                             // device is slower than we are: skip ahead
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
            p->lastCb.store(nowNs(), std::memory_order_relaxed);
            if (input) { notePeak(static_cast<const float*>(input)); if (!p->ring.write(static_cast<const float*>(input), n)) ++p->xruns; }
            return;
        }
        float* out = static_cast<float*>(output);
        if (p->skip.exchange(false, std::memory_order_acq_rel)) {
            if (p->prime.load(std::memory_order_relaxed)) { p->ring.drop(p->ring.avail() / p->ch * p->ch); p->primed = false; }   // a following output: start again from its cushion
            else p->ring.drop(p->ring.avail() / 2 / p->ch * p->ch);
        }
        size_t prime = p->prime.load(std::memory_order_relaxed);
        if (!prime) prime = size_t(p->rate) * p->ch * 40 / 1000;     // 40 ms before (re)starting
        if (!p->primed.load(std::memory_order_relaxed)) {
            if (p->ring.avail() < prime + n) { for (size_t i = 0; i < n; ++i) out[i] = 0; p->silent += frames; return; }
            // A following output starts from exactly its cushion: what came in
            // one go while it was still silent (the loop fills the pace card's
            // queue at once on starting) is left out, oldest first.  Nothing
            // has been played yet, so nothing is heard.
            if (p->prime.load(std::memory_order_relaxed)) p->ring.drop((p->ring.avail() - (prime + n)) / p->ch * p->ch);
            p->primed = true;
        }
        if (!p->ring.read(out, n)) {
            for (size_t i = 0; i < n; ++i) out[i] = 0;
            p->silent += frames;
            p->primed = false;
            ++p->xruns;
            ++p->dry;
            return;
        }
        notePeak(out);
    }

    static void fastCallback(ma_device* dev, void* output, const void* input, ma_uint32 frames) {
        Port* p = static_cast<Port*>(dev->pUserData);
        float* out = static_cast<float*>(output);
        size_t n = size_t(frames) * 2;
        p->frames += frames;
        if (!input || !p->owner->fast_) { for (size_t i = 0; i < n; ++i) out[i] = 0; p->silent += frames; return; }
        p->owner->fast_(static_cast<const float*>(input), out, frames);
        float m = p->peak.load(std::memory_order_relaxed);
        for (size_t i = 0; i < n; ++i) { float v = out[i] < 0 ? -out[i] : out[i]; if (v > m) m = v; }
        p->peak.store(m, std::memory_order_relaxed);
    }

    static int pickDevice(ma_device_info* list, ma_uint32 count, const std::string& want) {
        int pick = -1;
        bool digits = !want.empty();
        for (char ch : want) if (!std::isdigit(static_cast<unsigned char>(ch))) digits = false;
        if (digits && ma_uint32(std::atoi(want.c_str())) < count) pick = std::atoi(want.c_str());
        for (ma_uint32 i = 0; pick < 0 && i < count; ++i) if (lower(list[i].name) == lower(want)) pick = int(i);
        for (ma_uint32 i = 0; pick < 0 && i < count; ++i) if (lower(list[i].name).find(lower(want)) != std::string::npos) pick = int(i);
        if (want == "default") for (ma_uint32 i = 0; i < count; ++i) if (list[i].isDefault) pick = int(i);
        return pick;
    }
    bool openDuplex(Port& p, const std::string& wantOut, const std::string& wantIn, int frames, std::string& err) {
        ma_device_info *play, *cap;
        ma_uint32 nPlay, nCap;
        if (ma_context_get_devices(&ctx_, &play, &nPlay, &cap, &nCap) != MA_SUCCESS) { err = "cannot list audio devices"; return false; }
        int po = pickDevice(play, nPlay, wantOut), pi = pickDevice(cap, nCap, wantIn);
        if (po < 0) { err = "no output device matches \"" + wantOut + "\""; return false; }
        if (pi < 0) { err = "no input device matches \"" + wantIn + "\""; return false; }
        ma_device_config cfg = ma_device_config_init(ma_device_type_duplex);
        cfg.sampleRate = 48000;
        cfg.periodSizeInFrames = ma_uint32(frames);
        cfg.performanceProfile = ma_performance_profile_low_latency;
        cfg.noPreSilencedOutputBuffer = MA_TRUE;
        cfg.dataCallback = fastCallback;
        cfg.pUserData = &p;
        cfg.capture.pDeviceID = &cap[pi].id; cfg.capture.format = ma_format_f32; cfg.capture.channels = 2;
        cfg.playback.pDeviceID = &play[po].id; cfg.playback.format = ma_format_f32; cfg.playback.channels = 2;
        p.name = play[po].name;
        ma_result r = ma_device_init(&ctx_, &cfg, &p.dev);
        if (r != MA_SUCCESS) { err = "cannot open " + std::string(cap[pi].name) + " with " + p.name + ": " + ma_result_description(r); return false; }
        p.open = true;
        p.nativeRate = p.dev.playback.internalSampleRate;
        fastInfo_.capture = cap[pi].name; fastInfo_.playback = p.name;
        fastInfo_.inPeriod = p.dev.capture.internalPeriodSizeInFrames; fastInfo_.outPeriod = p.dev.playback.internalPeriodSizeInFrames;
        fastInfo_.inRate = p.dev.capture.internalSampleRate; fastInfo_.outRate = p.dev.playback.internalSampleRate;
        return true;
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
    std::function<void(const float*, float*, size_t)> fast_;
    FastInfo fastInfo_;
    int fastFallback_ = -1;
    std::vector<std::string> problems_, inNames_, outNames_;
    std::vector<std::unique_ptr<Port>> ins_, outs_;
    std::vector<float> tmp_;
};
