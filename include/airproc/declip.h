// Declipper: puts back the peaks of a recording that was clipped in
// mastering, before any processing.  Two parts.
//
// Finding the clipping.  Each half-wave (the stretch between two zero
// crossings) is looked at by its shape: a natural peak is rounded, a clipped
// one has a flat top.  "Flat" here means that most of the samples above 60 %
// of the half-wave's peak are also above 90 % of it.  When, over the last
// three seconds, at least eight flat-topped half-waves of one polarity agree
// on a level and that level is the highest the programme reaches, the programme is taken as clipped at that level and every
// sample from 96 % of it upwards is treated as unknown.  The level is held
// for ten seconds and kept while flat tops at it keep coming.  Material with
// no flat tops is passed through untouched, sample for sample (delayed).
// This is our own design.  It deliberately builds no histogram of sample
// values: see docs/patent-review.md (US 9,426,592).
//
// Putting the peaks back.  The unknown samples are interpolated from the
// audio either side with the method of Janssen, Veldhuis and Vries,
// "Adaptive interpolation of discrete-time signals that can be modeled as
// autoregressive processes", IEEE Trans. ASSP 34(2), 1986: fit an
// autoregressive model to the surrounding samples, choose the unknown
// samples that make its prediction error smallest, and repeat.  As in Abel
// and Smith, "Restoring a clipped signal", ICASSP 1991, a restored sample
// may not come out below the clipped one it replaces.
//
// One Declipper is one channel.  It works in hops of 512 samples with 512
// samples of look-ahead: 1024 samples (21 ms at 48 kHz) of delay.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <deque>
#include <vector>

namespace airproc {

struct DeclipParams {
    bool enabled = false;
};

class Declipper {
public:
    static constexpr int kHop = 512, kAhead = 512, kCtx = 256, kOrder = 32, kMaxUnknown = 160;
    static constexpr int kDelay = kHop + kAhead;
    static constexpr double kMarginPublic = 0.96;   // samples from this share of the flat-top level upwards are unknown

    Declipper() { reset(); }

    void reset() {
        std::fill(std::begin(buf_), std::end(buf_), 0.0);
        std::fill(std::begin(done_), std::end(done_), false);
        std::fill(std::begin(out_), std::end(out_), 0.0f);
        i_ = 0; now_ = 0;
        for (Side& s : side_) s = Side{};
        repaired_ = total_ = 0;
    }

    // One sample in, one out, kDelay samples late.
    float process(float x) {
        const float y = out_[i_];
        buf_[kHist + kAhead + i_] = double(x);
        track(double(x));
        ++now_;
        if (++i_ == kHop) { hop(); i_ = 0; }
        return y;
    }

    // Since the last call: the share of samples that were put back.
    double takeRepairedShare() {
        double s = total_ ? double(repaired_) / double(total_) : 0.0;
        repaired_ = total_ = 0;
        return s;
    }
    // The clip level in use for positive (0) or negative (1) peaks; 0 = none.
    double level(int side) const { return side_[side].level; }

private:
    static constexpr int kHist = kCtx + kOrder;
    static constexpr int kLen = kHist + kHop + kAhead;
    static constexpr long long kWindow = 3 * 48000, kHold = 10 * 48000;
    static constexpr int kMaxHalf = 4800;
    static constexpr double kMargin = kMarginPublic;

    struct Exc { long long at; double peak; bool flat; };
    struct Side {
        std::deque<Exc> exc;
        std::vector<double> cur;         // the half-wave being collected
        double level = 0;                // samples from here up are unknown; 0 = not clipped
        double top = 0;                  // the flat-top level it came from
        long long holdUntil = 0;
    };

    void finish(Side& s) {
        if (s.cur.empty()) return;
        double p = 0;
        for (double v : s.cur) p = std::max(p, v);
        int lo = 0;
        top_.clear();
        for (double v : s.cur) { if (v >= 0.6 * p) ++lo; if (v >= 0.9 * p) top_.push_back(v); }
        if (lo >= 5 && p > 1e-4) {
            // the level of the top: the middle value of its samples, so that the
            // slopes at either end and any overshoot do not count
            std::nth_element(top_.begin(), top_.begin() + long(top_.size() / 2), top_.end());
            s.exc.push_back({now_, top_[top_.size() / 2], double(top_.size()) >= 0.72 * lo});
        }
        s.cur.clear();
    }

    void track(double x) {
        Side& a = side_[x > 0 ? 0 : 1];
        Side& b = side_[x > 0 ? 1 : 0];
        finish(b);
        if (x != 0) {
            a.cur.push_back(std::fabs(x));
            if (int(a.cur.size()) >= kMaxHalf) finish(a);
        } else {
            finish(a);
        }
    }

    void decide(Side& s) {
        while (!s.exc.empty() && s.exc.front().at < now_ - kWindow) s.exc.pop_front();
        // Clipping is at the top of what is there: the third highest half-wave
        // is the reference (the very highest may be a one-off), and only flat
        // tops within 10 % of it count.
        double h[3] = {0, 0, 0};
        for (const Exc& e : s.exc) {
            double v = e.peak;
            for (double& t : h) if (v > t) std::swap(v, t);
        }
        const double pk = h[2];
        flat_.clear();
        for (const Exc& e : s.exc) if (e.flat && e.peak >= 0.9 * pk) flat_.push_back(e.peak);
        if (flat_.size() >= 8) {
            std::sort(flat_.begin(), flat_.end());
            const double q10 = flat_[flat_.size() / 10], q50 = flat_[flat_.size() / 2];
            if (q10 >= 0.93 * q50) { s.top = q10; s.level = kMargin * q10; s.holdUntil = now_ + kHold; return; }
        }
        if (s.level > 0) {
            int same = 0;
            for (double p : flat_) if (p >= 0.92 * s.top && p <= 1.08 * s.top) ++same;
            if (same >= 2) s.holdUntil = now_ + kHold;
            if (now_ >= s.holdUntil) { s.level = 0; s.top = 0; }
        }
    }

    bool beyond(int k) const {
        const double v = buf_[k];
        return (side_[0].level > 0 && v >= side_[0].level) || (side_[1].level > 0 && -v >= side_[1].level);
    }
    bool unknown(int k) const { return !done_[k] && beyond(k); }

    void hop() {
        decide(side_[0]); decide(side_[1]);
        total_ += kHop;
        if (side_[0].level > 0 || side_[1].level > 0) {
            int k = kHist;
            while (k < kHist + kHop) {
                if (!unknown(k)) { ++k; continue; }
                // a group of unknown samples: runs closer together than the model order go together
                idx_.clear();
                int last = k, j = k;
                const int stop = kLen - kCtx;
                while (j < stop && j - last <= kOrder && int(idx_.size()) < kMaxUnknown) {
                    if (unknown(j)) { idx_.push_back(j); last = j; }
                    ++j;
                }
                repair();
                for (int u : idx_) { done_[u] = true; if (u < kHist + kHop) ++repaired_; }
                k = last + 1;
            }
        }
        for (int n = 0; n < kHop; ++n) out_[n] = float(buf_[kHist + n]);
        std::memmove(buf_, buf_ + kHop, sizeof(double) * size_t(kLen - kHop));
        std::memmove(done_, done_ + kHop, sizeof(bool) * size_t(kLen - kHop));
        std::fill(done_ + (kLen - kHop), done_ + kLen, false);
    }

    // Janssen's interpolation of the samples in idx_, three passes.
    void repair() {
        const int m = int(idx_.size());
        if (m == 0) return;
        const int lo = std::max(0, idx_.front() - kCtx), hi = std::min(kLen, idx_.back() + kCtx + 1);
        const int len = hi - lo, p = kOrder;
        if (len < 4 * p) return;
        // With too little known audio around them there is nothing to model: a
        // square wave or a wrecked recording is left as it is.
        int unk = 0;
        for (int k = lo; k < hi; ++k) if (beyond(k)) ++unk;   // rebuilt ones too: they are still at or over the level
        if (2 * unk > len) return;
        lim_.resize(size_t(m));
        // Clipping only ever takes a peak down, so each sample as it arrived is
        // the least its restored value can be.
        for (int i = 0; i < m; ++i) lim_[size_t(i)] = buf_[idx_[size_t(i)]];
        w_.resize(size_t(len)); B_.resize(size_t(m) * size_t(m)); rhs_.resize(size_t(m));
        const double pi = 3.14159265358979323846;
        for (int pass = 0; pass < 3; ++pass) {
            // the model, from the windowed stretch as it now stands
            for (int n = 0; n < len; ++n) w_[size_t(n)] = buf_[lo + n] * (0.5 - 0.5 * std::cos(2 * pi * n / (len - 1)));
            double r[kOrder + 1], a[kOrder + 1], b[kOrder + 1], t[kOrder + 1];
            for (int k = 0; k <= p; ++k) { double s = 0; for (int n = 0; n + k < len; ++n) s += w_[size_t(n)] * w_[size_t(n + k)]; r[k] = s; }
            r[0] = r[0] * 1.0001 + 1e-9;
            std::fill(a, a + p + 1, 0.0); a[0] = 1;
            double e = r[0];
            for (int k = 1; k <= p; ++k) {
                double acc = r[k];
                for (int i = 1; i < k; ++i) acc += a[i] * r[k - i];
                const double kk = -acc / e;
                for (int i = 1; i < k; ++i) t[i] = a[i] + kk * a[k - i];
                for (int i = 1; i < k; ++i) a[i] = t[i];
                a[k] = kk;
                e *= 1 - kk * kk;
                if (e <= 1e-12 * r[0]) break;
            }
            for (int k = 0; k <= p; ++k) { double s = 0; for (int i = 0; i + k <= p; ++i) s += a[i] * a[i + k]; b[k] = s; }
            // least squares for the unknown samples
            for (int i = 0; i < m; ++i) {
                const int ni = idx_[size_t(i)];
                for (int j2 = 0; j2 < m; ++j2) {
                    const int d = std::abs(ni - idx_[size_t(j2)]);
                    B_[size_t(i) * size_t(m) + size_t(j2)] = d <= p ? b[d] : 0.0;
                }
                B_[size_t(i) * size_t(m) + size_t(i)] += 1e-9 * b[0];
                double s = 0;
                size_t q = 0;                          // walk idx_ alongside to skip the unknown ones
                while (q < size_t(m) && idx_[q] < ni - p) ++q;
                for (int k = std::max(lo, ni - p); k <= std::min(hi - 1, ni + p); ++k) {
                    while (q < size_t(m) && idx_[q] < k) ++q;
                    if (q < size_t(m) && idx_[q] == k) continue;
                    s += b[std::abs(ni - k)] * buf_[k];
                }
                rhs_[size_t(i)] = -s;
            }
            if (!solve(m)) return;
            for (int i = 0; i < m; ++i) {
                const double l = lim_[size_t(i)], sg = l > 0 ? 1.0 : -1.0, al = std::fabs(l);
                double v = rhs_[size_t(i)] * sg;
                if (!(v >= al)) v = al;                // not below what arrived
                if (v > 4 * al) v = 4 * al;            // and never wild
                buf_[idx_[size_t(i)]] = v * sg;
            }
        }
    }

    // Cholesky solve of B_ x = rhs_, in place; false if B_ is not positive definite.
    bool solve(int m) {
        const size_t n = size_t(m);
        for (size_t i = 0; i < n; ++i) {
            for (size_t j = 0; j <= i; ++j) {
                double s = B_[i * n + j];
                for (size_t k = 0; k < j; ++k) s -= B_[i * n + k] * B_[j * n + k];
                if (i == j) { if (s <= 0) return false; B_[i * n + i] = std::sqrt(s); }
                else B_[i * n + j] = s / B_[j * n + j];
            }
        }
        for (size_t i = 0; i < n; ++i) { double s = rhs_[i]; for (size_t k = 0; k < i; ++k) s -= B_[i * n + k] * rhs_[k]; rhs_[i] = s / B_[i * n + i]; }
        for (size_t ii = n; ii-- > 0;) { double s = rhs_[ii]; for (size_t k = ii + 1; k < n; ++k) s -= B_[k * n + ii] * rhs_[k]; rhs_[ii] = s / B_[ii * n + ii]; }
        return true;
    }

    double buf_[kLen];
    bool done_[kLen];
    float out_[kHop];
    int i_ = 0;
    long long now_ = 0;
    Side side_[2];
    long long repaired_ = 0, total_ = 0;
    std::vector<int> idx_;
    std::vector<double> flat_, top_, lim_, w_, B_, rhs_;
};

}  // namespace airproc
