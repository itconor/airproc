// Hearing-model clipper pass for FM.
//
// A plain clipper leaves its distortion wherever it happens to fall.  This
// pass clips, takes the clipped-off part as a signal of its own, and in
// short overlapping blocks looks at it one critical band at a time: where
// the programme masks it, it stays; where it would be heard, it is turned
// down to what the programme does mask.  Turning distortion down lets peaks
// grow back, so passes are chained and the ordinary overshoot passes hold
// the ceiling at the end.
//
// Everything is judged as a receiver plays it, after de-emphasis.  All of
// the clipped-off signal in a band is turned down together.  (Leaving alone
// the part of it that is a scaled copy of the programme, as the distortion
// reading does, measured worse: over blocks this short that "level change"
// moves fast enough to be distortion itself.)
//
// One path, one result: the band gains follow from the masking threshold by
// a fixed rule.  Nothing is tried several ways and picked by a score, and
// the clip level is never predicted from the input.  See "Seventh screen"
// in docs/patent-review.md before changing that.
//
// Sources: masking judged in critical bands to control a clipper, and the
// clipped-off part filtered as its own signal (R. Orban, 1977-1990, patents
// long expired); the masking threshold of J. Johnston's 1988 coder
// (masking.h); repeated clipping and filtering (J. Armstrong, 2002).
#pragma once
#include "masking.h"
#include <cstring>

namespace airproc {

// The block work, at 48 kHz.  y: the pass's input; d: what clipping took off.
// Returns the reshaped d, exactly kN samples late.
class MaskShaper {
public:
    static constexpr size_t kN = 512, kH = 256;

    MaskShaper() : m_(48000.0, kN, 150.0, 15000.0) {
        win_.resize(kN);
        for (size_t i = 0; i < kN; ++i) win_[i] = std::sin(kPi * (double(i) + 0.5) / double(kN));   // root-Hann pair
        inY_.assign(kN, 0); inD_.assign(kN, 0); ola_.assign(kN, 0); ready_.assign(kH, 0);
        fy_.resize(kN); fd_.resize(kN);
        const size_t nb = size_t(m_.bands());
        px_.assign(nb, 0); pd_.assign(nb, 0); eRef_.assign(nb, 0); eRes_.assign(nb, 0); g_.assign(nb, 1);
        pAvg_.assign(kN / 2 + 1, 0);
        de_.assign(kN / 2 + 1, 1.0);
        set(50.0, 1.0, 0.0, 0.3);
    }

    // tauUs: the receiver's de-emphasis; level: the clip level; marginDb: how
    // far over (+) or under (-) the threshold distortion may sit; lfKeep:
    // share of the distortion kept below the lowest judged band.
    void set(double tauUs, double level, double marginDb, double lfKeep) {
        for (size_t k = 0; k <= kN / 2; ++k) {
            double w = 2 * kPi * double(k) * 48000.0 / double(kN) * tauUs * 1e-6;
            de_[k] = 1.0 / (1.0 + w * w);
        }
        // band powers in the masking model's units: a sine at the clip level
        // reads as full scale (root-Hann window: 0.1013 n^2 against n^2 / 16)
        scale_ = 0.617 / std::max(1e-12, level * level);
        margin_ = std::pow(10.0, marginDb / 10.0);
        lfKeep_ = lfKeep;
    }

    inline float process(float y, float d) {
        inY_[kN - kH + fill_] = y;
        inD_[kN - kH + fill_] = d;
        float o = ready_[fill_];
        if (++fill_ == kH) { frame(); fill_ = 0; }
        return o;
    }

    double reductionDb() const { return redDb_; }   // most any band's distortion was turned down, last block

private:
    void frame() {
        for (size_t i = 0; i < kN; ++i) { fy_[i] = double(inY_[i]) * win_[i]; fd_[i] = double(inD_[i]) * win_[i]; }
        fftInPlace(fy_);
        fftInPlace(fd_);
        const size_t nb = size_t(m_.bands());
        std::fill(px_.begin(), px_.end(), 0.0);
        std::fill(pd_.begin(), pd_.end(), 0.0);
        const double a = std::exp(-1.0 / 3.0);              // ~16 ms
        for (size_t k = m_.k0(); k <= m_.k1(); ++k) {
            size_t b = size_t(m_.band(k));
            double w = de_[k] * scale_, p = std::norm(fy_[k]) * w;
            px_[b] += p;
            pd_[b] += std::norm(fd_[k]) * w;
            pAvg_[k] = a * pAvg_[k] + (1 - a) * p;
        }
        for (size_t b = 0; b < nb; ++b) {
            double res = pd_[b];
            eRef_[b] = a * eRef_[b] + (1 - a) * px_[b];
            eRes_[b] = a * eRes_[b] + (1 - a) * res;
            pd_[b] = std::max(res, eRes_[b]);                // a burst counts at once, and for a little after
        }
        m_.mask(eRef_, m_.tonality(pAvg_), mask_);
        double worst = 1.0;
        for (int b = m_.lowBand(); b < m_.bands(); ++b) {
            double allow = mask_[size_t(b)] * margin_, r = pd_[size_t(b)];
            double g = r > allow ? std::sqrt(allow / r) : 1.0;
            g_[size_t(b)] = g;
            worst = std::min(worst, g);
        }
        redDb_ = -20 * std::log10(worst + 1e-12);
        for (size_t k = 0; k <= kN / 2; ++k) {
            std::complex<double> v;
            if (k < m_.k0()) v = fd_[k] * lfKeep_;
            else if (k > m_.k1()) v = 0;
            else v = fd_[k] * g_[size_t(m_.band(k))];
            fd_[k] = std::conj(v);                           // conjugate in, forward transform, real part out: the inverse
            if (k > 0 && k < kN / 2) fd_[kN - k] = v;
        }
        fftInPlace(fd_);
        for (size_t i = 0; i < kN; ++i) ola_[i] += float(fd_[i].real() / double(kN) * win_[i]);
        std::memcpy(ready_.data(), ola_.data(), kH * sizeof(float));
        std::memmove(ola_.data(), ola_.data() + kH, (kN - kH) * sizeof(float));
        std::fill(ola_.begin() + (kN - kH), ola_.end(), 0.0f);
        std::memmove(inY_.data(), inY_.data() + kH, (kN - kH) * sizeof(float));
        std::memmove(inD_.data(), inD_.data() + kH, (kN - kH) * sizeof(float));
    }

    MaskModel m_;
    std::vector<double> win_, de_, px_, pd_, eRef_, eRes_, g_, pAvg_, mask_;
    std::vector<std::complex<double>> fy_, fd_;
    std::vector<float> inY_, inD_, ola_, ready_;
    size_t fill_ = 0;
    double scale_ = 1, margin_ = 1, lfKeep_ = 0.3, redDb_ = 0;
};

// One pass at 192 kHz: clip, reshape what was clipped off, put it back.
class MaskedPass {
public:
    static constexpr int kTaps = 321, kSide = (kTaps - 1) / 2;
    static constexpr int kDelay = 2 * kSide + 4 * int(MaskShaper::kN);      // 2368 samples, 12.3 ms

    MaskedPass() {
        dec_.init(1, 4, designLowpass(kTaps, 16500.0 / 192000.0, 80, 1.0));
        up_.init(4, 1, designLowpass(kTaps, 16500.0 / 192000.0, 80, 4.0));
        dly_.set(kDelay);
        dlyM_.set(kSide);
    }
    void set(double tauUs, double level, double marginDb, double lfKeep) { level_ = float(level); sh_.set(tauUs, level, marginDb, lfKeep); }

    // clipped: set when this sample was over the level.
    inline float process(float y, bool& clipped) {
        float c = y > level_ ? level_ : (y < -level_ ? -level_ : y);
        clipped = c != y;
        float late = dly_.process(y), ym = dlyM_.process(y);
        one_.n = 0;
        dec_.push(c - y, one_);
        if (one_.n) {
            float o = sh_.process(ym, one_.v[0]);
            q_.n = 0;
            up_.push(o, q_);
            qi_ = 0;
        }
        return late + (qi_ < q_.n ? q_.v[qi_++] : 0.0f);
    }
    double reductionDb() const { return sh_.reductionDb(); }

private:
    struct Few { float v[8]; int n = 0; void push_back(float x) { if (n < 8) v[n++] = x; } };
    Resampler dec_, up_;
    Delay dly_, dlyM_;
    MaskShaper sh_;
    Few one_, q_;
    int qi_ = 0;
    float level_ = 1;
};

} // namespace airproc
