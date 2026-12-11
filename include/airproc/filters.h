// Basic filter blocks: biquads, Kaiser-window FIR design, FIR filter, delay,
// rational polyphase resampler.  Header-only, no dependencies.
#pragma once
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace airproc {

constexpr double kPi = 3.14159265358979323846;

inline double dbToLin(double db) { return std::pow(10.0, db / 20.0); }
inline double linToDb(double lin) { return 20.0 * std::log10(lin < 1e-12 ? 1e-12 : lin); }

// ---------------------------------------------------------------------------
// Biquad, transposed direct form II.  Designs follow the bilinear-transform
// formulas in R. Bristow-Johnson's "Audio EQ Cookbook".
// ---------------------------------------------------------------------------
class Biquad {
public:
    void setLowpass(double fs, double fc, double q) {
        double w = 2 * kPi * fc / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + a, -2 * c, 1 - a);
    }
    void setHighpass(double fs, double fc, double q) {
        double w = 2 * kPi * fc / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + a, -2 * c, 1 - a);
    }
    void setAllpass(double fs, double fc, double q) {
        double w = 2 * kPi * fc / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set(1 - a, -2 * c, 1 + a, 1 + a, -2 * c, 1 - a);
    }
    void setNotch(double fs, double fc, double q) {
        double w = 2 * kPi * fc / fs, c = std::cos(w), a = std::sin(w) / (2 * q);
        set(1, -2 * c, 1, 1 + a, -2 * c, 1 - a);
    }
    inline double process(double x) {
        double y = b0_ * x + z1_;
        z1_ = b1_ * x - a1_ * y + z2_;
        z2_ = b2_ * x - a2_ * y;
        return y;
    }
    void reset() { z1_ = z2_ = 0; }
    // Coefficients given directly, already normalised (a0 = 1).
    void setCoeffs(double b0, double b1, double b2, double a1, double a2) { b0_ = b0; b1_ = b1; b2_ = b2; a1_ = a1; a2_ = a2; }

private:
    void set(double b0, double b1, double b2, double a0, double a1, double a2) {
        b0_ = b0 / a0; b1_ = b1 / a0; b2_ = b2 / a0; a1_ = a1 / a0; a2_ = a2 / a0;
    }
    double b0_ = 1, b1_ = 0, b2_ = 0, a1_ = 0, a2_ = 0, z1_ = 0, z2_ = 0;
};

// Sets a cookbook peaking or shelving filter.
inline void setEqBiquad(Biquad& b, double fs, int type, double fc, double gainDb, double q) {
    fc = std::clamp(fc, 10.0, fs * 0.45);
    q = std::max(0.1, q);
    double A = std::pow(10.0, gainDb / 40.0), w = 2 * kPi * fc / fs, c = std::cos(w), al = std::sin(w) / (2 * q);
    if (type == 0) {
        double a0 = 1 + al / A;
        b.setCoeffs((1 + al * A) / a0, -2 * c / a0, (1 - al * A) / a0, -2 * c / a0, (1 - al / A) / a0);
    } else {
        double s = 2 * std::sqrt(A) * al, sg = type == 1 ? 1.0 : -1.0;     // low shelf, or its mirror image
        double a0 = (A + 1) + sg * (A - 1) * c + s;
        b.setCoeffs(A * ((A + 1) - sg * (A - 1) * c + s) / a0,
                    sg * 2 * A * ((A - 1) - sg * (A + 1) * c) / a0,
                    A * ((A + 1) - sg * (A - 1) * c - s) / a0,
                    -sg * 2 * ((A - 1) + sg * (A + 1) * c) / a0,
                    ((A + 1) + sg * (A - 1) * c - s) / a0);
    }
}

// ---------------------------------------------------------------------------
// Kaiser-window linear-phase lowpass design.
//   taps        number of coefficients (odd gives an integer delay)
//   cutoffNorm  -6 dB point as a fraction of the sample rate (0..0.5)
//   attenDb     stop-band attenuation
// Transition width is about (attenDb - 7.95) / (14.36 * taps) of the rate.
// ---------------------------------------------------------------------------
inline double besselI0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 60; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
        if (term < 1e-14 * sum) break;
    }
    return sum;
}

inline std::vector<float> designLowpass(int taps, double cutoffNorm, double attenDb, double gain = 1.0) {
    double beta = attenDb > 50 ? 0.1102 * (attenDb - 8.7)
                : attenDb > 21 ? 0.5842 * std::pow(attenDb - 21, 0.4) + 0.07886 * (attenDb - 21)
                : 0.0;
    std::vector<double> h(taps);
    double mid = (taps - 1) / 2.0, sum = 0, i0b = besselI0(beta);
    for (int n = 0; n < taps; ++n) {
        double t = n - mid;
        double s = t == 0 ? 2 * cutoffNorm : std::sin(2 * kPi * cutoffNorm * t) / (kPi * t);
        double r = t / mid;
        double w = besselI0(beta * std::sqrt(1 - r * r < 0 ? 0 : 1 - r * r)) / i0b;
        h[n] = s * w;
        sum += h[n];
    }
    std::vector<float> out(taps);
    for (int n = 0; n < taps; ++n) out[n] = float(h[n] / sum * gain);
    return out;
}

// ---------------------------------------------------------------------------
// FIR filter.  History is stored twice so the dot product is contiguous.
// Delay for an odd-length linear-phase design is (taps - 1) / 2.
// ---------------------------------------------------------------------------
// Sum of a[k] * b[k].  Every FIR in the chain comes through here, so it is
// written out with SSE on x86: not every compiler vectorises the plain loop.
inline float dotProduct(const float* a, const float* b, int n) {
#if defined(__SSE2__) || defined(_M_X64)
    __m128 s0 = _mm_setzero_ps(), s1 = _mm_setzero_ps(), s2 = _mm_setzero_ps(), s3 = _mm_setzero_ps();
    int k = 0;
    for (; k + 16 <= n; k += 16) {
        s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(a + k), _mm_loadu_ps(b + k)));
        s1 = _mm_add_ps(s1, _mm_mul_ps(_mm_loadu_ps(a + k + 4), _mm_loadu_ps(b + k + 4)));
        s2 = _mm_add_ps(s2, _mm_mul_ps(_mm_loadu_ps(a + k + 8), _mm_loadu_ps(b + k + 8)));
        s3 = _mm_add_ps(s3, _mm_mul_ps(_mm_loadu_ps(a + k + 12), _mm_loadu_ps(b + k + 12)));
    }
    for (; k + 4 <= n; k += 4) s0 = _mm_add_ps(s0, _mm_mul_ps(_mm_loadu_ps(a + k), _mm_loadu_ps(b + k)));
    s0 = _mm_add_ps(_mm_add_ps(s0, s1), _mm_add_ps(s2, s3));
    float t[4];
    _mm_storeu_ps(t, s0);
    float acc = (t[0] + t[1]) + (t[2] + t[3]);
    for (; k < n; ++k) acc += a[k] * b[k];
    return acc;
#else
    float acc = 0;
    for (int k = 0; k < n; ++k) acc += a[k] * b[k];
    return acc;
#endif
}

class Fir {
public:
    Fir() = default;
    explicit Fir(std::vector<float> taps) { setTaps(std::move(taps)); }
    void setTaps(std::vector<float> taps) {
        // stored reversed so that hist[pos + k] * rev[k] is the convolution
        n_ = int(taps.size());
        rev_.assign(taps.rbegin(), taps.rend());
        hist_.assign(2 * n_, 0.0f);
        pos_ = 0;
    }
    int delay() const { return (n_ - 1) / 2; }
    inline float process(float x) {
        hist_[pos_] = hist_[pos_ + n_] = x;
        pos_ = pos_ + 1 == n_ ? 0 : pos_ + 1;
        const float* h = &hist_[pos_];
        return dotProduct(h, rev_.data(), n_);
    }

private:
    int n_ = 0, pos_ = 0;
    std::vector<float> rev_, hist_;
};

// Integer sample delay.
class Delay {
public:
    Delay() = default;
    explicit Delay(int samples) { set(samples); }
    void set(int samples) { buf_.assign(samples > 0 ? samples : 1, 0.0f); len_ = samples; pos_ = 0; }
    inline float process(float x) {
        if (len_ <= 0) return x;
        float y = buf_[pos_];
        buf_[pos_] = x;
        pos_ = pos_ + 1 == len_ ? 0 : pos_ + 1;
        return y;
    }

private:
    std::vector<float> buf_{0.0f};
    int len_ = 0, pos_ = 0;
};

// ---------------------------------------------------------------------------
// Rational resampler, ratio L/M, polyphase.  The prototype lowpass is given
// at the rate (input rate * L) and must have gain L.
// ---------------------------------------------------------------------------
class Resampler {
public:
    Resampler() = default;
    Resampler(int L, int M, const std::vector<float>& proto) { init(L, M, proto); }
    void init(int L, int M, const std::vector<float>& proto) {
        L_ = L; M_ = M;
        per_ = int((proto.size() + L - 1) / L);
        phases_.assign(size_t(L) * per_, 0.0f);
        // phases_[p][k] multiplies x[n - k]; stored reversed for the doubled history
        for (int p = 0; p < L; ++p)
            for (int k = 0; k < per_; ++k) {
                size_t j = size_t(p) + size_t(k) * L;
                phases_[size_t(p) * per_ + (per_ - 1 - k)] = j < proto.size() ? proto[j] : 0.0f;
            }
        hist_.assign(2 * per_, 0.0f);
        pos_ = 0; ph_ = 0;
    }
    // Push one input sample; appends 0 or more output samples.
    template <class Out>
    inline void push(float x, Out& out) {
        hist_[pos_] = hist_[pos_ + per_] = x;
        pos_ = pos_ + 1 == per_ ? 0 : pos_ + 1;
        const float* h = &hist_[pos_];
        while (ph_ < L_) {
            const float* c = &phases_[size_t(ph_) * per_];
            out.push_back(dotProduct(h, c, per_));
            ph_ += M_;
        }
        ph_ -= L_;
    }

private:
    int L_ = 1, M_ = 1, per_ = 0, pos_ = 0, ph_ = 0;
    std::vector<float> phases_, hist_;
};

// Prototype for a general-purpose L/M resampler (e.g. 44.1k -> 48k).
inline std::vector<float> designResamplerProto(int L, int M, int tapsPerPhase = 48, double attenDb = 90) {
    int big = L > M ? L : M;
    int taps = L * tapsPerPhase;
    double trans = (attenDb - 7.95) / (14.36 * taps);
    double cutoff = 0.5 / big - trans / 2;   // stop band starts at the lower Nyquist
    return designLowpass(taps | 1, cutoff, attenDb, double(L));
}

} // namespace airproc
