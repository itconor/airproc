// Masking threshold of a short frame of programme: how loud a distortion
// product may be in each critical band before a listener can hear it.
//
// The classic model: Bark-scale critical bands, the Schroeder spreading
// function, a tonality-dependent offset as in Johnston's 1988 perceptual
// coder, and the threshold of hearing (Terhardt) as a floor, taking full
// scale as 96 dB SPL the way the MPEG psychoacoustic model does.
//
// Used by the live clipper drive control (clipwatch.h) and by the offline
// distortion score (tools/audible.h).
#pragma once
#include "filters.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace airproc {

// In-place radix-2 FFT; size must be a power of two.
inline void fftInPlace(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        std::complex<double> wl = std::polar(1.0, -2 * kPi / double(len));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1);
            for (size_t j = 0; j < len / 2; ++j) {
                std::complex<double> u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

inline double barkOf(double f) { return 13.0 * std::atan(0.00076 * f) + 3.5 * std::atan((f / 7500.0) * (f / 7500.0)); }

// Schroeder's spreading function, dB, dz = masked band minus masker band in Bark.
inline double schroederDb(double dz) { return 15.81 + 7.5 * (dz + 0.474) - 17.5 * std::sqrt(1.0 + (dz + 0.474) * (dz + 0.474)); }

class MaskModel {
public:
    // n: FFT size (Hann window assumed), bins lowHz..fmax are judged.
    MaskModel(double fs, size_t n, double lowHz, double fmax) : n_(n) {
        double binHz = fs / double(n);
        k0_ = size_t(std::ceil(lowHz / binHz));
        k1_ = std::min(size_t(fmax / binHz), n / 2);
        bandOf_.assign(n / 2 + 1, -1);
        for (size_t k = k0_; k <= k1_; ++k) { bandOf_[k] = int(barkOf(double(k) * binHz)); nb_ = std::max(nb_, bandOf_[k] + 1); }
        lo_ = bandOf_[k0_];
        centreHz_.assign(size_t(nb_), 0);
        for (int b = 0; b < nb_; ++b) {
            size_t c = 0; double s = 0;
            for (size_t k = k0_; k <= k1_; ++k) if (bandOf_[k] == b) { s += double(k) * binHz; ++c; }
            centreHz_[size_t(b)] = c ? s / double(c) : 0;
        }
        athPow_.assign(size_t(nb_), 0);
        for (size_t k = k0_; k <= k1_; ++k) {
            double f = std::max(20.0, double(k) * binHz) / 1000.0;
            double ath = 3.64 * std::pow(f, -0.8) - 6.5 * std::exp(-0.6 * (f - 3.3) * (f - 3.3)) + 1e-3 * std::pow(f, 4);
            athPow_[size_t(bandOf_[k])] += fullScale() * std::pow(10.0, (ath - 96.0) / 10.0);
        }
        spread_.assign(size_t(nb_ * nb_), 0);
        norm_.assign(size_t(nb_), 0);
        for (int b = 0; b < nb_; ++b)
            for (int j = 0; j < nb_; ++j) {
                double v = std::pow(10.0, schroederDb(double(b - j)) / 10.0);
                spread_[size_t(b * nb_ + j)] = v;
                norm_[size_t(b)] += v;
            }
    }

    size_t k0() const { return k0_; }
    size_t k1() const { return k1_; }
    int band(size_t k) const { return bandOf_[k]; }
    int bands() const { return nb_; }
    int lowBand() const { return lo_; }
    double centreHz(int b) const { return centreHz_[size_t(b)]; }
    // Power of a full-scale sine in one bin of a Hann-windowed frame.
    double fullScale() const { return double(n_) * double(n_) / 16.0; }

    // Tonality 0 (noise) .. 1 (tone) from the spectral flatness of p[k0..k1].
    double tonality(const std::vector<double>& p) const {
        double lg = 0, am = 0;
        size_t cnt = 0;
        for (size_t k = k0_; k <= k1_; ++k) { lg += std::log(p[k] + 1e-30); am += p[k]; ++cnt; }
        double sfmDb = 10 * std::log10(std::exp(lg / double(cnt)) / (am / double(cnt) + 1e-300) + 1e-30);
        return std::min(1.0, std::max(0.0, sfmDb / -60.0));
    }

    // Masking threshold of each band from the masker's band powers.
    void mask(const std::vector<double>& bandPow, double tone, std::vector<double>& out) const {
        out.assign(size_t(nb_), 0);
        for (int b = lo_; b < nb_; ++b) {
            double sp = 0;
            for (int j = lo_; j < nb_; ++j) sp += bandPow[size_t(j)] * spread_[size_t(b * nb_ + j)];
            sp /= norm_[size_t(b)];
            double off = tone * (14.5 + double(b)) + (1 - tone) * 5.5;
            out[size_t(b)] = std::max(sp * std::pow(10.0, -off / 10.0), athPow_[size_t(b)]) + 1e-30;
        }
    }

private:
    size_t n_, k0_ = 0, k1_ = 0;
    std::vector<int> bandOf_;
    int nb_ = 0, lo_ = 0;
    std::vector<double> centreHz_, spread_, norm_, athPow_;
};

} // namespace airproc
