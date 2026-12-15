// The whole chain.  Input is 48 kHz stereo; outputs are
//   stream   48 kHz stereo, flat (no pre-emphasis), peak limited  -> streaming encoder
//   dab      the same kind of output with its own balance, drive and ceiling -> DAB encoder
//   mpx      192 kHz composite (stereo multiplex + pilot + RDS)   -> FM exciter
//   monitor  48 kHz stereo, what an FM receiver would hear (de-emphasised)
#pragma once
#include "dynamics.h"
#include "fm.h"
#include "loudness.h"
#include "classify.h"
#include "clipwatch.h"
#include "declip.h"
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
    EqParams eq;                             // after the bands are summed
    StereoParams stereo;                     // at the chain's input
    BassEnhParams bassEnh;                   // at the chain's input
    CodecParams codec;                       // DAB and streaming: after the equaliser
};

// What belongs to the station and its installation, not to a preset:
// loading a preset leaves these alone.
struct StationParams {
    double delayMs[kChains] = {0, 0, 0};     // output delay per chain, to line FM, DAB and streaming up
    double cueGainDb = 6.0;                  // presenter monitor: gain after the AGC
    bool rdsTp = false, rdsTa = false, rdsMusic = true;
    bool rdsRtPlus = false;                  // tag artist and title in the radiotext (RT+)
    std::string rdsAf;                       // alternative frequencies, MHz, separated by commas
    // Test tone in place of the programme, for lining up what follows.  Not saved: a restart is back on programme.
    //   1  1 kHz at -18 dBFS on both channels of every output (MPX: the same tone in mono, no pilot)
    //   2  the same on the left channel only
    //   3  FM: 400 Hz at 100 % modulation on the MPX output, no pilot (set the exciter to +-75 kHz with it)
    //   4  FM: the pilot by itself, at its set level
    //   5  FM: 31187.3 Hz at 100 %: at exactly +-75 kHz the carrier disappears (first Bessel null)
    int tone = 0;
};

struct Params {
    double hpfHz = 30.0;
    RotatorParams rotator;                   // shared, like the high-pass and AGC
    DeclipParams declip;                     // puts clipped peaks back, before everything else
    ExpanderParams expander;                 // shared: ahead of the AGC
    AgcParams agc;                           // shared: it rides the input level
    MbAgcParams mbagc;                       // shared; targetDb here is relative to agc.targetDb
    std::array<ChainParams, kChains> chain;

    // Streaming and DAB end in a drive into a look-ahead limiter and a ceiling.
    double streamDriveDb   = 0.0;
    double streamCeilingDb = -1.0;
    double dabDriveDb   = 0.0;
    double dabCeilingDb = -2.0;
    bool truePeak = true;                    // the two limiters work to the true (between-sample) peak
    LoudnessTrimParams streamLoud, dabLoud{false, -18.0, 6.0};   // hold the output at a LUFS target
    MpxPowerParams mpxPower;                 // ITU-R BS.412 multiplex power limit

    double preEmphasisUs = 50.0;     // 50 (Europe), 75 (Americas), 0 = off
    double fmDriveDb     = 3.0;      // gain into the final clipper
    ClipParams clip;
    BassClipParams bassClip;         // a clipper of its own for the bass, ahead of the final clipper
    HfLimitParams hfLimit;           // gives bright peaks less pre-emphasis instead of clipping them hard
    ClipAdaptParams clipAdapt;       // ride fmDriveDb so the clipper stays just under audible
    MpxParams mpx;

    uint16_t rdsPi = 0x1000;
    int rdsPty = 0;
    std::string rdsPs = "AIRPROC";
    std::string rdsRt;
    StationParams station;

    Params();                        // fills in the default five-band settings for each chain
};

struct Output {
    std::vector<float> streamL, streamR;
    std::vector<float> dabL, dabR;
    std::vector<float> mpx;
    std::vector<float> monL, monR;
    std::vector<float> cueL, cueR;       // presenter monitor: after the AGC only, a few ms behind the input
    std::vector<float> mic[4], micMix;   // the microphone chain's outputs (mono); filled separately, not by Processor
    void clear() { streamL.clear(); streamR.clear(); dabL.clear(); dabR.clear(); mpx.clear(); monL.clear(); monR.clear(); cueL.clear(); cueR.clear(); }
};

// Running totals since start (used by the offline tool).
struct Meters {
    double agcGainDb = 0;
    std::array<double, kBands> compMaxDb{{0, 0, 0, 0, 0}};
    std::array<double, kBands> limitMaxDb{{0, 0, 0, 0, 0}};
    double clipFraction = 0;         // share of samples the final clipper touched
    double compositeClipFraction = 0;
    double loudness[kChains] = {-70, -70, -70};   // gated programme loudness, LUFS (FM = the monitor output)
    double truePeakDb[kChains] = {-120, -120, -120};   // highest true peak so far, dBTP (DAB and streaming)
    double trimDb[kChains] = {0, 0, 0};           // loudness trim now (DAB and streaming)
    double mpxPowerDbr = -99;        // BS.412 power over the last 60 s
    double mpxPowerMaxDbr = -99;     // highest 60 s figure so far
    double mpxPowerReductionDb = 0;
    std::array<double, kBands> mbAvgDb{{0, 0, 0, 0, 0}};   // multiband AGC: average gain of each band (FM chain)
    double speechShare = 0;          // share of the time the detector said speech (on-air programme)
    double fmAudiblePct = 0;         // FM clipper: share of judged frames whose distortion was audible
    double fmAdaptDb = 0;            // clipper drive offset now (adaptive drive)
    double fmAdaptMinDb = 0, fmAdaptMaxDb = 0;   // its range so far
    double expanderMaxDb = 0;        // most the expander took off (FM chain's input)
    double hfLimitMaxDb = 0;         // most the HF limiter took off at 10 kHz
    double bassClipFraction = 0;     // share of samples the bass clipper touched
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
    float mbGainDb[kChains][kBands] = {};
    float loudM[kChains] = {-70, -70, -70};      // momentary loudness, LUFS (FM = monitor output)
    float loudS[kChains] = {-70, -70, -70};      // short-term
    float truePeak[kChains] = {};                // linear; DAB and streaming outputs
    float trimDb[kChains] = {};                  // loudness trim (DAB and streaming)
    float mpxPowerDbr = -99;                     // BS.412, last 60 s
    float mpxPowerRedDb = 0;
    float speechProb[kChains] = {};
    bool  speech[kChains] = {};
    float fmAudibleShare = 0;                    // FM clipper, audible frames over the last few seconds, %
    float fmAdaptDb = 0;                         // adaptive clipper drive offset, dB
    float expanderDb[kChains] = {};              // expander: most taken off in this block, dB
    float declipPct = 0;                         // declipper: samples put back in this block, % (FM chain's input)
    float hfLimitDb = 0;                         // HF limiter: most taken off at 10 kHz in this block, dB
    float bassClipFraction = 0;                  // bass clipper: share of samples clipped in this block
    float corr[kChains] = {};                    // left/right correlation of each output, -1 to +1
    float sideDb[kChains] = {-99, -99, -99};     // stereo difference against the sum, dB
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
    // Leave whole outputs out (the offline tuner uses this to save time).  An
    // output that is off still delivers samples, all zero.
    void setActive(bool fm, bool dab, bool stream) { active_[kChainFm] = fm; active_[kChainDab] = dab; active_[kChainStream] = stream; }
    void tone(Output& out);              // overwrite the outputs with the test tone that is set
    void resetLoudness();                // start the programme-loudness figures again
    SpeechDetector& speechDetector(int chain) { return sp_[chain]; }
    Meters meters() const;
    const BlockMeters& blockMeters() const { return bm_; }
    RdsEncoder& rds() { return rds_; }

private:
    void apply(const Params& p, bool first);

    Params p_;
    Biquad hpf_[kChains][2];             // one front end per chain: each can have its own input
    PhaseRotator rot_[kChains][2];
    Declipper dc_[kChains][2];
    bool dcStale_[kChains] = {};             // not run since its chain last shared another's input
    Expander exp_[kChains];
    SpeechDetector sp_[kChains];
    Agc agc_[kChains];
    struct ChainState {
        Crossover5 xo[2];
        MultibandAgc mb;
        DynStage comp[kBands], limit[kBands];
        double mix[kBands];
        Eq4 eq[2];
        StereoTool stereo;
        BassEnhancer bassEnh;
        CodecFilter codec;
        double cLR = 0, cLL = 0, cRR = 0;    // running products for the correlation meter
    };
    LongDelay dly_[kChains][2], dlyMpx_;
    double tonePh_ = 0, tonePhM_ = 0;
    void corr(int k, double l, double r) { ChainState& c = ch_[k]; c.cLR += 2e-4 * (l * r - c.cLR); c.cLL += 2e-4 * (l * l - c.cLL); c.cRR += 2e-4 * (r * r - c.cRR); }
    double cueGain_ = 2;
    ChainState ch_[kChains];
    double streamDrive_ = 1, dabDrive_ = 1, fmDrive_ = 1;
    LookaheadLimiter streamLim_, dabLim_;
    bool active_[kChains] = {true, true, true};
    // index 0 = DAB, 1 = streaming
    TruePeak tpIn_[2][2], tpOut_[2][2];
    Delay tpDelay_[2][2];
    LoudnessMeter loud_[kChains];        // FM monitor, DAB, streaming
    LoudnessTrim trim_[2];
    MpxPower mpxPow_;
    MpxPowerControl mpxCtl_;
    long long speechHops_ = 0, totalHops_ = 0;
    double mbSum_[kBands] = {};
    Resampler up_[2];
    PreEmphasis pre_[2], de_[2];
    FinalClipper clip_[2];
    BassClipper bassClip_[2];
    double bassLevel_ = 1;
    long long bassClipped_ = 0, bassTotal_ = 0;
    HfLimiter hfLim_;
    Delay clipRef_[2];                   // clipper input delayed by the clipper: the clean reference
    int clipRefDelay_ = -1;
    ClipWatch watch_;
    ClipAdapt adapt_;
    double adaptLin_ = 1, adaptTarget_ = 1;
    long long watchJudged_ = 0, watchAudible_ = 0;
    float watchPeak_ = 0;                // clipper input peak in the frame being judged
    MpxEncoder enc_;
    RdsEncoder rds_;
    Meters m_;
    BlockMeters bm_;
    std::vector<float> upL_, upR_;
};

} // namespace airproc
