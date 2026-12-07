// Microphone processing: four mono channels, each with its own chain, plus
// priority ducking between them and a protected mix of all four.
//
// Per microphone, in this order:
//   gain / polarity / high-pass -> de-esser -> three-band gate -> EQ 1
//   -> leveller -> three-band compressor -> EQ 2 -> brick-wall limiter
//   -> output gain / on-off
//
// Every block is a textbook design: cookbook biquads, Linkwitz-Riley
// crossovers, feed-forward gain computers, a zero-crossing pitch estimate
// for the de-esser and gain sharing (D. Dugan, 1975) for the automatic mix.
// The delay through a channel is fixed at 3.5 ms whatever is switched on.
#pragma once
#include "dynamics.h"
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace airproc {

constexpr int kMics = 4;
constexpr int kMicBands = 3;
constexpr int kMicEq = 4;

struct MicEqBand {
    double type   = 0;       // 0 bell, 1 low shelf, 2 high shelf
    double freqHz = 1000;
    double gainDb = 0;
    double q      = 1.0;
};

struct MicParams {
    bool   on      = true;   // off = silent output
    bool   bypass  = false;  // straight through (same delay), for comparing
    double gainDb  = 0;
    bool   invert  = false;
    bool   hpfOn   = true;
    double hpfHz   = 80;

    bool   deessOn     = true;
    double deessMaxDb  = 8;     // most it may take off
    double deessQ      = 2.0;   // width of the cut
    double deessSensDb = -9;    // high band this close to the whole voice counts as an "s"

    bool   gateOn       = true;
    double gateXover[2] = {200, 3000};
    double gateMode[kMicBands]   = {3, 2, 2};        // 0 off, 1 alone, 2 master, 3 slave
    double gateThreshDb[kMicBands] = {-45, -45, -50};
    double gateRangeDb  = 18;    // how far a closed band is turned down
    double gateAttackMs = 0.5;
    double gateHoldMs   = 150;
    double gateReleaseMs = 250;

    bool      eq1On = true;
    MicEqBand eq1[kMicEq] = {{1, 100, 0, 0.7}, {0, 300, 0, 1.0}, {0, 3000, 0, 1.0}, {2, 8000, 0, 0.7}};

    AgcParams lev;               // slow leveller, so every voice arrives at the compressor alike

    bool      dynOn = true;
    double    dynXover[2] = {250, 3500};
    DynParams dyn[kMicBands];
    double    dynHoldDb = -50;   // voice below this: the compressor keeps the gain it had (-80 = never)

    bool      eq2On = true;
    MicEqBand eq2[kMicEq] = {{1, 100, 0, 0.7}, {0, 300, 0, 1.0}, {0, 3000, 0, 1.0}, {2, 8000, 0, 0.7}};

    bool   limOn        = true;
    double limCeilingDb = -3;
    double limReleaseMs = 80;
    double outGainDb    = 0;

    // between microphones
    bool   lead       = false;   // a lead voice turns the others down
    double duckDb     = 0;       // how far this microphone is turned down under a lead (0 = never)
    bool   inMix      = true;
    double mixLevelDb = 0;

    MicParams() {
        lev.enabled = true; lev.targetDb = -22; lev.gateDb = -45; lev.maxGainDb = 9; lev.minGainDb = -12; lev.riseSec = 3; lev.fallSec = 1; lev.windowSec = 0.3;
        dyn[0] = {-24, 2.5, 6, 20, 250, 0};
        dyn[1] = {-24, 3.0, 6, 10, 180, 0};
        dyn[2] = {-28, 3.0, 6, 5, 120, 0};
    }
};

struct MicBankParams {
    MicParams   mic[kMics];
    std::string name[kMics];     // who is on it
    double prioThreshDb  = -40;  // a lead above this turns the others down
    double prioAttackMs  = 15;
    double prioHoldMs    = 400;
    double prioReleaseMs = 500;
    bool   autoMix       = true; // share the gain between whoever is talking
    double mixCeilingDb  = -3;
};

struct MicMeters {
    float inPeak = 0, outPeak = 0;                 // linear
    float gateGr[kMicBands] = {0, 0, 0};           // dB taken off, >= 0
    float deessGr = 0, deessHz = 0;
    float levGainDb = 0;
    float compGr[kMicBands] = {0, 0, 0};
    float limGr = 0;
    float duckDb = 0;
};
struct MicBankMeters {
    MicMeters mic[kMics];
    float mixPeak = 0, mixLimGr = 0;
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

// Three-band Linkwitz-Riley split; the bands sum to an all-pass of the input.
class Crossover3 {
public:
    void setup(double fs, double f1, double f2) {
        const double q = 0.7071067811865476;
        f1 = std::clamp(f1, 40.0, 8000.0);
        f2 = std::clamp(f2, f1 * 1.5, 16000.0);
        for (int s = 0; s < 2; ++s) {
            lp1_[s].setLowpass(fs, f1, q); hp1_[s].setHighpass(fs, f1, q);
            lp2_[s].setLowpass(fs, f2, q); hp2_[s].setHighpass(fs, f2, q);
        }
        ap_.setAllpass(fs, f2, q);
    }
    inline void process(double x, double* b) {
        b[0] = ap_.process(lp1_[1].process(lp1_[0].process(x)));
        double rest = hp1_[1].process(hp1_[0].process(x));
        b[1] = lp2_[1].process(lp2_[0].process(rest));
        b[2] = hp2_[1].process(hp2_[0].process(rest));
    }

private:
    Biquad lp1_[2], hp1_[2], lp2_[2], hp2_[2], ap_;
};

class MicProcessor {
public:
    static constexpr int kGateLook = 96;     // 2 ms: the gate is open before the word arrives
    static constexpr int kLimLook  = 72;     // 1.5 ms
    static constexpr int kLatency  = kGateLook + kLimLook - 1;

    MicProcessor() { update(MicParams()); }
    void update(const MicParams& p);
    // In place.  Fills the meters with the worst case over these n samples.
    void process(float* x, size_t n, MicMeters& m);
    // Level of what just left the gate and compressor, for priority and mixing (mean square, ~30 ms).
    double power() const { return pow_; }

private:
    static constexpr double fs_ = 48000.0;
    MicParams p_;
    bool first_ = true;
    double gain_ = 1, outGain_ = 1, onGain_ = 1;
    Biquad hpf_[2];
    // de-esser
    Biquad dsHp_[2], dsBell_;
    double dsHi_ = 0, dsAll_ = 0, dsGr_ = 0, dsHz_ = 6500, dsPrev_ = 0;
    int dsCross_ = 0, dsCount_ = 0, dsTick_ = 0;
    // gate
    Crossover3 gx_;
    double gEnv_[kMicBands] = {0, 0, 0}, gDb_[kMicBands] = {0, 0, 0};
    int gHold_[kMicBands] = {0, 0, 0};
    bool gOpen_[kMicBands] = {false, false, false};
    std::vector<double> gBuf_[kMicBands];
    int gPos_ = 0;
    double gRelEnv_ = 0, gAtt_ = 0, gRel_ = 0;
    // EQs, leveller, compressor, limiter
    Biquad eq1_[kMicEq], eq2_[kMicEq];
    Agc lev_;
    Crossover3 dx_;
    DynStage dyn_[kMicBands];
    double dynEnv_ = 0;
    LookaheadLimiter lim_;
    double limRel_ = -1;
    std::vector<float> dry_;
    int dryPos_ = 0;
    double pow_ = 0;
};

class MicBank {
public:
    MicBank() { update(MicBankParams()); }
    void update(const MicBankParams& p);
    // in[i]: n samples for microphone i (null = silence).  out[i] and mix get n samples each.
    void process(const float* const* in, size_t n, std::vector<float>* out, std::vector<float>& mix);
    const MicBankMeters& meters() const { return m_; }

private:
    MicBankParams p_;
    MicProcessor mic_[kMics];
    MicBankMeters m_;
    double duck_[kMics] = {0, 0, 0, 0}, share_[kMics] = {1, 1, 1, 1}, mixGain_[kMics] = {1, 1, 1, 1};
    int leadHold_ = 0;
    bool mixReady_ = false;
    LookaheadLimiter mixLim_;
};

// ---- settings by name ----
struct MicDef {
    std::string key, label, group, unit;       // key without the microphone: "gate.range"; shared ones start "mics."
    double min, max, step;
    bool isBool;
    bool inPreset;                             // part of a voice preset (the sound), not of the desk set-up
    std::vector<std::string> choices;          // a list to pick from instead of a number
    std::function<double(const MicParams&)> get;
    std::function<void(MicParams&, double)> set;
};
struct MicSharedDef {
    std::string key, label, unit;
    double min, max, step;
    bool isBool;
    std::function<double(const MicBankParams&)> get;
    std::function<void(MicBankParams&, double)> set;
};
const std::vector<MicDef>& micDefs();
const std::vector<MicSharedDef>& micSharedDefs();

// "mic2.gate.range=18", "mic2.name=Pete", "mics.autoMix=1".
bool setMicParam(MicBankParams& p, const std::string& key, const std::string& value);
int loadMicText(MicBankParams& p, const std::string& text);
std::string dumpMics(const MicBankParams& p);                 // everything: a session
std::string dumpMicPreset(const MicParams& p);                // one voice, keys without "micN."
int loadMicPreset(MicParams& p, const std::string& text);     // leaves the desk set-up of that microphone alone
const std::vector<std::pair<std::string, std::string>>& micFactoryPresets();

} // namespace airproc
