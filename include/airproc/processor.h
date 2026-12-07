// The whole chain.  Input is 48 kHz stereo; outputs are
//   stream   48 kHz stereo, flat (no pre-emphasis), peak limited  -> streaming encoder
//   dab      the same kind of output with its own balance, drive and ceiling -> DAB encoder
//   mpx      192 kHz composite (stereo multiplex + pilot + RDS)   -> FM exciter
//   monitor  48 kHz stereo, what an FM receiver would hear (de-emphasised)
#pragma once
#include "dynamics.h"
#include "fm.h"
#include <array>
#include <vector>

namespace airproc {

// FM, DAB and streaming each have a complete five-band stage of their own.
enum Chain { kChainFm = 0, kChainDab = 1, kChainStream = 2, kChains = 3 };

struct ChainParams {
    std::array<double, kBands - 1> crossover{{120, 500, 2000, 6000}};
    std::array<DynParams, kBands> comp;
    std::array<DynParams, kBands> limit;
    std::array<double, kBands> bandMixDb{{0, 0, 0, 0, 0}};
};

struct Params {
    double hpfHz = 30.0;
    AgcParams agc;                           // shared: it rides the input level
    std::array<ChainParams, kChains> chain;

    // Streaming and DAB end in a drive into a look-ahead limiter and a ceiling.
    double streamDriveDb   = 0.0;
    double streamCeilingDb = -1.0;
    double dabDriveDb   = 0.0;
    double dabCeilingDb = -2.0;

    double preEmphasisUs = 50.0;     // 50 (Europe), 75 (Americas), 0 = off
    double fmDriveDb     = 3.0;      // gain into the final clipper
    ClipParams clip;
    MpxParams mpx;

    uint16_t rdsPi = 0x1000;
    int rdsPty = 0;
    std::string rdsPs = "AIRPROC";
    std::string rdsRt;

    Params();                        // fills in the default five-band settings for each chain
};

struct Output {
    std::vector<float> streamL, streamR;
    std::vector<float> dabL, dabR;
    std::vector<float> mpx;
    std::vector<float> monL, monR;
    void clear() { streamL.clear(); streamR.clear(); dabL.clear(); dabR.clear(); mpx.clear(); monL.clear(); monR.clear(); }
};

// Running totals since start (used by the offline tool).
struct Meters {
    double agcGainDb = 0;
    std::array<double, kBands> compMaxDb{{0, 0, 0, 0, 0}};
    std::array<double, kBands> limitMaxDb{{0, 0, 0, 0, 0}};
    double clipFraction = 0;         // share of samples the final clipper touched
    double compositeClipFraction = 0;
};

// What happened in the last process() call (used for live metering).
struct BlockMeters {
    float inPeak[2] = {0, 0};
    float agcGainDb = 0;                 // of the FM chain's input
    float chainAgcDb[kChains] = {};
    float chainInPeak[kChains] = {};
    float compGr[kChains][kBands] = {};
    float limitGr[kChains][kBands] = {};
    float streamPeak = 0;
    float dabPeak = 0;
    float monPeak = 0;
    float mpxPeak = 0;
    float clipFraction = 0;
    float compositeClipFraction = 0;
};

class Processor {
public:
    explicit Processor(const Params& p);
    // Appends to out.  n frames of 48 kHz audio in, n frames of stream and
    // monitor and 4n samples of MPX out.
    void process(const float* l, const float* r, size_t n, Output& out);
    // The same, with a separate input for each chain (FM, DAB, Streaming).
    // Chains given the same input share one high-pass and AGC.
    void process(const float* const* l, const float* const* r, size_t n, Output& out);
    // Change settings while running; filter state is kept.
    void update(const Params& p);
    Meters meters() const;
    const BlockMeters& blockMeters() const { return bm_; }
    RdsEncoder& rds() { return rds_; }

private:
    void apply(const Params& p, bool first);

    Params p_;
    Biquad hpf_[kChains][2];             // one front end per chain: each can have its own input
    Agc agc_[kChains];
    struct ChainState {
        Crossover5 xo[2];
        DynStage comp[kBands], limit[kBands];
        double mix[kBands];
    };
    ChainState ch_[kChains];
    double streamDrive_ = 1, dabDrive_ = 1, fmDrive_ = 1;
    LookaheadLimiter streamLim_, dabLim_;
    Resampler up_[2];
    PreEmphasis pre_[2], de_[2];
    FinalClipper clip_[2];
    MpxEncoder enc_;
    RdsEncoder rds_;
    Meters m_;
    BlockMeters bm_;
    std::vector<float> upL_, upR_;
};

} // namespace airproc
