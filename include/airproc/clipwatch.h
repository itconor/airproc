// Live judge of the FM clipper: is what it adds audible?
//
// The clipper's input, delayed by the clipper's own (fixed) delay, is what
// a perfectly clean clipper would have sent.  The monitor output minus that
// is exactly the distortion the clipper added, nothing else.  Every 1024
// samples (21 ms at 48 kHz) the distortion is compared, critical band by
// critical band, with the masking threshold of the clean signal; a frame is
// audible when any band rises more than 1.5 dB over its mask (the rule of
// ITU-R BS.1387).  Frames quieter than -60 dBFS are not judged.
//
// This is a measurement of the clipper's actual distortion fed back into its
// drive, the approach of the masking-controlled clippers of the late 1970s;
// nothing is predicted from features of the input.
#pragma once
#include "masking.h"
#include <array>

namespace airproc {

class ClipWatch {
public:
    static constexpr size_t kN = 2048, kHop = 1024;

    explicit ClipWatch(double fs = 48000.0, double fmax = 15000.0) : m_(fs, kN, 150.0, fmax) {
        win_.resize(kN);
        for (size_t i = 0; i < kN; ++i) win_[i] = 0.5 - 0.5 * std::cos(2 * kPi * double(i) / double(kN));
        for (auto& c : ch_) { c.ref.assign(kN, 0); c.out.assign(kN, 0); c.eRef.assign(size_t(m_.bands()), 0); c.eRes.assign(size_t(m_.bands()), 0); c.pAvg.assign(kN / 2 + 1, 0); }
        fa_.resize(kN); fb_.resize(kN);
        pr_.assign(kN / 2 + 1, 0);
    }

    // One sample per channel: the clean reference and what was sent.
    // Returns true when a frame was finished (look at judged()/audible()).
    bool push(float refL, float refR, float outL, float outR) {
        ch_[0].ref[pos_] = refL; ch_[0].out[pos_] = outL;
        ch_[1].ref[pos_] = refR; ch_[1].out[pos_] = outR;
        pos_ = (pos_ + 1) % kN;
        if (++fill_ < kHop) return false;
        fill_ = 0;
        if (++frames_ < 2) return false;                     // first window not full yet
        judged_ = false;
        audible_ = false;
        worstDb_ = -99;
        for (auto& c : ch_) frame(c);
        return true;
    }

    bool judged() const { return judged_; }     // the last frame was loud enough to judge
    bool audible() const { return audible_; }   // ... and its distortion was audible
    double worstDb() const { return worstDb_; } // highest band over its mask, dB

private:
    struct Chan {
        std::vector<float> ref, out;
        std::vector<double> eRef, eRes, pAvg;
        int warm = 0;
    };

    void frame(Chan& c) {
        for (size_t i = 0; i < kN; ++i) {
            size_t j = (pos_ + i) % kN;                       // oldest first
            fa_[i] = double(c.ref[j]) * win_[i];
            fb_[i] = double(c.out[j] - c.ref[j]) * win_[i];
        }
        fftInPlace(fa_);
        fftInPlace(fb_);
        std::vector<double>& rb = rb_; std::vector<double>& db = db_;
        rb.assign(size_t(m_.bands()), 0);
        db.assign(size_t(m_.bands()), 0);
        // Shaving a peak takes away, in part, a scaled copy of the same
        // sound: a level change, not distortion.  That part (the residue's
        // projection onto the reference, band by band) is left out.
        std::vector<std::complex<double>>& xb = xb_;
        xb.assign(size_t(m_.bands()), 0);
        double tot = 0;
        for (size_t k = m_.k0(); k <= m_.k1(); ++k) {
            pr_[k] = std::norm(fa_[k]);
            size_t b = size_t(m_.band(k));
            rb[b] += pr_[k];
            db[b] += std::norm(fb_[k]);
            xb[b] += fb_[k] * std::conj(fa_[k]);
            tot += pr_[k];
        }
        for (size_t b = 0; b < db.size(); ++b)
            if (rb[b] > 0) db[b] = std::max(0.0, db[b] - std::norm(xb[b]) / rb[b]);
        // ~85 ms of averaging, as the offline score does
        const double a = std::exp(-1.0 / 4.0);
        for (size_t b = 0; b < rb.size(); ++b) {
            c.eRef[b] = a * c.eRef[b] + (1 - a) * rb[b];
            c.eRes[b] = a * c.eRes[b] + (1 - a) * db[b];
        }
        // tonality from the averaged spectrum: a single frame's periodogram
        // is so ragged that everything looks tonal and the mask comes out low
        for (size_t k = m_.k0(); k <= m_.k1(); ++k) c.pAvg[k] = a * c.pAvg[k] + (1 - a) * pr_[k];
        if (c.warm < 4) { ++c.warm; return; }
        if (tot < m_.fullScale() * 1e-6) return;              // under -60 dBFS
        m_.mask(c.eRef, m_.tonality(c.pAvg), mask_);
        judged_ = true;
        for (int b = m_.lowBand(); b < m_.bands(); ++b) {
            double d = 10 * std::log10(c.eRes[size_t(b)] / mask_[size_t(b)] + 1e-30);
            if (d > worstDb_) worstDb_ = d;
        }
        if (worstDb_ > 1.5) audible_ = true;
    }

    MaskModel m_;
    std::vector<double> win_;
    std::array<Chan, 2> ch_;
    std::vector<std::complex<double>> fa_, fb_;
    std::vector<double> pr_, rb_, db_, mask_;
    std::vector<std::complex<double>> xb_;
    size_t pos_ = 0, fill_ = 0, frames_ = 0;
    bool judged_ = false, audible_ = false;
    double worstDb_ = -99;
};

// Rides the FM clipper drive so the clipper's distortion stays just under
// audible: each judged frame moves a short-window estimate of the audible
// share; above the target the drive comes down quickly, well under it the
// drive creeps up.  Silence and quiet passages hold it where it is.
struct ClipAdaptParams {
    bool   enabled    = false;
    double targetPct  = 2.0;    // audible frames allowed, %
    double maxBoostDb = 3.0;    // furthest above the preset drive
    double maxCutDb   = 3.0;    // furthest below it
};

class ClipAdapt {
public:
    void setup(const ClipAdaptParams& p, double framesPerSec) {
        p_ = p;
        fps_ = framesPerSec;
        if (!p_.enabled) db_ = 0;
        db_ = std::min(p_.maxBoostDb, std::max(-p_.maxCutDb, db_));
    }
    // One finished, judged frame.  busy: the clipper had real work in it.
    // Drive only goes ABOVE the preset's while the clipper is busy: in a
    // quiet intro more drive changes nothing, and a loop that kept raising it
    // there arrived at the chorus several dB too hot.  A cut always comes back
    // to the preset's drive once nothing is heard, busy or not: "busy" is read
    // after the cut, so a cut that waited for it stayed down for good and left
    // every quieter song after a loud one just quieter.  Coming back to the
    // preset's drive can never arrive hotter than a fixed drive would.
    void frame(bool audible, bool busy) {
        // Two windows: a short one notices distortion within a couple of
        // seconds (a sparse song starting with the drive the last loud one
        // left), a long one decides, slowly, that there is room for more.
        const double a = std::exp(-1.0 / (kWindowSec * fps_)), af = std::exp(-1.0 / (kFastSec * fps_));
        double v = audible ? 100.0 : 0.0;
        share_ = a * share_ + (1 - a) * v;                         // metered even when off
        fast_ = af * fast_ + (1 - af) * v;
        busy_ = a * busy_ + (1 - a) * (busy ? 1.0 : 0.0);
        if (!p_.enabled) return;
        double t = std::max(0.1, p_.targetPct);
        if (fast_ > t) db_ -= kCutDbPerSec / fps_ * std::min(1.0, (fast_ - t) / t);
        else if (share_ < 0.5 * t && fast_ < 0.5 * t) {
            if (busy && busy_ > 0.5) db_ += kRiseDbPerSec / fps_;
            else if (db_ < 0) db_ = std::min(0.0, db_ + kRiseDbPerSec / fps_);
        }
        db_ = std::min(p_.maxBoostDb, std::max(-p_.maxCutDb, db_));
    }
    double offsetDb() const { return p_.enabled ? db_ : 0.0; }
    double sharePct() const { return share_; }

private:
    static constexpr double kWindowSec = 10.0, kFastSec = 2.0, kCutDbPerSec = 1.0, kRiseDbPerSec = 0.05;
    ClipAdaptParams p_;
    double fps_ = 46.875, db_ = 0, share_ = 0, fast_ = 0, busy_ = 0;
};

} // namespace airproc
