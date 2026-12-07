// Measurement helpers for the tools: spectrum, tone level, stereo decode and
// an RDS decoder that works from the MPX signal alone.
#pragma once
#include "airproc/filters.h"
#include "airproc/fm.h"
#include <complex>
#include <string>
#include <vector>

namespace analysis {
using airproc::kPi;

inline void fft(std::vector<std::complex<double>>& a) {
    size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        std::complex<double> wl = std::polar(1.0, -2 * kPi / double(len));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w = 1;
            for (size_t k = 0; k < len / 2; ++k, w *= wl) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v; a[i + k + len / 2] = u - v;
            }
        }
    }
}

// Welch power spectrum (Hann, 50 % overlap).  Bins sum to the mean square.
struct Spectrum {
    double binHz = 0;
    std::vector<double> p;
    // Power between f1 and f2 in dB relative to a full-scale sine (0.5).
    double bandDb(double f1, double f2) const {
        double s = 0;
        for (size_t k = size_t(f1 / binHz); k < p.size() && k * binHz <= f2; ++k) s += p[k];
        return 10 * std::log10(s / 0.5 + 1e-20);
    }
};

inline Spectrum welch(const std::vector<float>& x, double fs, size_t nfft = 16384) {
    Spectrum sp;
    sp.binHz = fs / double(nfft);
    sp.p.assign(nfft / 2 + 1, 0.0);
    std::vector<double> w(nfft);
    double wss = 0;
    for (size_t i = 0; i < nfft; ++i) { w[i] = 0.5 - 0.5 * std::cos(2 * kPi * double(i) / double(nfft)); wss += w[i] * w[i]; }
    size_t segs = 0;
    std::vector<std::complex<double>> a(nfft);
    for (size_t s = 0; s + nfft <= x.size(); s += nfft / 2, ++segs) {
        for (size_t i = 0; i < nfft; ++i) a[i] = double(x[s + i]) * w[i];
        fft(a);
        for (size_t k = 0; k <= nfft / 2; ++k) sp.p[k] += std::norm(a[k]) * ((k == 0 || k == nfft / 2) ? 1.0 : 2.0);
    }
    if (segs) for (double& v : sp.p) v /= double(segs) * wss * double(nfft);
    return sp;
}

// Amplitude and phase of a sine at f (correlation over the whole signal).
inline std::complex<double> tone(const std::vector<float>& x, double fs, double f, size_t skip = 0) {
    std::complex<double> acc = 0;
    size_t n = 0;
    for (size_t i = skip; i < x.size(); ++i, ++n) acc += double(x[i]) * std::polar(1.0, -2 * kPi * f * double(i) / fs);
    return n ? acc * (2.0 / double(n)) : acc;
}

inline double peak(const std::vector<float>& x, size_t skip = 0) {
    double m = 0;
    for (size_t i = skip; i < x.size(); ++i) m = std::max(m, double(std::fabs(x[i])));
    return m;
}
inline double rmsDb(const std::vector<float>& x, size_t skip = 0) {
    double s = 0;
    size_t n = 0;
    for (size_t i = skip; i < x.size(); ++i, ++n) s += double(x[i]) * x[i];
    return 10 * std::log10(n ? s / double(n) + 1e-20 : 1e-20);
}

// Stereo decode of a 192 kHz MPX signal, using the pilot it finds in it.
// Returns left and right at 192 kHz (not de-emphasised), scaled so that the
// multiplex part of the MPX is unity.
inline void stereoDecode(const std::vector<float>& mpx, double audioLevel,
                         std::vector<float>& l, std::vector<float>& r) {
    const double fs = airproc::kMpxRate;
    // pilot = A sin(wn + phi); tone() gives A/j * e^{j phi} for a sine
    double phi = std::arg(tone(mpx, fs, 19000.0)) + kPi / 2;
    airproc::Fir lpM(airproc::designLowpass(321, 16500.0 / fs, 80)), lpS(airproc::designLowpass(321, 16500.0 / fs, 80));
    l.resize(mpx.size()); r.resize(mpx.size());
    for (size_t i = 0; i < mpx.size(); ++i) {
        double sub = std::sin(2 * (2 * kPi * 19000.0 * double(i) / fs + phi));
        float m = lpM.process(mpx[i]) / float(audioLevel);
        float s = lpS.process(float(2.0 * mpx[i] * sub)) / float(audioLevel);
        l[i] = m + s; r[i] = m - s;
    }
}

// RDS decoder: 57 kHz I/Q demodulation, carrier phase and bit timing
// recovered from the signal, differential decode, block sync by checkword.
struct RdsResult {
    int groups = 0, blocksOk = 0, blocksBad = 0;
    int pi = -1;
    std::string ps = "........", rt = std::string(64, '.');
};

inline RdsResult rdsDecode(const std::vector<float>& mpx) {
    const double fs = airproc::kMpxRate;
    RdsResult res;
    airproc::Fir li(airproc::designLowpass(801, 2400.0 / fs, 60)), lq(airproc::designLowpass(801, 2400.0 / fs, 60));
    std::vector<float> bi(mpx.size()), bq(mpx.size());
    double sii = 0, sqq = 0, siq = 0;
    for (size_t i = 0; i < mpx.size(); ++i) {
        double ph = 2 * kPi * 57000.0 * double(i) / fs;
        bi[i] = li.process(float(mpx[i] * std::sin(ph)));
        bq[i] = lq.process(float(mpx[i] * std::cos(ph)));
        sii += double(bi[i]) * bi[i]; sqq += double(bq[i]) * bq[i]; siq += double(bi[i]) * bq[i];
    }
    double ang = 0.5 * std::atan2(2 * siq, sii - sqq);          // axis the data lies on
    std::vector<float> bb(mpx.size());
    for (size_t i = 0; i < mpx.size(); ++i) bb[i] = float(bi[i] * std::cos(ang) + bq[i] * std::sin(ang));

    const double spb = 3072.0 / 19.0;                           // samples per bit
    size_t nbits = size_t(double(bb.size()) / spb) - 2;
    auto bitValue = [&](double start) {
        double a = 0, b = 0;
        int half = int(spb / 2);
        size_t s = size_t(start);
        for (int k = 0; k < half; ++k) { a += bb[s + k]; b += bb[s + half + k]; }
        return a - b;
    };
    double best = -1; int bestOff = 0;
    for (int off = 0; off < int(spb); off += 4) {
        double m = 0;
        for (size_t k = 0; k < std::min<size_t>(nbits, 400); ++k) m += std::fabs(bitValue(off + double(k) * spb));
        if (m > best) { best = m; bestOff = off; }
    }
    std::vector<int> bits(nbits);
    int prev = 0;
    for (size_t k = 0; k < nbits; ++k) {
        int d = bitValue(bestOff + double(k) * spb) > 0 ? 1 : 0;
        bits[k] = d ^ prev;
        prev = d;
    }
    auto word = [&](size_t at) { uint32_t v = 0; for (int i = 0; i < 26; ++i) v = v << 1 | uint32_t(bits[at + i]); return v; };
    auto offsetOf = [&](uint32_t w26) { return int((airproc::RdsEncoder::checkword(uint16_t(w26 >> 10)) ^ w26) & 0x3FF); };
    const int offs[4] = {airproc::RdsEncoder::kOffA, airproc::RdsEncoder::kOffB, airproc::RdsEncoder::kOffC, airproc::RdsEncoder::kOffD};
    size_t at = 0;
    for (; at + 104 <= nbits; ++at) {                           // find first complete group
        bool ok = true;
        for (int b = 0; b < 4 && ok; ++b) ok = offsetOf(word(at + size_t(b) * 26)) == offs[b];
        if (ok) break;
    }
    for (; at + 104 <= nbits; at += 104) {
        uint16_t blk[4]; bool ok = true;
        for (int b = 0; b < 4; ++b) {
            uint32_t w26 = word(at + size_t(b) * 26);
            blk[b] = uint16_t(w26 >> 10);
            if (offsetOf(w26) == offs[b]) ++res.blocksOk; else { ++res.blocksBad; ok = false; }
        }
        if (!ok) continue;
        ++res.groups;
        res.pi = blk[0];
        int type = blk[1] >> 12, verB = (blk[1] >> 11) & 1;
        if (type == 0 && !verB) {
            int seg = blk[1] & 3;
            res.ps[size_t(seg) * 2] = char(blk[3] >> 8); res.ps[size_t(seg) * 2 + 1] = char(blk[3] & 0xFF);
        } else if (type == 2 && !verB) {
            int seg = blk[1] & 15;
            res.rt[size_t(seg) * 4] = char(blk[2] >> 8); res.rt[size_t(seg) * 4 + 1] = char(blk[2] & 0xFF);
            res.rt[size_t(seg) * 4 + 2] = char(blk[3] >> 8); res.rt[size_t(seg) * 4 + 3] = char(blk[3] & 0xFF);
        }
    }
    return res;
}

} // namespace analysis
