// The microphones' low-delay path.
//
// Ordinarily the microphone chain runs in the processing loop with everything
// else: 10 ms blocks, a cushion on the way in and a queue on the way out,
// about a tenth of a second in all.  A presenter cannot listen to their own
// voice that late.  Here the chain runs inside the sound card's own thread
// instead, on a device opened for input and output together with a small
// buffer: what comes in is processed and handed straight back, with nothing
// queued in between.
//
// The processing loop still gets everything, late, through a ring: for the
// meters, Listen, and any other output that carries a microphone.
// Microphones that are not on this sound card are fed in from the loop the
// same way; they take part in the mix and the ducking but are not low-delay.
// The loop and this sound card are on different clocks: both rings are
// resampled by a few parts per million to stay level (drift.h).
#pragma once
#include "airproc/mic.h"
#include "drift.h"
#include "ring.h"
#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

class MicFast {
public:
    static constexpr int kTap = 9;           // per frame to the loop: 4 inputs, 4 outputs, the mix
    static constexpr size_t kChunk = 512;
    // Runs the bank: in[m] = n samples or null; fills out[0..3] and mix.
    using Run = std::function<void(const float* const*, size_t, std::vector<float>*, std::vector<float>&, airproc::MicBankMeters&)>;

    // pick[m]: 0 left, 1 right, 2 both of the sound card's input; -1 = not on it.
    // fed[m]: that microphone comes from the processing loop (feed()).
    // source: 0..3 = that microphone on the output, 4 = the mix.
    MicFast(Run run, const int pick[4], const bool fed[4], int source) : run_(std::move(run)), source_(source), tap_(size_t(kTap) * 48000), tapReader_(tapOpt()) {
        for (int m = 0; m < 4; ++m) {
            pick_[m] = pick[m]; fed_[m] = fed[m];
            in_[m].assign(kChunk, 0.0f);
            out_[m].reserve(kChunk);
            if (fed_[m]) { feed_[m].reset(new SampleRing(24000)); writer_[m].reset(new DriftWriter(1, 48000, 0.015, 600)); prime_[m] = writer_[m]->heldFrames(); }
        }
        mix_.reserve(kChunk);
        frame_.assign(kChunk * kTap, 0.0f);
    }

    // ---- sound card thread ----
    void audio(const float* in, float* out, size_t frames) {
        for (size_t at = 0; at < frames; at += kChunk) {
            const size_t n = std::min(kChunk, frames - at);
            const float* src = in + 2 * at;
            const float* mic[4];
            for (int m = 0; m < 4; ++m) {
                mic[m] = nullptr;
                float* d = in_[m].data();
                if (pick_[m] >= 0) {
                    if (pick_[m] == 2) for (size_t i = 0; i < n; ++i) d[i] = 0.5f * (src[2 * i] + src[2 * i + 1]);
                    else for (size_t i = 0; i < n; ++i) d[i] = src[2 * i + size_t(pick_[m])];
                    mic[m] = d;
                } else if (fed_[m]) {
                    SampleRing& r = *feed_[m];
                    if (skip_[m].exchange(false, std::memory_order_acq_rel)) { r.drop(r.avail()); fedPrimed_[m] = false; }   // far too much queued: start again
                    if (!fedPrimed_[m] && r.avail() >= n + prime_[m].load(std::memory_order_relaxed)) fedPrimed_[m] = true;       // the loop writes 10 ms at a time
                    if (fedPrimed_[m] && r.read(d, n)) mic[m] = d;
                    else { if (fedPrimed_[m]) { ++slips_; ++dry_[m]; } fedPrimed_[m] = false; }
                }
            }
            airproc::MicBankMeters now;
            run_(mic, n, out_, mix_, now);
            const float* play = source_ >= 4 ? mix_.data() : out_[source_].data();
            float* o = out + 2 * at;
            for (size_t i = 0; i < n; ++i) o[2 * i] = o[2 * i + 1] = play[i];
            float* f = frame_.data();
            for (size_t i = 0; i < n; ++i, f += kTap) {
                for (int m = 0; m < 4; ++m) { f[m] = mic[m] ? mic[m][i] : 0.0f; f[4 + m] = out_[m][i]; }
                f[8] = mix_[i];
            }
            if (!tap_.write(frame_.data(), n * kTap)) ++lost_;
            if (mMu_.try_lock()) {                                                     // never waits: a reading is skipped instead
                worst(acc_, now, accN_ == 0);
                ++accN_;
                mMu_.unlock();
            }
        }
        frames_ += (long long)frames;
    }

    // ---- processing loop ----
    void feed(int m, const float* x, size_t n) {
        if (!fed_[m]) return;
        if (!writer_[m]->push(*feed_[m], x, n, fedPrimed_[m].load(std::memory_order_relaxed), dry_[m].load(std::memory_order_relaxed))) { skip_[m] = true; ++slips_; }
        prime_[m].store(writer_[m]->heldFrames(), std::memory_order_relaxed);
    }
    // n frames of everything, as it was a moment ago.  False (and silence) while there is none.
    bool take(size_t n, std::vector<float> in[4], std::vector<float> out[4], std::vector<float>& mix, airproc::MicBankMeters& meters) {
        for (int m = 0; m < 4; ++m) { in[m].assign(n, 0.0f); out[m].assign(n, 0.0f); }
        mix.assign(n, 0.0f);
        {
            std::lock_guard<std::mutex> g(mMu_);
            if (accN_) { last_ = acc_; accN_ = 0; }
            meters = last_;
        }
        buf_.resize(n * kTap);
        if (!tapReader_.pullFrames(tap_, buf_.data(), n, true, frames_.load() > 0)) return false;
        const float* f = buf_.data();
        for (size_t i = 0; i < n; ++i, f += kTap) {
            for (int m = 0; m < 4; ++m) { in[m][i] = f[m]; out[m][i] = f[4 + m]; }
            mix[i] = f[8];
        }
        return true;
    }
    bool onCard(int m) const { return pick_[m] >= 0; }
    long long frames() const { return frames_.load(); }
    long long slips() const { return slips_.load() + lost_.load() + tapReader_.slips(); }
    double ppm() const { return tapReader_.ppm(); }       // + = the sound card is fast against the processing

private:
    // Meters are the worst case over a stretch; gains that are simply "now" take the newest.
    static void worst(airproc::MicBankMeters& a, const airproc::MicBankMeters& b, bool first) {
        if (first) { a = b; return; }
        for (int m = 0; m < 4; ++m) {
            airproc::MicMeters& x = a.mic[m];
            const airproc::MicMeters& y = b.mic[m];
            x.inPeak = std::max(x.inPeak, y.inPeak); x.outPeak = std::max(x.outPeak, y.outPeak);
            for (int k = 0; k < airproc::kMicBands; ++k) { x.gateGr[k] = std::max(x.gateGr[k], y.gateGr[k]); x.compGr[k] = std::max(x.compGr[k], y.compGr[k]); }
            x.deessGr = std::max(x.deessGr, y.deessGr); x.limGr = std::max(x.limGr, y.limGr);
            x.deessHz = y.deessHz; x.levGainDb = y.levGainDb; x.duckDb = y.duckDb;
        }
        a.mixPeak = std::max(a.mixPeak, b.mixPeak); a.mixLimGr = std::max(a.mixLimGr, b.mixLimGr);
    }

    Run run_;
    int pick_[4], source_;
    static DriftReader::Opt tapOpt() { DriftReader::Opt o; o.target = 0.010; o.ch = kTap; return o; }
    bool fed_[4];
    std::atomic<bool> fedPrimed_[4] = {{false}, {false}, {false}, {false}}, skip_[4] = {{false}, {false}, {false}, {false}};
    std::atomic<long long> dry_[4] = {{0}, {0}, {0}, {0}};
    std::atomic<size_t> prime_[4] = {{720}, {720}, {720}, {720}};
    std::unique_ptr<DriftWriter> writer_[4];
    std::unique_ptr<SampleRing> feed_[4];
    std::vector<float> in_[4], out_[4], mix_, frame_;
    SampleRing tap_;
    DriftReader tapReader_;
    std::vector<float> buf_;
    std::mutex mMu_;
    airproc::MicBankMeters acc_, last_;
    int accN_ = 0;
    std::atomic<long long> frames_{0}, slips_{0}, lost_{0};
};
