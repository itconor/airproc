// FM back end at 192 kHz: pre-emphasis, final audio clipper, RDS generator,
// stereo encoder with composite clipper.
#pragma once
#include "filters.h"
#include "maskclip.h"
#include <cstdint>
#include <deque>
#include <string>

namespace airproc {

constexpr double kMpxRate = 192000.0;

inline float hardClip(float x, float t) { return x > t ? t : (x < -t ? -t : x); }

// 15 kHz audio low-pass at 192 kHz: flat to 15 kHz, 80 dB down from 18 kHz,
// so nothing from the audio or the clipper reaches the 19 kHz pilot.
inline std::vector<float> audioLowpassTaps(double gain = 1.0) {
    return designLowpass(321, 16500.0 / kMpxRate, 80, gain);
}

// ---------------------------------------------------------------------------
// Pre-emphasis / de-emphasis.  De-emphasis is the sampled RC one-pole;
// pre-emphasis is its exact inverse.  At 192 kHz the pre-emphasis curve is
// within 0.1 dB of the analogue 1 + s*tau up to 15 kHz.
// ---------------------------------------------------------------------------
class PreEmphasis {
public:
    void setup(double fs, double tauUs) { on_ = tauUs > 0; p_ = on_ ? std::exp(-1.0 / (tauUs * 1e-6 * fs)) : 0; }
    inline float pre(float x) {
        if (!on_) return x;
        float y = float((x - p_ * x1_) / (1 - p_));
        x1_ = x;
        return y;
    }
    inline float de(float x) {
        if (!on_) return x;
        y1_ = (1 - p_) * x + p_ * y1_;
        return float(y1_);
    }

private:
    bool on_ = false;
    double p_ = 0, x1_ = 0, y1_ = 0;
};

// ---------------------------------------------------------------------------
// High-frequency limiter for FM, at 192 kHz just ahead of the pre-emphasis.
//
// Pre-emphasis lifts the top of the band by up to 14 dB (50 us) or 17 dB
// (75 us), so a bright cymbal or an "s" that sat within the limiters' level
// arrives at the final clipper far over it.  This stage works out, sample by
// sample, what the pre-emphasised signal will be, and when that would pass
// the clipper's level by more than allowDb it gives the signal less
// pre-emphasis for that moment: the output is a mix of the signal and its
// de-emphasised self, which after the real pre-emphasis is the signal with
// only part of the boost.  Only the highs come down, only while they are
// too much, and never by more than the pre-emphasis put on.  "Too much" is
// judged against the clipper's level or, where the signal without its
// pre-emphasis is already over that, against the signal.
// (A variable-emphasis limiter, as in ITU-R BS.642-1 annex 2, 1990, with a
// short look-ahead so the gain is there before the peak.)  Stereo linked.
// ---------------------------------------------------------------------------
struct HfLimitParams {
    bool   enabled   = false;
    double allowDb   = 3.0;     // how far over its level the clipper may still be driven by the highs
    double releaseMs = 15.0;
};

class HfLimiter {
public:
    static constexpr int kLook = 192;                 // 1 ms at 192 kHz
    // It comes on over a few milliseconds, so a single sharp peak is left to
    // the clipper, and while the programme stays bright it lets go only as
    // far as a slowly moving level.  Coming on at once and letting go in
    // 15 ms, as it first did, made the top end flutter on cymbals and bells.
    static constexpr double kAttackMs = 5.0, kHoldAttackMs = 150.0, kHoldReleaseMs = 1500.0;
    static constexpr double kOverAllow = 1.4125;      // 3 dB: what the highs may add to a peak that is over the clipper's level by itself
    void setup(double fs, double tauUs, double clipLevel, const HfLimitParams& p) {
        on_ = p.enabled && tauUs > 0;
        allow_ = std::pow(10.0, p.allowDb / 20.0);
        level_ = clipLevel * allow_;
        cRel_ = 1 - std::exp(-1000.0 / (fs * p.releaseMs));
        cAtt_ = 1 - std::exp(-1000.0 / (fs * kAttackMs));
        cPa_ = 1 - std::exp(-1000.0 / (fs * kHoldAttackMs));
        cPr_ = 1 - std::exp(-1000.0 / (fs * kHoldReleaseMs));
        for (int c = 0; c < 2; ++c) { side_[c].setup(fs, tauUs); de_[c].setup(fs, tauUs); }
        wt_ = 2 * kPi * 10000.0 * tauUs * 1e-6;
        if (!ready_) {
            ready_ = true;
            for (Delay& d : dl_) d.set(kLook - 1);
            box_.assign(kLook, 1.0); boxSum_ = kLook; boxPos_ = 0;
            minq_.clear(); idx_ = 0; rel_ = 1.0; slow_ = 1.0;
        }
    }
    inline void process(float& l, float& r) {
        double need = 1.0;
        if (on_) need = std::min(needFor(0, l), needFor(1, r));
        while (!minq_.empty() && minq_.back().second >= need) minq_.pop_back();
        minq_.emplace_back(idx_, need);
        if (minq_.front().first <= idx_ - kLook) minq_.pop_front();
        ++idx_;
        double tgt = minq_.front().second;
        if (tgt < rel_) rel_ += cAtt_ * (tgt - rel_); else rel_ += cRel_ * (1.0 - rel_);
        double use = rel_;
        slow_ += (rel_ < slow_ ? cPa_ : cPr_) * (rel_ - slow_);
        use = std::min(rel_, slow_);
        boxSum_ += use - box_[size_t(boxPos_)];
        box_[size_t(boxPos_)] = use;
        if (++boxPos_ == kLook) { boxPos_ = 0; boxSum_ = 0; for (double v : box_) boxSum_ += v; }
        double g = boxSum_ / kLook;
        if (g < gMin_) gMin_ = g;
        float dl = dl_[0].process(l), dr = dl_[1].process(r);
        float el = de_[0].de(dl), er = de_[1].de(dr);          // kept running so there is no step when it starts to work
        l = float(g * dl + (1 - g) * el);
        r = float(g * dr + (1 - g) * er);
    }
    // The most it took off at 10 kHz since the last call, dB.
    double takeReductionDb() {
        double g = gMin_; gMin_ = 1.0;
        return 10 * std::log10((1 + wt_ * wt_) / (1 + g * g * wt_ * wt_));
    }

private:
    // The largest share of the pre-emphasis boost this sample can have.
    inline double needFor(int c, float x) {
        double e = double(side_[c].pre(x)) - x;                // what pre-emphasis adds
        double ax = std::fabs(double(x));
        // Measured against the clipper's level, or against the signal itself
        // where that is already over it: a bass or voice peak the clipper is
        // going to cut anyway is no reason to take the highs away.
        double lim = std::max(level_, ax * std::max(allow_, kOverAllow));
        if (std::fabs(x + e) <= lim) return 1.0;
        if (ax >= lim) return 0.0;
        return e > 0 ? (lim - x) / e : (lim + x) / -e;
    }
    bool on_ = false, ready_ = false;
    double level_ = 1, cRel_ = 0, rel_ = 1, boxSum_ = 0, gMin_ = 1, wt_ = 0;
    double cAtt_ = 1, cPa_ = 0, cPr_ = 0, slow_ = 1, allow_ = 1;
    int boxPos_ = 0;
    long long idx_ = 0;
    PreEmphasis side_[2], de_[2];
    Delay dl_[2];
    std::vector<double> box_;
    std::deque<std::pair<long long, double>> minq_;
};

// ---------------------------------------------------------------------------
// Final audio clipper for one channel, run at 192 kHz on pre-emphasised
// audio that is already band-limited to 15 kHz.
//
//  1. Hard clip.  The part of the clipping distortion below ~2 kHz is
//     measured and subtracted again, so clipping bright (pre-emphasised)
//     material does not put intermodulation into the mid and bass.
//     (Distortion-cancelled clipping, published 1980.)
//  2. 15 kHz low-pass to remove clip harmonics from the pilot/stereo region.
//  3. Overshoot left by 1 and 2 is taken off by repeated "clip the
//     overshoot, band-limit it, subtract it" passes (repeated clipping and
//     filtering, as published for peak reduction in the early 2000s).
// ---------------------------------------------------------------------------
struct ClipParams {
    double threshold  = 1.0;
    double lfCancel   = 0.7;   // 0..1, how much low-frequency distortion is cancelled
    int    iterations = 4;     // overshoot passes (0..6)
    double overCorrect = 1.0;  // gain on each overshoot correction
    // Hearing-model mode (maskclip.h): step 1 is replaced by passes that
    // turn the distortion down only in the bands where it would be heard.
    bool   masked       = false;
    int    maskPasses   = 3;    // 1..3
    double maskMarginDb = -6.0; // distortion allowed against the masking threshold
    double tauUs        = 50.0; // the receiver's de-emphasis, set from the pre-emphasis
};

class FinalClipper {
public:
    static constexpr int kMaxIter = 6;
    void setup(const ClipParams& p) {
        p_ = p;
        if (p_.iterations > kMaxIter) p_.iterations = kMaxIter;
        if (p_.iterations < 0) p_.iterations = 0;
        auto lp15 = audioLowpassTaps();
        distLp_.setTaps(designLowpass(301, 2000.0 / kMpxRate, 50));
        distDelay_.set(distLp_.delay());
        mainLp_.setTaps(lp15);
        for (int i = 0; i < p_.iterations; ++i) { itLp_[i].setTaps(lp15); itDelay_[i].set(itLp_[i].delay()); }
        p_.maskPasses = p_.maskPasses < 1 ? 1 : (p_.maskPasses > kMaxMask ? kMaxMask : p_.maskPasses);
        mp_.clear();
        if (p_.masked) mp_.resize(size_t(p_.maskPasses));
        setMask();
    }
    // Live change: levels apply at once, a new pass count rebuilds the filters.
    void update(const ClipParams& p) {
        int it = p.iterations > kMaxIter ? kMaxIter : (p.iterations < 0 ? 0 : p.iterations);
        int mk = p.maskPasses < 1 ? 1 : (p.maskPasses > kMaxMask ? kMaxMask : p.maskPasses);
        if (it != p_.iterations || p.masked != p_.masked || (p.masked && mk != p_.maskPasses)) { setup(p); return; }
        p_ = p; p_.iterations = it; p_.maskPasses = mk;
        setMask();
    }
    long long clippedCount() const { return clipped_; }
    long long totalCount() const { return total_; }
    static constexpr int kMaxMask = 3;
    int delay() const {
        if (p_.masked) return MaskedPass::kDelay * p_.maskPasses + mainLp_.delay() * p_.iterations;
        return distLp_.delay() + mainLp_.delay() * (1 + p_.iterations);
    }
    // Most the hearing-model passes turned any band's distortion down, dB.
    double maskReductionDb() const { double r = 0; for (const MaskedPass& m : mp_) r = r > m.reductionDb() ? r : m.reductionDb(); return r; }
    inline float process(float x) {
        const float t = float(p_.threshold);
        float y;
        ++total_;
        if (p_.masked) {
            y = x;
            bool first = true, over = false;
            for (MaskedPass& m : mp_) {
                y = m.process(y, over);
                if (first && over) ++clipped_;
                first = false;
            }
        } else {
            float c = hardClip(x, t);
            if (c != x) ++clipped_;
            float dl = distLp_.process(c - x);
            y = distDelay_.process(c) - float(p_.lfCancel) * dl;
            y = mainLp_.process(y);
        }
        for (int i = 0; i < p_.iterations; ++i) {
            float e = y - hardClip(y, t);
            y = itDelay_[i].process(y) - float(p_.overCorrect) * itLp_[i].process(e);
        }
        return y;
    }
    double clippedFraction() const { return total_ ? double(clipped_) / double(total_) : 0; }

private:
    void setMask() { for (MaskedPass& m : mp_) m.set(p_.tauUs, p_.threshold, p_.maskMarginDb, 1.0 - p_.lfCancel); }
    ClipParams p_;
    std::vector<MaskedPass> mp_;
    Fir distLp_, mainLp_, itLp_[kMaxIter];
    Delay distDelay_, itDelay_[kMaxIter];
    long long clipped_ = 0, total_ = 0;
};

// ---------------------------------------------------------------------------
// RDS encoder (IEC 62106 / EN 50067): groups 0A (programme service name)
// and 2A (radiotext).  next() returns one 192 kHz sample of the shaped
// biphase baseband, to be multiplied by the 57 kHz carrier.
// Bit rate is 1187.5 bit/s = 19 kHz / 16, so one bit is 3072/19 samples;
// the pulse table has 3072 points per bit and is indexed exactly.
// ---------------------------------------------------------------------------
class RdsEncoder {
public:
    RdsEncoder();
    void setPi(uint16_t pi) { pi_ = pi; }
    void setPty(int pty) { pty_ = pty & 31; }
    void setTp(bool v) { tp_ = v; }
    void setTa(bool v) { ta_ = v; }
    void setMusic(bool v) { ms_ = v; }
    void setPs(const std::string& ps);
    void setRt(const std::string& rt);
    // Alternative frequencies (method A): MHz separated by commas or spaces, 87.6 to 107.9, 25 at most.
    void setAf(const std::string& list);
    // RT+: tag the artist and the title in a radiotext of the form "Artist - Title".
    void setRtPlus(bool on) { rtPlus_ = on; }
    float next();
    // The four information words of the next group (for tests; next() uses the same).
    void nextGroup(uint16_t b[4]) { buildGroup(); for (int i = 0; i < 4; ++i) b[i] = uint16_t(blocks_[i] >> 10); }

    static uint16_t checkword(uint16_t info);
    static constexpr uint16_t kOffA = 0x0FC, kOffB = 0x198, kOffC = 0x168, kOffD = 0x1B4;

private:
    int nextSymbol();
    void buildGroup();

    std::vector<float> pulse_;
    float norm_ = 1;
    int sym_[9] = {0, 0, 0, 0, 0, 0, 0, 0, 0};
    int frac_ = 0;
    uint32_t blocks_[4] = {0, 0, 0, 0};
    int bitPos_ = 104;
    int prevDiff_ = 0;
    unsigned groupCount_ = 0;
    int psSeg_ = 0, rtSeg_ = 0, rtAb_ = 0;
    uint16_t pi_ = 0x1000;
    int pty_ = 0;
    bool tp_ = false, ta_ = false, ms_ = true;
    char ps_[8] = {' ', ' ', ' ', ' ', ' ', ' ', ' ', ' '};
    char rt_[64];
    bool haveRt_ = false;
    std::vector<uint8_t> af_;            // AF codes
    size_t afPos_ = 0;
    bool rtPlus_ = false;
    int rtpToggle_ = 0;
    int tag_[2][3] = {{0, 0, 0}, {0, 0, 0}};   // content type, start, length - 1
    void findTags();
};

// ---------------------------------------------------------------------------
// Stereo encoder with composite clipper.
//
// The composite clipper clips the stereo multiplex (before pilot and RDS are
// added), then filters the clipping products so that nothing lands on the
// 19 kHz pilot or above 53 kHz (the RDS band and beyond).  Only the clipping
// products are filtered; the multiplex itself is just delayed.
// ---------------------------------------------------------------------------
struct MpxParams {
    bool   stereo          = true;
    double pilotLevel      = 0.09;   // fraction of 100 % modulation
    bool   rdsEnabled      = true;
    double rdsLevel        = 0.04;
    bool   compositeClip   = true;
    double compositeDriveDb = 0.0;   // gain into the composite clipper
};

class MpxEncoder {
public:
    void setup(const MpxParams& p);
    void update(const MpxParams& p);          // live change, filters keep their state
    long long clippedCount() const { return clipped_; }
    long long totalCount() const { return total_; }
    int delay() const { return lp_.delay(); }
    inline float process(float l, float r, RdsEncoder* rds) {
        float c = p_.stereo ? 0.5f * (l + r) + 0.5f * (l - r) * sin_[(38 * idx_) % 192]
                            : 0.5f * (l + r);
        c *= drive_;
        float out;
        if (p_.compositeClip) {
            float e = hardClip(c, 1.0f) - c;
            if (e != 0) ++clipped_;
            e = float(notch_[1].process(notch_[0].process(e)));
            out = dly_.process(c) + lp_.process(e);
        } else {
            out = dly_.process(c);
        }
        ++total_;
        // pilot and RDS carrier use the phase the delayed multiplex was made with
        int j = (idx_ + 192 - dmod_) % 192;
        float y = audioLevel_ * out;
        if (p_.stereo) y += float(p_.pilotLevel) * sin_[(19 * j) % 192];
        if (rds && p_.rdsEnabled) y += float(p_.rdsLevel) * rds->next() * sin_[(57 * j) % 192];
        idx_ = idx_ + 1 == 192 ? 0 : idx_ + 1;
        return y;
    }
    double clippedFraction() const { return total_ ? double(clipped_) / double(total_) : 0; }
    double audioLevel() const { return audioLevel_; }

private:
    MpxParams p_;
    float sin_[192];
    int idx_ = 0, dmod_ = 0;
    float drive_ = 1, audioLevel_ = 1;
    Biquad notch_[2];
    Fir lp_;
    Delay dly_;
    long long clipped_ = 0, total_ = 0;
};

} // namespace airproc
