// Speech / music detector.
//
// Works on 20 ms frames of the mono programme and looks at the last two
// seconds.  Three measurements, all from M. Scheirer and M. Slaney,
// "Construction and evaluation of a robust multifeature speech/music
// discriminator" (ICASSP 1997) and J. Saunders, "Real-time discrimination of
// broadcast speech/music" (ICASSP 1996):
//   quiet     share of frames whose energy is under half the average
//             (speech has gaps between words and syllables; music mostly not)
//   zcSpread  how much the zero-crossing rate varies from frame to frame
//             (speech alternates between voiced and unvoiced sounds)
//   syll      depth of the 2-8 Hz level modulation (the syllable rate)
// They go through a fixed logistic weighting, set from recordings, to give a
// 0..1 "this is a bare voice" figure, which is smoothed and switched with
// hysteresis.  Nothing here is learned at run time.
//
// It is a reading for the meters only.  It must not be wired to any gain,
// level control, equaliser or other processing: see docs/patent-review.md.
#pragma once
#include "filters.h"
#include <algorithm>
#include <array>

namespace airproc {

struct SpeechFeatures { double quiet = 0, zcSpread = 0, syll = 0, level = -120; };

class SpeechDetector {
public:
    static constexpr int kFrame = 960;           // 20 ms at 48 kHz
    static constexpr int kFrames = 100;          // 2 s
    // Weights of the logistic: bias, quiet, zcSpread, syll.
    std::array<double, 4> w{{-5.2, 3.5, 2.0, 5.0}};

    inline void process(double l, double r) {
        double m = 0.5 * (l + r);
        acc_ += m * m;
        if ((m >= 0) != (prev_ >= 0)) ++zc_;
        prev_ = m;
        if (++n_ < kFrame) return;
        e_[size_t(pos_)] = acc_ / kFrame;
        z_[size_t(pos_)] = double(zc_);
        pos_ = pos_ + 1 == kFrames ? 0 : pos_ + 1;
        if (filled_ < kFrames) ++filled_;
        acc_ = 0; zc_ = 0; n_ = 0;
        if (filled_ == kFrames && (pos_ % 5) == 0) evaluate();      // ten times a second
    }
    const SpeechFeatures& features() const { return f_; }
    double probability() const { return prob_; }       // smoothed, 0..1
    bool speech() const { return speech_; }

private:
    void evaluate() {
        double mean = 0, zm = 0;
        for (int i = 0; i < kFrames; ++i) { mean += e_[size_t(i)]; zm += z_[size_t(i)]; }
        mean /= kFrames; zm /= kFrames;
        f_.level = 10 * std::log10(mean + 1e-12);
        if (f_.level < -60) return;                                 // silence: keep the last answer
        int quiet = 0;
        double zv = 0;
        for (int i = 0; i < kFrames; ++i) {
            if (e_[size_t(i)] < 0.5 * mean) ++quiet;
            double d = z_[size_t(i)] - zm;
            zv += d * d;
        }
        f_.quiet = double(quiet) / kFrames;
        f_.zcSpread = std::sqrt(zv / kFrames) / (zm + 1.0);
        // 2-8 Hz modulation of the frame level: bins 4..16 of a 2 s transform of the frame amplitudes, oldest frame first.
        double amp[kFrames], am = 0;
        for (int i = 0; i < kFrames; ++i) { amp[i] = std::sqrt(e_[size_t((pos_ + i) % kFrames)]); am += amp[i]; }
        am /= kFrames;
        double band = 0;
        for (int k = 4; k <= 16; ++k) {
            double re = 0, im = 0;
            for (int i = 0; i < kFrames; ++i) {
                double ph = 2 * kPi * k * i / kFrames;
                re += (amp[i] - am) * std::cos(ph); im += (amp[i] - am) * std::sin(ph);
            }
            band += re * re + im * im;
        }
        f_.syll = std::sqrt(2.0 * band) / (kFrames * (am + 1e-9));
        double x = w[0] + w[1] * f_.quiet + w[2] * f_.zcSpread + w[3] * f_.syll;
        double p = 1.0 / (1.0 + std::exp(-x));
        prob_ += 0.15 * (p - prob_);                                // about 0.7 s
        if (prob_ > 0.65) speech_ = true;
        else if (prob_ < 0.35) speech_ = false;
    }
    std::array<double, kFrames> e_{}, z_{};
    SpeechFeatures f_;
    double acc_ = 0, prev_ = 0, prob_ = 0;
    int zc_ = 0, n_ = 0, pos_ = 0, filled_ = 0;
    bool speech_ = false;
};

} // namespace airproc
