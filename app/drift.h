// Keeping two clocks together by resampling.
//
// Every sound card and every network stream runs on a clock of its own, a few
// parts per million away from the processing loop's.  Between the two there is
// always a queue.  Left alone it slowly fills or empties, and audio is then
// dropped or runs out.  Here the audio is resampled by that tiny amount
// instead, steered by how full the queue is, so the level holds and nothing is
// lost however long it runs.  (A sample-rate converter steered by its queue:
// the method of the single-chip converters of the early 1990s.)
#pragma once
#include "ring.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <vector>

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

// The steering: from how much is queued (seconds), the ratio to resample by
// (input frames used for each output frame).  Too full means the side filling
// the queue is fast, so more input is used for each output.  Critically
// damped.  With the usual settings 100 ppm of drift moves the level by 1.5 ms
// at most.
class DriftLoop {
public:
    //   avgSecs  how long the level is averaged over (both sides move in steps)
    //   kp       ratio change per second of level error
    explicit DriftLoop(double target, double maxPpm = 600, double avgSecs = 2.0, double kp = 0.05)
        : target_(target), avg_(target), max_(maxPpm * 1e-6), avgSecs_(avgSecs), kp_(kp) {}
    double step(double fill, double dt) {
        avg_ += (fill - avg_) * std::min(1.0, dt / avgSecs_);
        const double err = avg_ - target_, cap = std::min(0.0005, max_);
        integ_ += err * dt * kp_ * kp_ / 4;
        integ_ = std::max(-cap, std::min(cap, integ_));
        return std::max(1.0 - max_, std::min(1.0 + max_, 1.0 + err * kp_ + integ_));
    }
    void restart() { avg_ = target_; }                    // the drift learnt so far is kept
    bool grow(double by, double most) { if (target_ >= most) return false; target_ += by; return true; }
    void setTarget(double t) { target_ = avg_ = t; }
    double target() const { return target_; }
    double over() const { return avg_ - target_; }

private:
    double target_, avg_, integ_ = 0, max_, avgSecs_, kp_;
};

// The reading side of a queue filled by another clock: a sound-card input, a
// network stream, a web stream.  48 kHz, any number of channels.
class DriftReader {
public:
    struct Opt {
        double target = 0.020;      // seconds kept in hand
        double maxPpm = 600, avgSecs = 2.0, kp = 0.05;
        double over = 0.050;        // this much more than the target, on average: cut back (one slip)
        double hard = 0.250;        // this much queued at any moment: cut back
        double growBy = 0.010, growMost = 0.120;    // running out while audio still arrives: keep more
        // A source that arrives in bursts (a web stream sends many seconds at
        // once on connecting): for `settle` seconds the level is only measured,
        // and what it settles at, up to settleMost, becomes the level held.
        double settle = 0, settleMost = 0;
        unsigned ch = 2;
    };
    // How a web stream is followed.
    static Opt webOpt() {
        Opt o;
        o.target = 0.5;                    // half a second before (re)starting
        o.maxPpm = 300; o.avgSecs = 60; o.kp = 0.002;     // slow: 100 ppm of drift moves the level by 40 ms
        o.over = 1e9; o.hard = 36;         // only a queue that is nearly full is cut back
        o.growBy = 0.5; o.growMost = 5;
        o.settle = 30; o.settleMost = 30;
        return o;
    }
    explicit DriftReader(double target) : DriftReader(optOf(target)) {}
    explicit DriftReader(const Opt& o) : o_(o), rs_(o.ch), loop_(o.target, o.maxPpm, o.avgSecs, o.kp), floor_(o.target), held_(o.target * 1000.0) {}
    // Measure the level afresh (the source reconnected and sent a new burst).  Any thread.
    void resettle() { resettle_ = true; }
    // n frames interleaved, or false (silence) while there is not enough.
    //   arriving  audio is still coming in, so running out was not the source stopping
    //   count     running out counts as a slip (not before anything has ever arrived)
    bool pullFrames(SampleRing& ring, float* out, size_t n, bool arriving, bool count) {
        const double dt = double(n) / 48000.0;
        const unsigned ch = o_.ch;
        if (!primed_) {
            if (ring.avail() / ch + rs_.have() < n + size_t(floor_ * 48000.0)) return false;   // the cushion, before (re)starting
            primed_ = true;
            loop_.restart();
            if (o_.settle > 0) resettle_ = true;
        }
        auto queued = [&] { return (double(ring.avail() / ch) + double(rs_.have())) / 48000.0 - dt; };  // what this block will leave
        auto backTo = [&](double fill) {                  // far more queued than drift ever leaves: cut back, one slip
            ring.drop(std::min(size_t((fill - loop_.target()) * 48000.0), ring.avail() / ch) * ch);
            ++slips_;
            loop_.restart();
        };
        double fill = queued(), ratio = 1.0;
        if (resettle_.exchange(false)) { settleLeft_ = o_.settle; measured_ = 0; }
        if (settleLeft_ > 0) {                            // measuring: no steering yet
            if (settleLeft_ <= o_.settle / 2) measured_ += fill * dt / (o_.settle / 2);     // the plain average of the second half: the burst is in by then
            settleLeft_ -= dt;
            if (settleLeft_ <= 0) {
                loop_.setTarget(std::max(floor_, std::min(o_.settleMost, measured_)));
                held_ = loop_.target() * 1000.0;
                if (measured_ > o_.settleMost) backTo(fill);       // more arrived than is ever held: the rest is dropped
            }
        } else {
            if (fill > o_.hard) { backTo(fill); fill = queued(); }
            ratio = loop_.step(fill, dt);
            if (loop_.over() > o_.over) { backTo(fill); ratio = loop_.step(queued(), dt); }
        }
        size_t want = rs_.need(n, ratio);
        if (rs_.have() < want) {
            size_t more = want - rs_.have();
            tmp_.resize(more * ch);
            if (ring.read(tmp_.data(), more * ch)) rs_.feed(tmp_.data(), more);
        }
        if (rs_.have() < want) {                          // ran dry
            primed_ = false;
            if (count) {
                ++slips_;
                // Still arriving: the cushion was too small for how unevenly it
                // comes.  Keep more from now on.
                if (arriving && floor_ < o_.growMost) {
                    floor_ += o_.growBy;
                    if (loop_.target() < floor_) { loop_.setTarget(floor_); held_ = floor_ * 1000.0; }
                }
            }
            return false;
        }
        rs_.make(out, n, ratio);
        ppm_ = (ratio - 1.0) * 1e6;
        return true;
    }
    // The same for stereo, as two channels.
    bool pull(SampleRing& ring, float* l, float* r, size_t n, bool arriving, bool count) {
        out_.resize(n * 2);
        if (!pullFrames(ring, out_.data(), n, arriving, count)) return false;
        for (size_t i = 0; i < n; ++i) { l[i] = out_[2 * i]; r[i] = out_[2 * i + 1]; }
        return true;
    }
    long long slips() const { return slips_.load(); }
    double ppm() const { return ppm_.load(); }            // + = the source is fast
    double heldMs() const { return held_.load(); }

private:
    static Opt optOf(double target) { Opt o; o.target = target; return o; }
    Opt o_;
    DriftResampler rs_;
    DriftLoop loop_;
    bool primed_ = false;
    double floor_, settleLeft_ = 0, measured_ = 0;
    std::atomic<bool> resettle_{false};
    std::vector<float> tmp_, out_;
    std::atomic<long long> slips_{0};
    std::atomic<double> ppm_{0}, held_;
};

// The writing side of a queue emptied by another clock: a sound-card output
// that does not set the pace.  The device starts playing once `held()` is
// queued and the level is then kept there.
class DriftWriter {
public:
    DriftWriter(unsigned ch, unsigned rate, double target, double maxPpm) : ch_(ch), rate_(rate), rs_(ch), loop_(target, maxPpm), held_(target * 1000.0) {}
    // frames of audio for the device's queue.  False: far too much is queued
    // (or it is full); the caller empties the queue and the device starts again.
    //   playing  the device has started taking audio from the queue
    //   dry      how many times the device has found the queue empty
    bool push(SampleRing& ring, const float* data, size_t frames, bool playing, long long dry) {
        const double dt = double(frames) / rate_;
        if (dry != dry_) {                                // it ran out: the cushion was too small.  Keep more.
            dry_ = dry;
            if (loop_.grow(0.010, 0.150)) held_ = loop_.target() * 1000.0;
            running_ = false;
        }
        double ratio = 1.0;
        if (playing && !running_) { running_ = true; loop_.restart(); }
        if (!playing) running_ = false;
        if (running_) {
            ratio = loop_.step(double(ring.avail() / ch_) / rate_, dt);
            if (loop_.over() > 0.050) { running_ = false; loop_.restart(); ppm_ = 0; return false; }
        }
        rs_.feed(data, frames);
        size_t have = rs_.have(), m = size_t(double(have) / ratio) + 1;
        while (m > 0 && rs_.need(m, ratio) > have) --m;
        if (m == 0) return true;
        out_.resize(m * ch_);
        rs_.make(out_.data(), m, ratio);
        ppm_ = (ratio - 1.0) * 1e6;
        if (!ring.write(out_.data(), out_.size())) { running_ = false; loop_.restart(); return false; }
        return true;
    }
    double ppm() const { return ppm_.load(); }            // + = the device is slow
    double heldMs() const { return held_.load(); }
    size_t heldFrames() const { return size_t(held_.load() * rate_ / 1000.0); }

private:
    unsigned ch_, rate_;
    DriftResampler rs_;
    DriftLoop loop_;
    bool running_ = false;
    long long dry_ = 0;
    std::vector<float> out_;
    std::atomic<double> ppm_{0}, held_;
};
