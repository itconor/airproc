// How much of the processor's distortion a listener can hear.
//
// The output is compared with the input.  Whatever the output shares with the
// input, frame by frame and frequency by frequency, is what the processor
// meant to do: gain riding, compression, EQ.  Whatever it does not share is
// distortion: clipper and limiter products, intermodulation, noise.  That
// residue is then judged against a masking threshold worked out from the
// programme itself, because the ear cannot hear distortion that sits under a
// louder sound close to it in frequency.  The input is first put through the
// stages that only shift phase (reference(), below).
//
// The masking model is the classic one: Bark-scale critical bands, the
// Schroeder spreading function, and a tonality-dependent offset as in
// Johnston's 1988 perceptual coder.  A frame counts as audibly distorted when
// the residue in any band rises more than 1.5 dB over the threshold, the
// rule ITU-R BS.1387 uses for its "relative disturbed frames".  The
// threshold of hearing (Terhardt) sets a floor under the mask, taking full
// scale as 96 dB SPL the way the MPEG psychoacoustic model does, so hiss far
// below the music at the top of the band is not counted.  Frames quieter than
// -60 dBFS are not judged.  Judged from 150 Hz up: see kLowHz.
#pragma once
#include "analysis.h"
#include "airproc/masking.h"
#include "airproc/processor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <utility>
#include <vector>

namespace audible {

struct Result {
    double audiblePct = 0;      // share of judged frames with audible distortion, %
    double nmrDb = -99;         // mean residue-to-mask ratio over all bands and frames, dB
    double worstHz = 0;         // centre of the band that was over its mask most often
    long lag = 0;               // output delay found against the input, samples
    size_t frames = 0;          // frames judged
};

// Delay of y against x.  Five slices spread over the programme are each
// cross-correlated, and the delay most of them agree on is taken.  One slice
// from the middle, as this first was, can land in a pause between two
// sentences: the delay then came out wrong and speech read as 98 % distorted.
inline long findLagAt(const std::vector<float>& x, const std::vector<float>& y, size_t from, size_t n, size_t maxLag, double* sharp) {
    size_t p = 1;
    while (p < 2 * (n + maxLag)) p <<= 1;
    std::vector<std::complex<double>> a(p), b(p);
    double ex = 0;
    for (size_t i = 0; i < n; ++i) { a[i] = x[from + i]; ex += double(x[from + i]) * x[from + i]; }
    for (size_t i = 0; i < n + maxLag; ++i) b[i] = y[from + i];
    if (sharp) *sharp = 0;
    if (ex / double(n) < 1e-7) return -1;                  // under -70 dBFS: nothing to line up on
    analysis::fft(a);
    analysis::fft(b);
    // phase only (GCC-PHAT): the processor's all-pass phase rotation smears
    // a plain correlation peak by hundreds of samples
    for (size_t i = 0; i < p; ++i) { a[i] = std::conj(a[i]) * b[i]; double m = std::abs(a[i]); a[i] = m > 1e-12 ? a[i] / m : 0; }
    // inverse by conjugation
    for (auto& v : a) v = std::conj(v);
    analysis::fft(a);
    long best = 0;
    double bv = -1e300, sum = 0;
    for (size_t l = 0; l <= maxLag; ++l) {
        double v = std::conj(a[l]).real();
        sum += std::fabs(v);
        if (v > bv) { bv = v; best = long(l); }
    }
    if (sharp) *sharp = sum > 0 ? bv * double(maxLag + 1) / sum : 0;      // peak over the mean
    return best;
}

inline long findLag(const std::vector<float>& x, const std::vector<float>& y, size_t maxLag = 9600) {
    const size_t n = 1 << 17;                               // 2.7 s at 48 kHz
    if (x.size() < n + maxLag + 1 || y.size() < n + maxLag + 1) return 0;
    const size_t span = std::min(x.size(), y.size()) - n - maxLag;
    long lag[5];
    double sharp[5];
    for (int k = 0; k < 5; ++k) lag[k] = findLagAt(x, y, span * size_t(k + 1) / 6, n, maxLag, &sharp[k]);
    long best = 0;
    double bestScore = -1;
    for (int k = 0; k < 5; ++k) {
        if (lag[k] < 0) continue;
        double score = 0;                                   // the slices that agree with this one, by how clear each was
        for (int m = 0; m < 5; ++m) if (lag[m] >= 0 && std::labs(lag[m] - lag[k]) <= 2) score += sharp[m];
        if (score > bestScore) { bestScore = score; best = lag[k]; }
    }
    return best;
}

// What to judge the output against: the input, put through the stages that
// shift phase on purpose and change nothing else.  The phase rotator moves the
// low harmonics of a voice against each other, and the bass clipper's
// crossover does the same around its split; the declipper changes the input
// on purpose.  The first two cannot be heard, but with
// the bare input as the reference the judge read both as distortion just
// above its 150 Hz floor ("mostly near 176 Hz" on every programme, and 8 %
// of frames on speech where it is 1 % without the rotator).
// fm: the reference is for the FM output (the bass clipper is on that path only).
inline void reference(const airproc::Params& p, bool fm, std::vector<float>& l, std::vector<float>& r, double fs = 48000.0) {
    std::vector<float>* ch[2] = {&l, &r};
    for (std::vector<float>* v : ch) {
        if (p.declip.enabled) {                         // what it rebuilds is meant, not distortion
            airproc::Declipper d;
            const size_t n = v->size(), dl = size_t(airproc::Declipper::kDelay);
            std::vector<float> y(n);
            for (size_t i = 0; i < n + dl; ++i) { float o = d.process(i < n ? (*v)[i] : 0.0f); if (i >= dl) y[i - dl] = o; }
            v->swap(y);
        }
        if (p.rotator.enabled) {
            airproc::PhaseRotator rot;
            rot.setup(fs, p.rotator);
            for (float& x : *v) x = float(rot.process(x));
        }
        if (fm && p.bassClip.enabled) {                 // the split alone: low half + high half, nothing clipped
            airproc::Biquad lp[2], hp[2];
            const double q = 0.7071067811865476;
            for (int s = 0; s < 2; ++s) { lp[s].setLowpass(fs, p.bassClip.splitHz, q); hp[s].setHighpass(fs, p.bassClip.splitHz, q); }
            for (float& x : *v) x = float(lp[1].process(lp[0].process(x)) + hp[1].process(hp[0].process(x)));
        }
    }
}

inline double bark(double f) { return airproc::barkOf(f); }
inline double spreadDb(double dz) { return airproc::schroederDb(dz); }

class Judge {
public:
    // fmax: top of the band to judge (15 kHz for FM, 16 kHz otherwise).
    explicit Judge(double fs = 48000.0, double fmax = 16000.0) : m_(fs, kN, kLowHz, fmax) {
        win_.resize(kN);
        for (size_t i = 0; i < kN; ++i) win_[i] = 0.5 - 0.5 * std::cos(2 * analysis::kPi * double(i) / double(kN));
        k0_ = m_.k0(); k1_ = m_.k1(); nb_ = m_.bands(); lo_ = m_.lowBand();
        bandOf_.assign(kN / 2 + 1, -1);
        for (size_t k = k0_; k <= k1_; ++k) bandOf_[k] = m_.band(k);
    }

    // x: what went in, y: what came out (same rate), skip: samples of y to ignore at the start.
    // frames, if given, gets (start sample in y, audible) for every judged frame.
    Result judge(const std::vector<float>& x, const std::vector<float>& y, size_t skip, long forceLag = -1,
                 std::vector<std::pair<size_t, bool>>* frames = nullptr) const {
        Result r;
        r.lag = forceLag >= 0 ? forceLag : findLag(x, y);
        size_t lag = size_t(r.lag);
        if (y.size() < lag + kN) return r;
        // y is predicted, bin by bin, from kT input frames around the aligned
        // one.  The processor's all-pass phase
        // rotation and crossovers delay some frequencies a few ms more than
        // others; a single delay for the whole spectrum read that as
        // distortion around 160 Hz.
        using C = std::complex<double>;
        const size_t nbin = kN / 2 + 1;
        size_t n = std::min(x.size() + lag, y.size());
        std::vector<double> syy(nbin, 0);
        std::vector<std::array<C, kT * kT>> rxx(nbin);   // input-tap covariance
        std::vector<std::array<C, kT>> pxy(nbin);        // input taps against the output
        for (auto& m : rxx) m.fill(0);
        for (auto& v : pxy) v.fill(0);
        std::vector<C> fy(kN);
        std::vector<std::vector<C>> ring(kT, std::vector<C>(kN));
        std::vector<double> coh(nbin), res(nbin), cb(static_cast<size_t>(nb_)), rb(static_cast<size_t>(nb_));
        std::vector<size_t> over(static_cast<size_t>(nb_), 0);
        std::vector<double> maskB;
        const double a = std::exp(-1.0 / kAvgFrames);
        const double ag = std::exp(-1.0);          // about one frame
        std::vector<double> ex(static_cast<size_t>(nb_), 0), ey(static_cast<size_t>(nb_), 0);
        double nmrSum = 0;
        size_t nmrCount = 0, frame = 0;
        auto xfft = [&](std::vector<C>& f, size_t at) {           // input frame starting at y-index `at`
            for (size_t i = 0; i < kN; ++i) f[i] = at - lag + i < x.size() ? double(x[at - lag + i]) * win_[i] : 0.0;
            analysis::fft(f);
        };
        const size_t half = kT / 2;
        size_t s0 = std::max(skip, lag + half * kHop);
        if (s0 + kN + half * kHop > n) return r;
        for (size_t t = 0; t + 1 < kT; ++t) xfft(ring[t], s0 - half * kHop + t * kHop);
        for (size_t s = s0; s + kN + half * kHop <= n; s += kHop, ++frame) {
            // ring[(frame + t) % kT] is the input frame t - half hops from aligned
            xfft(ring[(frame + kT - 1) % kT], s + half * kHop);
            const std::vector<C>& xa = ring[(frame + half) % kT];
            for (size_t i = 0; i < kN; ++i) fy[i] = double(y[s + i]) * win_[i];
            analysis::fft(fy);
            // Follow the processor's gain riding: scale the input, band by
            // band, to this frame's output level before averaging.  Without
            // it a fast but clean gain change read as distortion.
            std::fill(cb.begin(), cb.end(), 0.0);
            std::fill(rb.begin(), rb.end(), 0.0);
            for (size_t k = k0_; k <= k1_; ++k) { cb[size_t(bandOf_[k])] += std::norm(xa[k]); rb[size_t(bandOf_[k])] += std::norm(fy[k]); }
            // smoothed over a few frames: a single frame's level ratio jumps
            // about wherever the processor's filters delay one part of a band
            // more than another, and that read as distortion on a purely
            // linear path
            for (size_t b = 0; b < cb.size(); ++b) {
                ex[b] = ag * ex[b] + (1 - ag) * cb[b];
                ey[b] = ag * ey[b] + (1 - ag) * rb[b];
            }
            double ctot = 0;
            for (size_t k = k0_; k <= k1_; ++k) {
                size_t b = size_t(bandOf_[k]);
                double g = ex[b] > 0 ? std::sqrt(ey[b] / ex[b]) : 0.0;
                C u[kT];
                for (size_t t = 0; t < kT; ++t) u[t] = ring[(frame + t) % kT][k] * g;
                auto& R = rxx[k];
                auto& p = pxy[k];
                for (size_t i = 0; i < kT; ++i) {
                    for (size_t j = 0; j < kT; ++j) R[i * kT + j] = a * R[i * kT + j] + (1 - a) * u[i] * std::conj(u[j]);
                    p[i] = a * p[i] + (1 - a) * u[i] * std::conj(fy[k]);
                }
                syy[k] = a * syy[k] + (1 - a) * std::norm(fy[k]);
                // coherent power = p^H R^-1 p, by elimination on a regularised copy
                C m[kT][kT + 1];
                double tr = 0;
                for (size_t i = 0; i < kT; ++i) tr += R[i * kT + i].real();
                tr /= double(kT);
                for (size_t i = 0; i < kT; ++i) {
                    for (size_t j = 0; j < kT; ++j) m[i][j] = R[i * kT + j];
                    m[i][i] += 1e-6 * tr + 1e-30;
                    m[i][kT] = p[i];
                }
                for (size_t c = 0; c < kT; ++c)
                    for (size_t i = c + 1; i < kT; ++i) {
                        C f = m[i][c] / m[c][c];
                        for (size_t j = c; j <= kT; ++j) m[i][j] -= f * m[c][j];
                    }
                C w[kT];
                for (size_t i = kT; i-- > 0;) {
                    C v = m[i][kT];
                    for (size_t j = i + 1; j < kT; ++j) v -= m[i][j] * w[j];
                    w[i] = v / m[i][i];
                }
                double q = 0;
                for (size_t i = 0; i < kT; ++i) q += (std::conj(p[i]) * w[i]).real();
                coh[k] = std::clamp(q, 0.0, syy[k]);
                res[k] = syy[k] - coh[k];
                ctot += coh[k];
            }
            if (frame < size_t(3 * kAvgFrames)) continue;               // averages still filling
            // -60 dBFS: a full-scale sine through this window sums to (N/4)^2 per bin pair
            double ref = double(kN) * double(kN) / 16.0;
            if (ctot < ref * 1e-6) continue;
            std::fill(cb.begin(), cb.end(), 0.0);
            std::fill(rb.begin(), rb.end(), 0.0);
            for (size_t k = k0_; k <= k1_; ++k) {
                cb[size_t(bandOf_[k])] += coh[k];
                rb[size_t(bandOf_[k])] += res[k];
            }
            // tonality from the spectral flatness of what the processor meant to send
            m_.mask(cb, m_.tonality(coh), maskB);
            double worst = -99;
            for (int b = lo_; b < nb_; ++b) {
                double mask = maskB[size_t(b)];
                double nmr = rb[size_t(b)] / mask;
                nmrSum += nmr; ++nmrCount;
                double d = 10 * std::log10(nmr + 1e-30);
                if (d > 1.5) ++over[size_t(b)];
                worst = std::max(worst, d);
            }
            ++r.frames;
            if (worst > 1.5) r.audiblePct += 1;
            if (frames) frames->push_back({s, worst > 1.5});
        }
        if (r.frames) r.audiblePct = 100 * r.audiblePct / double(r.frames);
        if (nmrCount) r.nmrDb = 10 * std::log10(nmrSum / double(nmrCount) + 1e-30);
        size_t wb = size_t(lo_);
        for (int b = lo_; b < nb_; ++b) if (over[size_t(b)] > over[wb]) wb = size_t(b);
        r.worstHz = over[wb] ? m_.centreHz(int(wb)) : 0;
        return r;
    }

    // Both channels judged; the figures are their mean, the worst band the left's.
    Result judgeStereo(const std::vector<float>& xl, const std::vector<float>& xr,
                       const std::vector<float>& yl, const std::vector<float>& yr, size_t skip,
                       std::vector<std::pair<size_t, bool>>* frames = nullptr) const {
        std::vector<std::pair<size_t, bool>> fl, fr;
        Result a = judge(xl, yl, skip, -1, frames ? &fl : nullptr), b = judge(xr, yr, skip, -1, frames ? &fr : nullptr);
        if (frames) {                                   // a frame is audible if either channel is
            frames->clear();
            for (size_t i = 0; i < std::min(fl.size(), fr.size()); ++i) frames->push_back({fl[i].first, fl[i].second || fr[i].second});
        }
        a.audiblePct = 0.5 * (a.audiblePct + b.audiblePct);
        a.nmrDb = 10 * std::log10(0.5 * (std::pow(10.0, a.nmrDb / 10) + std::pow(10.0, b.nmrDb / 10)));
        if (!a.worstHz) a.worstHz = b.worstHz;
        return a;
    }

private:
    static constexpr size_t kN = 2048, kHop = 1024;
    // Below ~150 Hz the bands are a few bins wide, too coarse to tell the
    // processor's linear bass handling (crossovers, phase rotator) from
    // distortion.  Frames of 2048, the size PEAQ (BS.1387) uses: with 1024
    // a purely linear pass through AirProc scored 28 % audible.
    static constexpr double kLowHz = 150.0;
    static constexpr size_t kT = 7;            // input frames per prediction, centred on the aligned one
    static constexpr double kAvgFrames = 4.0;    // ~85 ms of averaging

    airproc::MaskModel m_;
    std::vector<double> win_;
    size_t k0_ = 0, k1_ = 0;
    std::vector<int> bandOf_;
    int nb_ = 0, lo_ = 0;
};

}  // namespace audible
