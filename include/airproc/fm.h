// FM back end at 192 kHz: pre-emphasis, final audio clipper, RDS generator,
// stereo encoder with composite clipper.
#pragma once
#include "filters.h"
#include <cstdint>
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
    }
    // Live change: levels apply at once, a new pass count rebuilds the filters.
    void update(const ClipParams& p) {
        int it = p.iterations > kMaxIter ? kMaxIter : (p.iterations < 0 ? 0 : p.iterations);
        if (it != p_.iterations) { setup(p); return; }
        p_ = p; p_.iterations = it;
    }
    long long clippedCount() const { return clipped_; }
    long long totalCount() const { return total_; }
    int delay() const { return distLp_.delay() + mainLp_.delay() * (1 + p_.iterations); }
    inline float process(float x) {
        const float t = float(p_.threshold);
        float c = hardClip(x, t);
        if (c != x) ++clipped_;
        ++total_;
        float dl = distLp_.process(c - x);
        float y = distDelay_.process(c) - float(p_.lfCancel) * dl;
        y = mainLp_.process(y);
        for (int i = 0; i < p_.iterations; ++i) {
            float e = y - hardClip(y, t);
            y = itDelay_[i].process(y) - float(p_.overCorrect) * itLp_[i].process(e);
        }
        return y;
    }
    double clippedFraction() const { return total_ ? double(clipped_) / double(total_) : 0; }

private:
    ClipParams p_;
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
    float next();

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
