// Loudness and power measurement, and the slow controls that use them.
//   LoudnessMeter   ITU-R BS.1770 K-weighted loudness: momentary (400 ms),
//                   short-term (3 s) and gated integrated
//   TruePeak        4x oversampled peak reading (BS.1770 Annex 2)
//   LoudnessTrim    slow single-gain trim that holds an output at a LUFS target
//   MpxPower        ITU-R BS.412 multiplex power over a sliding 60 s
//   MpxPowerControl slow gain that keeps that power at or under a target
//
// The loudness figure is plain BS.1770: K-weighted mean square, nothing else.
// The trim is one wideband gain moved slowly from that figure.  It does not
// use a hearing model, does not look for speech and does not time its gain
// changes to events in the audio.  See docs/patent-review.md before changing
// that.
#pragma once
#include "filters.h"
#include <algorithm>
#include <array>
#include <vector>

namespace airproc {

class KWeight {
public:
    KWeight() {
        // 48 kHz coefficients from ITU-R BS.1770-4, Annex 1 (tables 1 and 2).
        shelf_.setCoeffs(1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, 0.73248077421585);
        hp_.setCoeffs(1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621);
    }
    inline double process(double x) { return hp_.process(shelf_.process(x)); }

private:
    Biquad shelf_, hp_;
};

inline double energyToLufs(double meanSquare) { return -0.691 + 10.0 * std::log10(meanSquare < 1e-12 ? 1e-12 : meanSquare); }

class LoudnessMeter {
public:
    static constexpr int kHop = 4800;            // 100 ms at 48 kHz
    static constexpr int kShortHops = 30;        // 3 s
    LoudnessMeter() { reset(); }
    void reset() {
        hops_.fill(0); pos_ = 0; n_ = 0; acc_ = 0; filled_ = 0;
        binSum_.assign(kBins, 0.0); binCount_.assign(kBins, 0);
    }
    void resetIntegrated() { binSum_.assign(kBins, 0.0); binCount_.assign(kBins, 0); }
    // Returns true when a new 100 ms hop has just been completed.
    inline bool process(float l, float r) {
        double a = kl_.process(l), b = kr_.process(r);
        acc_ += a * a + b * b;
        if (++n_ < kHop) return false;
        hops_[size_t(pos_)] = acc_ / kHop;
        pos_ = pos_ + 1 == kShortHops ? 0 : pos_ + 1;
        if (filled_ < kShortHops) ++filled_;
        acc_ = 0; n_ = 0;
        if (filled_ >= 4) {                       // one 400 ms gating block per hop (75 % overlap)
            double e = mean(4), lu = energyToLufs(e);
            if (lu > -70.0) {                     // absolute gate
                int bin = std::clamp(int((lu + 70.0) * 10.0), 0, kBins - 1);
                binSum_[size_t(bin)] += e; ++binCount_[size_t(bin)];
            }
        }
        return true;
    }
    double momentary() const { return energyToLufs(mean(4)); }
    double shortTerm() const { return energyToLufs(mean(kShortHops)); }
    // Gated programme loudness since the last reset; -70 when nothing has passed the gate.
    double integrated() const {
        double sum = 0; long long cnt = 0;
        for (int i = 0; i < kBins; ++i) { sum += binSum_[size_t(i)]; cnt += binCount_[size_t(i)]; }
        if (!cnt) return -70.0;
        double rel = energyToLufs(sum / double(cnt)) - 10.0;          // relative gate, 10 LU under the ungated figure
        int first = std::clamp(int(std::ceil((rel + 70.0) * 10.0)), 0, kBins - 1);
        sum = 0; cnt = 0;
        for (int i = first; i < kBins; ++i) { sum += binSum_[size_t(i)]; cnt += binCount_[size_t(i)]; }
        return cnt ? energyToLufs(sum / double(cnt)) : -70.0;
    }

private:
    static constexpr int kBins = 800;            // -70 .. +10 LUFS in 0.1 LU steps
    double mean(int hops) const {
        int have = std::min(hops, filled_);
        if (have <= 0) return 0;
        double s = 0;
        for (int i = 1; i <= have; ++i) s += hops_[size_t((pos_ - i + kShortHops) % kShortHops)];
        return s / have;
    }
    KWeight kl_, kr_;
    std::array<double, kShortHops> hops_{};
    int pos_ = 0, n_ = 0, filled_ = 0;
    double acc_ = 0;
    std::vector<double> binSum_;
    std::vector<long long> binCount_;
};

// Peak of the signal between the samples as well as on them: the input is
// interpolated to four times the rate and the largest of the four values is
// returned.  The reading belongs to the input sample kDelay samples ago.
class TruePeak {
public:
    static constexpr int kDelay = 6;
    TruePeak() { rs_.init(4, 1, designLowpass(49, 0.125, 50.0, 4.0)); }
    inline float process(float x) {
        Four f;
        rs_.push(x, f);
        float m = 0;
        for (int i = 0; i < f.n; ++i) { float a = std::fabs(f.v[i]); if (a > m) m = a; }
        return m;
    }

private:
    struct Four { float v[4]; int n = 0; void push_back(float x) { if (n < 4) v[n++] = x; } };
    Resampler rs_;
};

// Holds an output's loudness at a target by moving one gain slowly.
struct LoudnessTrimParams {
    bool   enabled  = false;
    double targetLufs = -16.0;
    double rangeDb  = 6.0;       // the trim stays within +/- this
};

class LoudnessTrim {
public:
    void setup(const LoudnessTrimParams& p) { p_ = p; if (!p.enabled) { trimDb_ = 0; } }
    // Call once per completed 100 ms hop of the meter that reads this output.
    void hop(const LoudnessMeter& m) {
        if (!p_.enabled) return;
        double st = m.shortTerm();
        if (st < p_.targetLufs - 25.0) return;                        // quiet passage or silence: hold
        // One fixed rate, the same up and down and the same at all times: at most 0.4 dB/s.
        double step = std::clamp(0.02 * (p_.targetLufs - st), -0.04, 0.04);
        trimDb_ = std::clamp(trimDb_ + step, -p_.rangeDb, p_.rangeDb);
    }
    // Per-sample gain, smoothed so the 100 ms steps are not heard.
    inline double gain() {
        g_ += 0.0005 * (dbToLin(trimDb_) - g_);
        return g_;
    }
    double trimDb() const { return trimDb_; }

private:
    LoudnessTrimParams p_;
    double trimDb_ = 0, g_ = 1;
};

// Multiplex power as ITU-R BS.412 defines it: the mean square of the whole
// multiplex signal (pilot and RDS included) over 60 s, in dB relative to a
// sine wave of +/-19 kHz deviation.  Input is the MPX with 1.0 = 75 kHz.
class MpxPower {
public:
    static constexpr int kHop = 19200;           // 100 ms at 192 kHz
    static constexpr int kHops = 600;            // 60 s
    MpxPower() { hops_.assign(kHops, 0.0); }
    inline bool process(float x) {
        acc_ += double(x) * x;
        if (++n_ < kHop) return false;
        sum_ += acc_ / kHop - hops_[size_t(pos_)];
        hops_[size_t(pos_)] = acc_ / kHop;
        pos_ = pos_ + 1 == kHops ? 0 : pos_ + 1;
        if (filled_ < kHops) ++filled_;
        if (pos_ == 0) { sum_ = 0; for (double v : hops_) sum_ += v; }   // re-sum once a minute to stop drift
        acc_ = 0; n_ = 0;
        return true;
    }
    static double toDbr(double meanSquare) {
        const double ref = (19.0 / 75.0) * (19.0 / 75.0) / 2.0;
        return 10.0 * std::log10((meanSquare < 1e-12 ? 1e-12 : meanSquare) / ref);
    }
    // Over the full 60 s window.  Until a minute has passed the missing part counts as silence, as a meter started cold would show.
    double dbr60() const { return toDbr(sum_ / kHops); }
    // Over the last `hops` x 100 ms.
    double dbrRecent(int hops) const {
        int have = std::min(hops, filled_);
        if (have <= 0) return -99;
        double s = 0;
        for (int i = 1; i <= have; ++i) s += hops_[size_t((pos_ - i + kHops) % kHops)];
        return toDbr(s / have);
    }

    // The highest steady power, in dBr, that could be sent from now on without
    // any 60 s window (this one or a later one) going over limitDbr.  With a
    // quiet minute behind us this is above the limit; with a loud one, below.
    double allowedDbr(double limitDbr) const {
        const double ref = (19.0 / 75.0) * (19.0 / 75.0) / 2.0;
        const double budget = kHops * ref * std::pow(10.0, limitDbr / 10.0);
        double cum = 0, best = 1e9;
        // m = how many of the newest blocks are still inside a window that ends kHops - m blocks from now
        for (int m = 0; m < kHops; ++m) {
            if (m > 0 && m <= filled_) cum += hops_[size_t((pos_ - m + kHops) % kHops)];
            best = std::min(best, (budget - cum) / double(kHops - m));
        }
        return toDbr(std::max(best, 1e-9));
    }

private:
    std::vector<double> hops_;
    double acc_ = 0, sum_ = 0;
    int n_ = 0, pos_ = 0, filled_ = 0;
};

struct MpxPowerParams {
    bool   enabled   = false;
    double targetDbr = 0.0;
};

// Keeps the 60 s multiplex power at or under the target by turning down the
// level into the final clipper.  Ten times a second it works out the highest
// steady power that keeps every coming 60 s window legal (MpxPower::
// allowedDbr) and steers the power of the last second to that, never more
// than 3 dB over the limit.  So a loud passage after a quiet one is not
// turned down needlessly, and a loud minute is paid back gradually.
class MpxPowerControl {
public:
    void setup(const MpxPowerParams& p) { p_ = p; if (!p.enabled) redDb_ = 0; }
    void hop(const MpxPower& m) {
        if (!p_.enabled) return;
        const double margin = 0.15;
        double allowed = std::min(m.allowedDbr(p_.targetDbr - margin), p_.targetDbr - margin + 3.0);
        double over = m.dbrRecent(10) - allowed;
        double step = over > 0 ? std::min(0.15 * over, 0.5) : std::max(0.02 * over, -0.02);
        redDb_ = std::clamp(redDb_ + step, 0.0, 12.0);
    }
    inline double gain() {
        g_ += 0.0005 * (dbToLin(-redDb_) - g_);
        return g_;
    }
    double reductionDb() const { return redDb_; }

private:
    MpxPowerParams p_;
    double redDb_ = 0, g_ = 1;
};

} // namespace airproc
