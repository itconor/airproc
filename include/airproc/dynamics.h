// Crossover, AGC, band compressor/limiter and look-ahead peak limiter.
#pragma once
#include "filters.h"
#include <algorithm>
#include <array>
#include <deque>

namespace airproc {

constexpr int kBands = 5;

// ---------------------------------------------------------------------------
// Five-band Linkwitz-Riley (4th order) crossover.  Each lower band is passed
// through the all-pass equivalents of the crossovers above it, so the five
// bands sum to an all-pass (flat magnitude) version of the input.
// One instance per channel.
// ---------------------------------------------------------------------------
class Crossover5 {
public:
    void setup(double fs, const std::array<double, kBands - 1>& freqs) {
        const double q = 0.7071067811865476;
        for (int i = 0; i < kBands - 1; ++i) {
            for (int s = 0; s < 2; ++s) {
                lp_[i][s].setLowpass(fs, freqs[i], q);
                hp_[i][s].setHighpass(fs, freqs[i], q);
            }
            for (int b = 0; b < kBands; ++b) ap_[b][i].setAllpass(fs, freqs[i], q);
        }
    }
    inline void process(double x, double* bands) {
        double rest = x;
        for (int i = 0; i < kBands - 1; ++i) {
            double lo = lp_[i][1].process(lp_[i][0].process(rest));
            rest = hp_[i][1].process(hp_[i][0].process(rest));
            for (int j = i + 1; j < kBands - 1; ++j) lo = ap_[i][j].process(lo);
            bands[i] = lo;
        }
        bands[kBands - 1] = rest;
    }

private:
    Biquad lp_[kBands - 1][2], hp_[kBands - 1][2], ap_[kBands][kBands - 1];
};

// ---------------------------------------------------------------------------
// Slow gated wideband AGC (stereo linked, feed-forward on RMS level).
// ---------------------------------------------------------------------------
struct AgcParams {
    bool   enabled   = true;
    double targetDb  = -20.0;  // RMS level the AGC steers towards
    double gateDb    = -45.0;  // below this the gain is frozen
    double maxGainDb = 15.0;
    double minGainDb = -15.0;
    double riseSec   = 6.0;    // time constant when gain is increasing
    double fallSec   = 2.0;    // time constant when gain is decreasing
    double windowSec = 0.4;    // level measurement window
};

class Agc {
public:
    void setup(double fs, const AgcParams& p) {
        p_ = p;
        cLvl_ = 1 - std::exp(-1 / (fs * p.windowSec));
        cUp_  = 1 - std::exp(-1 / (fs * p.riseSec));
        cDn_  = 1 - std::exp(-1 / (fs * p.fallSec));
    }
    inline void process(double& l, double& r) {
        if (!p_.enabled) return;
        ms_ += cLvl_ * (0.5 * (l * l + r * r) - ms_);
        double lvl = 10 * std::log10(ms_ + 1e-12);
        if (lvl > p_.gateDb) {
            double want = std::clamp(p_.targetDb - lvl, p_.minGainDb, p_.maxGainDb);
            gDb_ += (want > gDb_ ? cUp_ : cDn_) * (want - gDb_);
            g_ = dbToLin(gDb_);
        }
        l *= g_; r *= g_;
    }
    double gainDb() const { return gDb_; }

private:
    AgcParams p_;
    double ms_ = 0, gDb_ = 0, g_ = 1, cLvl_ = 0, cUp_ = 0, cDn_ = 0;
};

// ---------------------------------------------------------------------------
// Downward expander (stereo linked), ahead of the AGC.  Below the threshold
// the level is turned down further, by up to rangeDb, so the noise of a
// phone line or an outside-broadcast feed is not carried up by the AGC and
// the compressors in the pauses.  Opens fast, closes at the release time.
// ---------------------------------------------------------------------------
struct ExpanderParams {
    bool   enabled     = false;
    double thresholdDb = -50.0;  // input level below which it works
    double ratio       = 2.0;    // 2 = each dB under the threshold becomes two
    double rangeDb     = 12.0;   // the most it takes off
    double releaseMs   = 250.0;  // how fast it closes
};

class Expander {
public:
    void setup(double fs, const ExpanderParams& p) {
        p_ = p;
        cEnvUp_ = 1 - std::exp(-1000.0 / (fs * 1.0));
        cEnvDn_ = 1 - std::exp(-1000.0 / (fs * 60.0));
        cOpen_  = 1 - std::exp(-1000.0 / (fs * 3.0));
        cClose_ = 1 - std::exp(-1000.0 / (fs * p.releaseMs));
        if (!p.enabled) gr_ = 0;
    }
    inline void process(double& l, double& r) {
        if (!p_.enabled) return;
        double pk = std::max(std::fabs(l), std::fabs(r));
        env_ += (pk > env_ ? cEnvUp_ : cEnvDn_) * (pk - env_);
        if ((n_++ & 7) == 0) {                        // the gain law every 8 samples; the gain itself glides
            double under = p_.thresholdDb - 20 * std::log10(env_ + 1e-9);
            const double knee = 6.0;
            double want;
            if (under <= -knee / 2) want = 0;
            else if (under >= knee / 2) want = (p_.ratio - 1) * under;
            else { double t = under + knee / 2; want = (p_.ratio - 1) * t * t / (2 * knee); }
            want_ = std::min(want, p_.rangeDb);
        }
        gr_ += (want_ < gr_ ? cOpen_ : cClose_) * (want_ - gr_);
        if (gr_ < 1e-4) return;
        double g = std::exp(-0.11512925464970229 * gr_);
        l *= g; r *= g;
    }
    double reductionDb() const { return gr_; }

private:
    ExpanderParams p_;
    double cEnvUp_ = 0, cEnvDn_ = 0, cOpen_ = 0, cClose_ = 0, env_ = 0, want_ = 0, gr_ = 0;
    unsigned n_ = 0;
};

// ---------------------------------------------------------------------------
// Four-section equaliser: low shelf, two bells, high shelf.  It sits after
// the five bands have been summed, so what it adds is not evened out again
// by the multiband AGC and the compressors.  One instance per channel.
// ---------------------------------------------------------------------------
struct EqParams {
    bool   enabled  = false;
    double lowHz    = 80,   lowDb  = 0;
    double mid1Hz   = 300,  mid1Db = 0, mid1Q = 1.0;
    double mid2Hz   = 3000, mid2Db = 0, mid2Q = 1.0;
    double highHz   = 8000, highDb = 0;
};

class Eq4 {
public:
    void setup(double fs, const EqParams& p) {
        on_[0] = p.enabled && p.lowDb != 0;  on_[1] = p.enabled && p.mid1Db != 0;
        on_[2] = p.enabled && p.mid2Db != 0; on_[3] = p.enabled && p.highDb != 0;
        setEqBiquad(s_[0], fs, 1, p.lowHz, p.lowDb, 0.7071);
        setEqBiquad(s_[1], fs, 0, p.mid1Hz, p.mid1Db, p.mid1Q);
        setEqBiquad(s_[2], fs, 0, p.mid2Hz, p.mid2Db, p.mid2Q);
        setEqBiquad(s_[3], fs, 2, p.highHz, p.highDb, 0.7071);
    }
    inline double process(double x) {
        for (int i = 0; i < 4; ++i) if (on_[i]) x = s_[i].process(x);
        return x;
    }

private:
    Biquad s_[4];
    bool on_[4] = {false, false, false, false};
};

// ---------------------------------------------------------------------------
// Stereo tools, at a chain's input: width, and mono bass.  Both are fixed
// settings on the whole stereo difference (left minus right); nothing here
// follows the programme or works band by band.
// ---------------------------------------------------------------------------
struct StereoParams {
    double widthPct   = 100.0;   // 0 = mono, 100 = as it comes, 200 = twice the difference
    double monoBassHz = 0.0;     // below this the two channels are made the same; 0 = off
};

class StereoTool {
public:
    void setup(double fs, const StereoParams& p) {
        w_ = p.widthPct / 100.0;
        hpOn_ = p.monoBassHz >= 20.0;
        if (hpOn_ && p.monoBassHz != hz_) hp_.setHighpass(fs, p.monoBassHz, 0.7071067811865476);
        hz_ = p.monoBassHz;
        on_ = hpOn_ || std::fabs(w_ - 1.0) > 1e-9;
    }
    inline void process(double& l, double& r) {
        if (!on_) return;
        double m = 0.5 * (l + r), s = 0.5 * (l - r);
        if (hpOn_) s = hp_.process(s);
        s *= w_;
        l = m + s; r = m - s;
    }

private:
    Biquad hp_;
    double w_ = 1, hz_ = 0;
    bool on_ = false, hpOn_ = false;
};

// ---------------------------------------------------------------------------
// Bass enhancement, at a chain's input.  Small loudspeakers cannot play the
// lowest octave, but the ear fills in a bass note from its harmonics.
//
// The bass below freqHz is taken off the mono sum and split into three bands
// half an octave wide, so that as a rule one band holds one note.  In each
// band the signal is divided by its own level (u runs from -1 to 1) and put
// through 2u^2-1 and 4u^3-3u, which turn a sine into exactly its second and
// third harmonic and nothing else, then multiplied by the level again so the
// harmonics follow the bass.  Two notes in different bands do not meet in a
// shaper, so they make no tones that belong to neither of them.  (The first
// version shaped the whole bass at once: two notes gave a sum tone as loud as
// the harmonics, and on music it was heard as distortion.)  What is made is
// band-limited and added to both channels; the bass itself is left as it was.
// ---------------------------------------------------------------------------
struct BassEnhParams {
    bool   enabled  = false;
    double freqHz   = 90.0;      // harmonics are made from what is below this
    double amountDb = -18.0;     // the second harmonic against the note it comes from; the third is 6 dB under that
};

class BassEnhancer {
public:
    static constexpr int kBands = 3;
    void setup(double fs, const BassEnhParams& p) {
        const double q = 0.7071067811865476;
        if (p.freqHz != hz_) {
            double edge[kBands + 1];
            for (int i = 0; i <= kBands; ++i) edge[i] = p.freqHz * std::pow(2.0, -0.5 * (kBands - i));
            for (Biquad& f : inHp_) f.setHighpass(fs, edge[0], q);
            for (Biquad& f : inLp_) f.setLowpass(fs, edge[kBands], q);
            // The bands are split the way a loudspeaker crossover is (Linkwitz-Riley), so a note that
            // falls between two bands is in step in both and its harmonics add up instead of cancelling.
            for (Biquad& f : lp1_) f.setLowpass(fs, edge[1], q);
            for (Biquad& f : hp1_) f.setHighpass(fs, edge[1], q);
            for (Biquad& f : lp2_) f.setLowpass(fs, edge[2], q);
            for (Biquad& f : hp2_) f.setHighpass(fs, edge[2], q);
            for (Biquad& f : apLp_) f.setLowpass(fs, edge[2], q);
            for (Biquad& f : apHp_) f.setHighpass(fs, edge[2], q);
            for (int b = 0; b < kBands; ++b) {
                double mid = std::sqrt(edge[b] * edge[b + 1]);
                band_[b].fall = std::exp(-1.0 / (fs * 6.0 / mid));       // the level falls over six cycles,
                band_[b].smooth = 1 - std::exp(-1.0 / (fs * 1.0 / mid)); // and its steps are smoothed over one
            }
            for (Biquad& f : outHp_) f.setHighpass(fs, 0.7 * p.freqHz, q);
            for (Biquad& f : outLp_) f.setLowpass(fs, 3.2 * p.freqHz, q);
            hz_ = p.freqHz;
        }
        on_ = p.enabled;
        gain_ = std::pow(10.0, p.amountDb / 20.0);
    }
    inline void process(double& l, double& r) {
        if (!on_) return;
        double x = 0.5 * (l + r);
        x = inLp_[1].process(inLp_[0].process(inHp_[1].process(inHp_[0].process(x))));
        const double lo = lp1_[1].process(lp1_[0].process(x)), hi = hp1_[1].process(hp1_[0].process(x));
        double v[kBands];
        v[0] = apLp_[1].process(apLp_[0].process(lo)) + apHp_[1].process(apHp_[0].process(lo));   // the phase the upper split gives the other two
        v[1] = lp2_[1].process(lp2_[0].process(hi));
        v[2] = hp2_[1].process(hp2_[0].process(hi));
        double h = 0;
        for (int i = 0; i < kBands; ++i) {
            Band& b = band_[i];
            double a = std::fabs(v[i]);
            b.peak = a > b.peak ? a : b.peak * b.fall;
            b.env += b.smooth * (b.peak - b.env);
            if (b.env < 1e-5) continue;                                  // under -100 dBFS: nothing to make harmonics of
            double u = v[i] / b.env;
            if (u > 1.2) u = 1.2; else if (u < -1.2) u = -1.2;           // a note starting, before the level has caught up
            h += b.env * ((2 * u * u - 1) + 0.5 * (4 * u * u * u - 3 * u));
        }
        h = outLp_[1].process(outLp_[0].process(outHp_[1].process(outHp_[0].process(h))));
        l += gain_ * h; r += gain_ * h;
    }

private:
    struct Band { double peak = 0, env = 0, fall = 0, smooth = 0; };
    Band band_[kBands];
    Biquad inHp_[2], inLp_[2], lp1_[2], hp1_[2], lp2_[2], hp2_[2], apLp_[2], apHp_[2], outHp_[2], outLp_[2];
    double hz_ = 0, gain_ = 0;
    bool on_ = false;
};

// ---------------------------------------------------------------------------
// Filters for an output that goes to a lossy codec (DAB, streaming).  A codec
// at a low bit rate spends bits on the top octave and on the stereo
// difference up there, and takes them from the rest.  A steep low-pass at the
// bandwidth the bit rate can carry, and the top of the stereo difference
// rolled off (the highs become mono), leave it more bits for what is heard.
// Both are fixed filters.
// ---------------------------------------------------------------------------
struct CodecParams {
    bool   enabled      = false;
    double lowpassHz    = 15000.0;   // 20000 = no low-pass
    double sideLowpassHz = 20000.0;  // the stereo difference is rolled off above this; 20000 = left alone
};

class CodecFilter {
public:
    void setup(double fs, const CodecParams& p) {
        static const double q8[4] = {0.5097955791, 0.6013448869, 0.8999762231, 2.5629154478};   // 8th-order Butterworth
        lpOn_ = p.enabled && p.lowpassHz < 19999.0;
        sOn_ = p.enabled && p.sideLowpassHz < 19999.0;
        if (p.lowpassHz != lpHz_) { for (int c = 0; c < 2; ++c) for (int i = 0; i < 4; ++i) lp_[c][i].setLowpass(fs, p.lowpassHz, q8[i]); lpHz_ = p.lowpassHz; }
        if (p.sideLowpassHz != sHz_) { for (Biquad& b : s_) b.setLowpass(fs, p.sideLowpassHz, 0.7071067811865476); sHz_ = p.sideLowpassHz; }
    }
    inline void process(double& l, double& r) {
        if (sOn_) {
            double m = 0.5 * (l + r), s = s_[1].process(s_[0].process(0.5 * (l - r)));
            l = m + s; r = m - s;
        }
        if (lpOn_) for (int i = 0; i < 4; ++i) { l = lp_[0][i].process(l); r = lp_[1][i].process(r); }
    }

private:
    Biquad lp_[2][4], s_[2];
    double lpHz_ = 0, sHz_ = 0;
    bool lpOn_ = false, sOn_ = false;
};

// A delay of whole samples that can be set while running (its contents are
// dropped when the length changes).
class LongDelay {
public:
    void set(size_t n) { if (n == n_) return; n_ = n; buf_.assign(n ? n : 1, 0.0f); pos_ = 0; }
    inline float process(float x) {
        if (!n_) return x;
        float y = buf_[pos_];
        buf_[pos_] = x;
        if (++pos_ == n_) pos_ = 0;
        return y;
    }

private:
    std::vector<float> buf_{0.0f};
    size_t n_ = 0, pos_ = 0;
};

// ---------------------------------------------------------------------------
// Bass clipper (FM).  The signal is split in two at splitHz (Linkwitz-Riley,
// so the two halves sum to an all-pass of the input), the low half is
// clipped, and what the clipping added is low-passed at four times the split
// before it goes back in: the bass keeps its low harmonics and loses the
// buzz.  Heavy bass is then held under the final clipper's level by a clipper
// of its own, and no longer forces the final clipper to cut into the voices
// and the highs riding on top of it.  (Clipping the bass separately from the
// rest: multiband clipping, published 1983.)  One instance per channel.
// ---------------------------------------------------------------------------
struct BassClipParams {
    bool   enabled = false;
    double splitHz = 150.0;
    double levelDb = -3.0;       // clip level, dB under the final clipper's
};

class BassClipper {
public:
    static constexpr int kPasses = 4;
    void setup(double fs, const BassClipParams& p) {
        const double q = 0.7071067811865476;
        if (p.enabled != on_ || p.splitHz != hz_) {
            for (int s = 0; s < 2; ++s) { lp_[s].setLowpass(fs, p.splitHz, q); hp_[s].setHighpass(fs, p.splitHz, q); }
            for (Biquad& b : post_) b.setLowpass(fs, std::min(4 * p.splitHz, 0.4 * fs), q);
        }
        on_ = p.enabled; hz_ = p.splitHz;
    }
    // t = the clip level for this sample (linear).  Returns true if it clipped.
    inline bool process(double& x, double t) {
        if (!on_) return false;
        double lo = lp_[1].process(lp_[0].process(x));
        double hi = hp_[1].process(hp_[0].process(x));
        bool hit = false;
        // Filtering what the clip took off lets some of the peak back; each
        // further pass takes off what the one before left.
        for (int i = 0; i < kPasses; ++i) {
            double c = lo > t ? t : (lo < -t ? -t : lo);
            if (c != lo && i == 0) hit = true;
            lo += post_[i].process(c - lo);
        }
        x = hi + lo;
        return hit;
    }

private:
    Biquad lp_[2], hp_[2], post_[kPasses];
    bool on_ = false;
    double hz_ = 0;
};

// ---------------------------------------------------------------------------
// Phase rotator.  All-pass filters around 200 Hz: the level at every frequency
// is unchanged, but the low harmonics of a voice are shifted against each
// other, which makes a lopsided waveform (taller on one side of zero than the
// other, as most voices are) more even.  The clipper and limiters then have
// less to take off.  The technique dates from the 1950s (L. Kahn).
// One instance per channel; both channels must have the same settings.
// ---------------------------------------------------------------------------
struct RotatorParams {
    bool   enabled = true;
    double freqHz  = 200.0;
};

class PhaseRotator {
public:
    void setup(double fs, const RotatorParams& p) {
        on_ = p.enabled;
        for (Biquad& b : ap_) b.setAllpass(fs, p.freqHz, 0.5);     // Q 0.5: each is two first-order sections
    }
    inline double process(double x) {
        if (!on_) return x;
        return ap_[1].process(ap_[0].process(x));
    }

private:
    bool on_ = true;
    Biquad ap_[2];
};

// ---------------------------------------------------------------------------
// Slow multiband AGC.  Sits between the wideband AGC and the band
// compressors and works on the same five bands.  Each band is steered slowly
// towards its own target level, so the tonal balance going into the
// compressors is about the same from one record to the next.  A band is left
// alone while that band itself is nearly empty (so hiss is not pulled up
// under a bare voice); each band's hold looks at its own level only, never
// at the whole programme or at the wideband AGC.  No band may sit
// further than couplingDb from the average of the five.
// Stereo linked.  The gains are worked out every 16 samples.
// ---------------------------------------------------------------------------
struct MbAgcParams {
    bool   enabled    = true;
    std::array<double, kBands> targetDb{{-11.5, -6, -8.5, -15, -21}};      // RMS level of each band, dB (in Params: relative to the AGC target)
    double rangeDb    = 6.0;     // each band's gain stays within +/- this
    double couplingDb = 3.0;     // and within this of the average of all five
    double riseSec    = 12.0;
    double fallSec    = 6.0;
    double bandGateDb = 18.0;    // a band this far under its own target holds
};

class MultibandAgc {
public:
    void setup(double fs, const MbAgcParams& p) {
        p_ = p;
        const double rate = fs / kStep;
        cLvl_ = 1 - std::exp(-1 / (rate * 0.4));
        cUp_  = 1 - std::exp(-1 / (rate * p.riseSec));
        cDn_  = 1 - std::exp(-1 / (rate * p.fallSec));
        if (!p.enabled) for (int b = 0; b < kBands; ++b) { gDb_[b] = 0; g_[b] = 1; inc_[b] = 0; }
    }
    inline void process(double* bl, double* br) {
        if (!p_.enabled) return;
        for (int b = 0; b < kBands; ++b) {
            acc_[b] += 0.5 * (bl[b] * bl[b] + br[b] * br[b]);
            g_[b] += inc_[b];                    // straight line to the next value: no steps to hear
            bl[b] *= g_[b]; br[b] *= g_[b];
        }
        if (++n_ == kStep) step();
    }
    double gainDb(int b) const { return gDb_[b]; }

private:
    static constexpr int kStep = 16;
    void step() {
        double lvl[kBands];
        for (int b = 0; b < kBands; ++b) {
            ms_[b] += cLvl_ * (acc_[b] / kStep - ms_[b]);
            acc_[b] = 0;
            lvl[b] = 10 * std::log10(ms_[b] + 1e-12);
        }
        n_ = 0;
        for (int b = 0; b < kBands; ++b) inc_[b] = 0;
        for (int b = 0; b < kBands; ++b) {
            if (lvl[b] < p_.targetDb[size_t(b)] - p_.bandGateDb) continue;
            double want = std::clamp(p_.targetDb[size_t(b)] - lvl[b], -p_.rangeDb, p_.rangeDb);
            gDb_[b] += (want > gDb_[b] ? cUp_ : cDn_) * (want - gDb_[b]);
        }
        double avg = 0;
        for (int b = 0; b < kBands; ++b) avg += gDb_[b];
        avg /= kBands;
        for (int b = 0; b < kBands; ++b) {
            gDb_[b] = std::clamp(gDb_[b], avg - p_.couplingDb, avg + p_.couplingDb);
            inc_[b] = (dbToLin(gDb_[b]) - g_[b]) / kStep;
        }
    }
    MbAgcParams p_;
    double acc_[kBands] = {}, ms_[kBands] = {}, gDb_[kBands] = {}, g_[kBands] = {1, 1, 1, 1, 1}, inc_[kBands] = {};
    double cLvl_ = 0, cUp_ = 0, cDn_ = 0;
    int n_ = 0;
};

// ---------------------------------------------------------------------------
// Feed-forward compressor / limiter stage (stereo linked, dB-domain gain
// smoothing).  Used twice per band: slow compressor, then fast limiter.
// ---------------------------------------------------------------------------
struct DynParams {
    double thresholdDb = -20.0;
    double ratio       = 3.0;    // >= 1; large values act as a limiter
    double kneeDb      = 6.0;
    double attackMs    = 20.0;
    double releaseMs   = 400.0;
    double makeupDb    = 0.0;
};

class DynStage {
public:
    void setup(double fs, const DynParams& p) {
        p_ = p;
        cAtt_ = 1 - std::exp(-1000.0 / (fs * p.attackMs));
        cRel_ = 1 - std::exp(-1000.0 / (fs * p.releaseMs));
        slope_ = 1.0 - 1.0 / p.ratio;
        makeup_ = dbToLin(p.makeupDb);
    }
    inline void process(double& l, double& r) {
        double pk = std::max(std::fabs(l), std::fabs(r));
        double over = 20 * std::log10(pk + 1e-9) - p_.thresholdDb;
        double want;                                  // wanted gain reduction, dB >= 0
        if (over <= -p_.kneeDb / 2) want = 0;
        else if (over >= p_.kneeDb / 2) want = slope_ * over;
        else { double t = over + p_.kneeDb / 2; want = slope_ * t * t / (2 * p_.kneeDb); }
        gr_ += (want > gr_ ? cAtt_ : cRel_) * (want - gr_);
        double g = std::pow(10.0, -gr_ / 20.0) * makeup_;
        l *= g; r *= g;
    }
    // Applies the gain it had, without letting it move (a pause in the voice).
    inline void held(double& l, double& r) {
        double g = std::pow(10.0, -gr_ / 20.0) * makeup_;
        l *= g; r *= g;
    }
    double reductionDb() const { return gr_; }

private:
    DynParams p_;
    double cAtt_ = 0, cRel_ = 0, slope_ = 0, makeup_ = 1, gr_ = 0;
};

// ---------------------------------------------------------------------------
// Look-ahead brick-wall peak limiter (stereo linked), for the non-FM output.
// Gain = sliding minimum of the needed gain over the look-ahead window,
// released exponentially, then box-averaged over the same window.  The
// averaged gain is never above what the delayed sample needs, so sample
// peaks never exceed the ceiling.
// ---------------------------------------------------------------------------
class LookaheadLimiter {
public:
    void setCeiling(double ceilingDb) { ceil_ = dbToLin(ceilingDb); }
    void setup(double fs, double ceilingDb, double lookaheadMs = 3.0, double releaseMs = 120.0) {
        ceil_ = dbToLin(ceilingDb);
        n_ = std::max(2, int(fs * lookaheadMs / 1000.0));
        cRel_ = 1 - std::exp(-1000.0 / (fs * releaseMs));
        dl_.set(n_ - 1); dr_.set(n_ - 1);
        box_.assign(n_, 1.0); boxSum_ = n_; boxPos_ = 0;
        minq_.clear(); idx_ = 0; rel_ = 1.0;
    }
    inline void process(float& l, float& r) { process(l, r, std::max(std::fabs(l), std::fabs(r))); }
    // The same with the peak supplied by the caller (a true-peak reading of this sample).
    inline void process(float& l, float& r, double pk) {
        double need = pk > ceil_ ? ceil_ / pk : 1.0;
        while (!minq_.empty() && minq_.back().second >= need) minq_.pop_back();
        minq_.emplace_back(idx_, need);
        if (minq_.front().first <= idx_ - n_) minq_.pop_front();
        ++idx_;
        double m = minq_.front().second;
        rel_ = std::min(m, rel_ + cRel_ * (1.0 - rel_));
        boxSum_ += rel_ - box_[boxPos_];
        box_[boxPos_] = rel_;
        boxPos_ = boxPos_ + 1 == n_ ? 0 : boxPos_ + 1;
        if (boxPos_ == 0) {                       // re-sum now and then to stop drift
            boxSum_ = 0;
            for (double v : box_) boxSum_ += v;
        }
        float g = float(boxSum_ / n_);
        g_ = g;
        l = dl_.process(l) * g;
        r = dr_.process(r) * g;
    }

    double gain() const { return g_; }           // gain on the sample that just left

private:
    double g_ = 1;
    double ceil_ = 1, cRel_ = 0, rel_ = 1, boxSum_ = 0;
    int n_ = 2, boxPos_ = 0;
    long long idx_ = 0;
    Delay dl_, dr_;
    std::vector<double> box_;
    std::deque<std::pair<long long, double>> minq_;
};

} // namespace airproc
