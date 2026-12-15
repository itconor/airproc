#include "airproc/finite.h"
#include "airproc/mic.h"
#include <cstdio>
#include <cstdlib>
#include <sstream>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>
#define AIRPROC_MIC_X86 1
#endif

namespace airproc {

// ---------------------------------------------------------------------------
// One microphone
// ---------------------------------------------------------------------------
void MicProcessor::update(const MicParams& p) {
    p_ = p;
    gain_ = dbToLin(p.gainDb) * (p.invert ? -1.0 : 1.0);
    outGain_ = dbToLin(p.outGainDb);
    hpf_[0].setHighpass(fs_, p.hpfHz, 0.5411961);          // the two together: fourth-order Butterworth
    hpf_[1].setHighpass(fs_, p.hpfHz, 1.3065630);
    for (Biquad& b : dsHp_) b.setHighpass(fs_, 3500, 0.7071);
    gx_.setup(fs_, p.gateXover[0], p.gateXover[1]);
    gAtt_ = 1 - std::exp(-1000.0 / (fs_ * std::max(0.05, p.gateAttackMs)));
    gRel_ = 1 - std::exp(-1000.0 / (fs_ * std::max(1.0, p.gateReleaseMs) / 3));     // "release" is the time to be nearly shut
    gRelEnv_ = std::exp(-1000.0 / (fs_ * 5.0));
    for (int i = 0; i < kMicEq; ++i) {
        setEqBiquad(eq1_[i], fs_, int(p.eq1[i].type + 0.5), p.eq1[i].freqHz, p.eq1On ? p.eq1[i].gainDb : 0, p.eq1[i].q);
        setEqBiquad(eq2_[i], fs_, int(p.eq2[i].type + 0.5), p.eq2[i].freqHz, p.eq2On ? p.eq2[i].gainDb : 0, p.eq2[i].q);
    }
    lev_.setup(fs_, p.lev);
    dx_.setup(fs_, p.dynXover[0], p.dynXover[1]);
    for (int b = 0; b < kMicBands; ++b) dyn_[b].setup(fs_, p.dyn[b]);
    double ceil = p.limOn ? p.limCeilingDb : 60.0;
    if (limRel_ != p.limReleaseMs) { lim_.setup(fs_, ceil, 1000.0 * limLook_ / fs_, p.limReleaseMs); limRel_ = p.limReleaseMs; }
    else lim_.setCeiling(ceil);
    if (first_) {
        first_ = false;
        for (auto& g : gBuf_) g.assign(size_t(gateLook_), 0.0);
        dry_.assign(size_t(latency()), 0.0f);
        onGain_ = p.on ? 1 : 0;
    }
}

void MicProcessor::setLive(bool live) {
    if (live == live_) return;
    live_ = live;
    gateLook_ = live ? 0 : kGateLook;
    limLook_ = live ? 2 : kLimLook;                 // the limiter's shortest: one sample
    for (auto& g : gBuf_) g.assign(size_t(gateLook_), 0.0);
    gPos_ = 0;
    dry_.assign(size_t(latency()), 0.0f);
    dryPos_ = 0;
    lim_.setup(fs_, p_.limOn ? p_.limCeilingDb : 60.0, 1000.0 * limLook_ / fs_, p_.limReleaseMs);
}

void MicProcessor::process(float* x, size_t n, MicMeters& m) {
    m = MicMeters();
    const double cFast = 1 - std::exp(-1.0 / (fs_ * 0.005)), cPow = 1 - std::exp(-1.0 / (fs_ * 0.03));
    const double dsAtt = 1 - std::exp(-32.0 / (fs_ * 0.002)), dsRel = 1 - std::exp(-32.0 / (fs_ * 0.06));
    const int holdN = int(fs_ * p_.gateHoldMs / 1000.0);
    const double holdLin = dbToLin(p_.dynHoldDb);
    double thr[kMicBands], thrLo[kMicBands];
    bool anyMaster = false;
    int mode[kMicBands];
    for (int b = 0; b < kMicBands; ++b) {
        thr[b] = dbToLin(p_.gateThreshDb[b]); thrLo[b] = thr[b] * 0.708;       // shuts 3 dB lower than it opens
        mode[b] = p_.gateOn ? int(p_.gateMode[b] + 0.5) : 0;
        if (mode[b] == 2) anyMaster = true;
    }
    const double onTarget = p_.on ? 1.0 : 0.0, cOn = 1 - std::exp(-1.0 / (fs_ * 0.005));
    float inPk = 0, outPk = 0;
    double grG[kMicBands] = {0, 0, 0}, grC[kMicBands] = {0, 0, 0}, grD = 0, grL = 0;

    for (size_t i = 0; i < n; ++i) {
        float raw = x[i];
        inPk = std::max(inPk, std::fabs(raw));
        float dry = dry_[size_t(dryPos_)];
        dry_[size_t(dryPos_)] = raw;
        dryPos_ = dryPos_ + 1 == latency() ? 0 : dryPos_ + 1;

        double v = raw * gain_;
        if (p_.hpfOn) v = hpf_[1].process(hpf_[0].process(v));

        // De-esser.  An "s" is where the top of the voice is nearly all of it.
        // How often that top crosses zero says where it sits; the cut follows.
        double h = dsHp_[1].process(dsHp_[0].process(v));
        dsHi_ += cFast * (h * h - dsHi_);
        dsAll_ += cFast * (v * v - dsAll_);
        if ((h >= 0) != (dsPrev_ >= 0)) ++dsCross_;
        dsPrev_ = h;
        ++dsCount_;
        if (++dsTick_ == 32) {
            dsTick_ = 0;
            double want = 0;
            if (p_.deessOn && dsHi_ > 1e-7) {
                double ratio = 10 * std::log10((dsHi_ + 1e-12) / (dsAll_ + 1e-12));
                want = std::clamp((ratio - p_.deessSensDb) * 2.0, 0.0, p_.deessMaxDb);
            }
            dsGr_ += (want > dsGr_ ? dsAtt : dsRel) * (want - dsGr_);
            if (dsCount_ >= 192) {
                double hz = dsCross_ * fs_ / (2.0 * dsCount_);
                if (want > 0.5) dsHz_ += 0.5 * (std::clamp(hz, 3500.0, 12000.0) - dsHz_);
                dsCross_ = dsCount_ = 0;
            }
            setEqBiquad(dsBell_, fs_, 0, dsHz_, dsGr_ < 0.02 ? 0.0 : -dsGr_, p_.deessQ);
        }
        v = dsBell_.process(v);
        grD = std::max(grD, dsGr_);

        // Gate, three bands.  Each band listens to itself; "master" bands open
        // each other and the "slave" bands, "alone" bands only themselves.
        double band[kMicBands];
        if (p_.gateOn) gx_.process(v, band);
        else { band[0] = v; band[1] = band[2] = 0; }
        bool masterOpen = false;
        for (int b = 0; b < kMicBands; ++b) {
            gEnv_[b] = std::max(std::fabs(band[b]), gEnv_[b] * gRelEnv_);
            if (gEnv_[b] > thr[b]) gOpen_[b] = true;
            else if (gEnv_[b] < thrLo[b]) gOpen_[b] = false;
            if (mode[b] == 2 && gOpen_[b]) masterOpen = true;
        }
        double sum = 0;
        for (int b = 0; b < kMicBands; ++b) {
            bool want = mode[b] == 0 ? true : mode[b] == 1 ? gOpen_[b] : anyMaster ? masterOpen : true;
            if (want) gHold_[b] = holdN;
            else if (gHold_[b] > 0) { --gHold_[b]; want = true; }
            double target = want ? 0.0 : -p_.gateRangeDb;
            gDb_[b] += (target > gDb_[b] ? gAtt_ : gRel_) * (target - gDb_[b]);
            double d = band[b];
            if (gateLook_) { d = gBuf_[b][size_t(gPos_)]; gBuf_[b][size_t(gPos_)] = band[b]; }
            sum += gDb_[b] > -0.005 ? d : d * std::exp(gDb_[b] * 0.11512925464970229);
            grG[b] = std::max(grG[b], -gDb_[b]);
        }
        gPos_ = gPos_ + 1 >= gateLook_ ? 0 : gPos_ + 1;
        v = sum;

        for (Biquad& q : eq1_) v = q.process(v);

        { double l = v, r = v; lev_.process(l, r); v = l; }

        if (p_.dynOn) {
            // In a pause the gain stays where the voice left it, so the room is not pulled up between words.
            double a = std::fabs(v);
            dynEnv_ = a > dynEnv_ ? a : dynEnv_ * 0.99713;              // falls 6 dB in 5 ms, so the hold is on before the gain has moved far
            bool pause = p_.dynHoldDb > -79.5 && dynEnv_ < holdLin;
            dx_.process(v, band);
            v = 0;
            for (int b = 0; b < kMicBands; ++b) {
                double l = band[b], r = band[b];
                if (pause) dyn_[b].held(l, r); else dyn_[b].process(l, r);
                v += l;
                grC[b] = std::max(grC[b], dyn_[b].reductionDb());
            }
        }

        for (Biquad& q : eq2_) v = q.process(v);
        pow_ += cPow * (v * v - pow_);

        float l = float(v), r = l;
        lim_.process(l, r);
        grL = std::max(grL, -linToDb(lim_.gain()));

        double out = p_.bypass ? double(dry) : double(l) * outGain_;
        onGain_ += cOn * (onTarget - onGain_);
        out *= onGain_;
        x[i] = float(out);
        outPk = std::max(outPk, std::fabs(x[i]));
    }
    if (pow_ < 1e-20) pow_ = 0;
    m.inPeak = inPk; m.outPeak = outPk;
    for (int b = 0; b < kMicBands; ++b) { m.gateGr[b] = float(grG[b]); m.compGr[b] = float(grC[b]); }
    m.deessGr = float(grD); m.deessHz = float(dsHz_);
    m.levGainDb = float(lev_.gainDb());
    m.limGr = float(grL);
}

// ---------------------------------------------------------------------------
// Four of them
// ---------------------------------------------------------------------------
void MicBank::update(const MicBankParams& p) {
    p_ = p;
    for (int i = 0; i < kMics; ++i) { mic_[i].update(p.mic[i]); mic_[i].setLive(p.live); }
    if (!mixReady_ || live_ != p.live) { live_ = p.live; mixLim_.setup(48000, p.mixCeilingDb, live_ ? 2000.0 / 48000 : 1.5, 120); mixReady_ = true; }
    else mixLim_.setCeiling(p.mixCeilingDb);
}

void MicBank::process(const float* const* in, size_t n, std::vector<float>* out, std::vector<float>& mix) {
#ifdef AIRPROC_MIC_X86
    // As in Processor::process: filters and envelopes fade through denormal
    // numbers, which x86 processors handle many times slower.
    const unsigned int mxcsr = _mm_getcsr();
    _mm_setcsr(mxcsr | 0x8040);
    struct Restore { unsigned int v; ~Restore() { _mm_setcsr(v); } } restore{mxcsr};
#endif
    const double fs = 48000.0;
    for (int i = 0; i < kMics; ++i) {
        out[i].assign(n, 0.0f);
        if (in[i]) std::copy(in[i], in[i] + n, out[i].begin());
        mic_[i].process(out[i].data(), n, m_.mic[i]);
    }
    mix.assign(n, 0.0f);
    if (!n) return;

    // Priority: a lead voice above the threshold turns the others down.
    bool leadNow = false;
    for (int i = 0; i < kMics; ++i)
        if (p_.mic[i].lead && p_.mic[i].on && 10 * std::log10(mic_[i].power() + 1e-12) > p_.prioThreshDb) leadNow = true;
    if (leadNow) leadHold_ = int(fs * p_.prioHoldMs / 1000.0);
    else if (leadHold_ > 0) leadHold_ -= int(n);
    bool ducking = leadNow || leadHold_ > 0;
    const double cAtt = 1 - std::exp(-double(n) * 1000.0 / (fs * std::max(1.0, p_.prioAttackMs)));
    const double cRel = 1 - std::exp(-double(n) * 1000.0 / (fs * std::max(1.0, p_.prioReleaseMs)));
    const double cShare = 1 - std::exp(-double(n) / (fs * 0.03));

    double pw[kMics], total = 0;
    int inMix = 0;
    for (int i = 0; i < kMics; ++i) {
        double was = dbToLin(-duck_[i]);
        double want = ducking && !p_.mic[i].lead ? p_.mic[i].duckDb : 0.0;
        duck_[i] += (want > duck_[i] ? cAtt : cRel) * (want - duck_[i]);
        if (duck_[i] < 0.01 && want == 0) duck_[i] = 0;
        double now = dbToLin(-duck_[i]), step = (now - was) / double(n), g = was;
        float pk = 0;
        for (size_t k = 0; k < n; ++k) { g += step; out[i][k] = float(out[i][k] * g); pk = std::max(pk, std::fabs(out[i][k])); }
        m_.mic[i].outPeak = pk;
        m_.mic[i].duckDb = float(duck_[i]);
        bool mixed = p_.mic[i].inMix && p_.mic[i].on;
        pw[i] = mixed ? mic_[i].power() * now * now : 0;
        total += pw[i];
        if (mixed) ++inMix;
    }
    // Mix.  With sharing on, each microphone gets the share of the gain that
    // its share of the sound earns, so the total stays that of one open microphone.
    for (int i = 0; i < kMics; ++i) {
        bool mixed = p_.mic[i].inMix && p_.mic[i].on;
        double share = !mixed ? 0 : !p_.autoMix ? 1 : total > 1e-9 ? pw[i] / total : 1.0 / std::max(1, inMix);
        share_[i] += cShare * (share - share_[i]);
        double now = mixed ? dbToLin(p_.mic[i].mixLevelDb) * (p_.autoMix ? share_[i] : 1.0) : 0.0;
        double step = (now - mixGain_[i]) / double(n), g = mixGain_[i];
        for (size_t k = 0; k < n; ++k) { g += step; mix[k] += float(out[i][k] * g); }
        mixGain_[i] = now;
    }
    float pk = 0;
    double gr = 0;
    for (size_t k = 0; k < n; ++k) {
        float l = mix[k], r = l;
        mixLim_.process(l, r);
        mix[k] = l;
        pk = std::max(pk, std::fabs(l));
        gr = std::max(gr, -linToDb(mixLim_.gain()));
    }
    m_.mixPeak = pk;
    m_.mixLimGr = float(gr);
}

// ---------------------------------------------------------------------------
// Settings by name
// ---------------------------------------------------------------------------
static std::vector<MicDef> buildDefs() {
    std::vector<MicDef> d;
    bool sound = true;
    auto num = [&](std::string key, std::string label, std::string group, std::string unit, double mn, double mx, double step,
                   std::function<double&(MicParams&)> ref, std::vector<std::string> choices = {}) {
        d.push_back({key, label, group, unit, mn, mx, step, false, sound, choices,
                     [ref](const MicParams& p) { return ref(const_cast<MicParams&>(p)); },
                     [ref](MicParams& p, double v) { ref(p) = v; }});
    };
    auto flag = [&](std::string key, std::string label, std::string group, std::function<bool&(MicParams&)> ref) {
        d.push_back({key, label, group, "", 0, 1, 1, true, sound, {},
                     [ref](const MicParams& p) { return ref(const_cast<MicParams&>(p)) ? 1.0 : 0.0; },
                     [ref](MicParams& p, double v) { ref(p) = v >= 0.5; }});
    };
    typedef MicParams& P;

    num("gain", "Input gain", "Input", "dB", -24, 36, 0.5, [](P p) -> double& { return p.gainDb; });
    flag("invert", "Reverse polarity", "Input", [](P p) -> bool& { return p.invert; });
    flag("hpf.on", "High-pass filter", "Input", [](P p) -> bool& { return p.hpfOn; });
    num("hpf.freq", "High-pass", "Input", "Hz", 20, 300, 5, [](P p) -> double& { return p.hpfHz; });

    flag("deess.on", "De-esser on", "De-esser", [](P p) -> bool& { return p.deessOn; });
    num("deess.max", "Most it takes off", "De-esser", "dB", 0, 20, 0.5, [](P p) -> double& { return p.deessMaxDb; });
    num("deess.q", "Width (Q)", "De-esser", "", 0.5, 6, 0.1, [](P p) -> double& { return p.deessQ; });
    num("deess.sens", "Sensitivity", "De-esser", "dB", -24, 0, 0.5, [](P p) -> double& { return p.deessSensDb; });

    flag("gate.on", "Gate on", "Gate", [](P p) -> bool& { return p.gateOn; });
    num("gate.range", "Range", "Gate", "dB", 0, 80, 1, [](P p) -> double& { return p.gateRangeDb; });
    num("gate.attack", "Attack", "Gate", "ms", 0.1, 20, 0.1, [](P p) -> double& { return p.gateAttackMs; });
    num("gate.hold", "Hold", "Gate", "ms", 0, 2000, 10, [](P p) -> double& { return p.gateHoldMs; });
    num("gate.release", "Release", "Gate", "ms", 20, 3000, 10, [](P p) -> double& { return p.gateReleaseMs; });
    num("gate.xover.1", "Low / mid split", "Gate", "Hz", 60, 800, 10, [](P p) -> double& { return p.gateXover[0]; });
    num("gate.xover.2", "Mid / high split", "Gate", "Hz", 1000, 10000, 50, [](P p) -> double& { return p.gateXover[1]; });
    static const char* bn[kMicBands] = {"Low", "Mid", "High"};
    for (int b = 0; b < kMicBands; ++b) {
        size_t i = size_t(b);
        std::string k = "gate.band." + std::to_string(b + 1) + ".";
        num(k + "mode", std::string(bn[b]) + " band", "Gate", "", 0, 3, 1, [i](P p) -> double& { return p.gateMode[i]; }, {"Off", "Alone", "Master", "Slave"});
        num(k + "threshold", std::string(bn[b]) + " threshold", "Gate", "dB", -80, -10, 1, [i](P p) -> double& { return p.gateThreshDb[i]; });
    }

    auto eq = [&](const char* key, const char* group, bool MicParams::*on, MicEqBand* (*bands)(MicParams&)) {
        flag(std::string(key) + ".on", std::string(group) + " on", group, [on](P p) -> bool& { return p.*on; });
        for (int b = 0; b < kMicEq; ++b) {
            size_t i = size_t(b);
            std::string k = std::string(key) + "." + std::to_string(b + 1) + ".", n = "Band " + std::to_string(b + 1) + " ";
            num(k + "type", n + "shape", group, "", 0, 2, 1, [bands, i](P p) -> double& { return bands(p)[i].type; }, {"Bell", "Low shelf", "High shelf"});
            num(k + "freq", n + "frequency", group, "Hz", 20, 20000, 1, [bands, i](P p) -> double& { return bands(p)[i].freqHz; });
            num(k + "gain", n + "gain", group, "dB", -18, 18, 0.5, [bands, i](P p) -> double& { return bands(p)[i].gainDb; });
            num(k + "q", n + "Q", group, "", 0.3, 10, 0.1, [bands, i](P p) -> double& { return bands(p)[i].q; });
        }
    };
    eq("eq1", "EQ 1", &MicParams::eq1On, [](MicParams& p) -> MicEqBand* { return p.eq1; });

    flag("lev.on", "Leveller on", "Leveller", [](P p) -> bool& { return p.lev.enabled; });
    num("lev.target", "Target level", "Leveller", "dB", -36, -10, 0.5, [](P p) -> double& { return p.lev.targetDb; });
    num("lev.gate", "Hold below", "Leveller", "dB", -70, -25, 1, [](P p) -> double& { return p.lev.gateDb; });
    num("lev.maxGain", "Maximum gain", "Leveller", "dB", 0, 24, 0.5, [](P p) -> double& { return p.lev.maxGainDb; });
    num("lev.maxCut", "Maximum cut", "Leveller", "dB", -24, 0, 0.5, [](P p) -> double& { return p.lev.minGainDb; });
    num("lev.rise", "Rise time", "Leveller", "s", 0.2, 20, 0.1, [](P p) -> double& { return p.lev.riseSec; });
    num("lev.fall", "Fall time", "Leveller", "s", 0.1, 10, 0.1, [](P p) -> double& { return p.lev.fallSec; });

    flag("dyn.on", "Compressor on", "Compressor", [](P p) -> bool& { return p.dynOn; });
    num("dyn.hold", "Hold the gain below", "Compressor", "dB", -80, -20, 1, [](P p) -> double& { return p.dynHoldDb; });
    num("dyn.xover.1", "Low / mid split", "Compressor", "Hz", 60, 800, 10, [](P p) -> double& { return p.dynXover[0]; });
    num("dyn.xover.2", "Mid / high split", "Compressor", "Hz", 1000, 10000, 50, [](P p) -> double& { return p.dynXover[1]; });
    for (int b = 0; b < kMicBands; ++b) {
        size_t i = size_t(b);
        std::string k = "dyn.band." + std::to_string(b + 1) + ".", n = std::string(bn[b]) + " ";
        num(k + "threshold", n + "threshold", "Compressor", "dB", -60, 0, 0.5, [i](P p) -> double& { return p.dyn[i].thresholdDb; });
        num(k + "ratio", n + "ratio", "Compressor", ":1", 1, 20, 0.1, [i](P p) -> double& { return p.dyn[i].ratio; });
        num(k + "attack", n + "attack", "Compressor", "ms", 0.5, 200, 0.5, [i](P p) -> double& { return p.dyn[i].attackMs; });
        num(k + "release", n + "release", "Compressor", "ms", 20, 2000, 10, [i](P p) -> double& { return p.dyn[i].releaseMs; });
        num(k + "gain", n + "gain", "Compressor", "dB", -12, 18, 0.5, [i](P p) -> double& { return p.dyn[i].makeupDb; });
    }

    eq("eq2", "EQ 2", &MicParams::eq2On, [](MicParams& p) -> MicEqBand* { return p.eq2; });

    flag("lim.on", "Limiter on", "Limiter", [](P p) -> bool& { return p.limOn; });
    num("lim.ceiling", "Ceiling", "Limiter", "dBFS", -24, 0, 0.1, [](P p) -> double& { return p.limCeilingDb; });
    num("lim.release", "Release", "Limiter", "ms", 20, 500, 10, [](P p) -> double& { return p.limReleaseMs; });
    num("out.gain", "Output gain", "Limiter", "dB", -24, 12, 0.5, [](P p) -> double& { return p.outGainDb; });

    sound = false;
    flag("on", "Microphone on", "Desk", [](P p) -> bool& { return p.on; });
    flag("bypass", "Bypass processing", "Desk", [](P p) -> bool& { return p.bypass; });
    flag("lead", "Lead voice", "Desk", [](P p) -> bool& { return p.lead; });
    num("duck", "Turn down under a lead voice", "Desk", "dB", 0, 40, 0.5, [](P p) -> double& { return p.duckDb; });
    flag("mix.on", "In the mix", "Desk", [](P p) -> bool& { return p.inMix; });
    num("mix.level", "Level in the mix", "Desk", "dB", -40, 12, 0.5, [](P p) -> double& { return p.mixLevelDb; });
    return d;
}

const std::vector<MicDef>& micDefs() {
    static const std::vector<MicDef> d = buildDefs();
    return d;
}

const std::vector<MicSharedDef>& micSharedDefs() {
    typedef MicBankParams& B;
    static const std::vector<MicSharedDef> d = {
        {"mics.prio.threshold", "Lead voice counts above", "dB", -70, -10, 1, false, [](const MicBankParams& p) { return p.prioThreshDb; }, [](B p, double v) { p.prioThreshDb = v; }},
        {"mics.prio.attack", "Turn-down time", "ms", 1, 200, 1, false, [](const MicBankParams& p) { return p.prioAttackMs; }, [](B p, double v) { p.prioAttackMs = v; }},
        {"mics.prio.hold", "Hold after the lead stops", "ms", 0, 3000, 10, false, [](const MicBankParams& p) { return p.prioHoldMs; }, [](B p, double v) { p.prioHoldMs = v; }},
        {"mics.prio.release", "Come-back time", "ms", 20, 3000, 10, false, [](const MicBankParams& p) { return p.prioReleaseMs; }, [](B p, double v) { p.prioReleaseMs = v; }},
        {"mics.autoMix", "Share the mix between whoever is talking", "", 0, 1, 1, true, [](const MicBankParams& p) { return p.autoMix ? 1.0 : 0.0; }, [](B p, double v) { p.autoMix = v >= 0.5; }},
        {"mics.live", "Live: no look-ahead (3.5 ms less delay; the gate and limiter act as the sound arrives)", "", 0, 1, 1, true, [](const MicBankParams& p) { return p.live ? 1.0 : 0.0; }, [](B p, double v) { p.live = v >= 0.5; }},
        {"mics.mixCeiling", "Mix ceiling", "dBFS", -24, 0, 0.1, false, [](const MicBankParams& p) { return p.mixCeilingDb; }, [](B p, double v) { p.mixCeilingDb = v; }},
    };
    return d;
}

static bool parseNum(const std::string& value, double mn, double mx, double& v) {
    if (!parseFinite(value, v)) return false;                // not a number, or nan / inf: see finite.h
    v = std::clamp(v, mn, mx);
    return true;
}

static bool setOne(MicParams& p, const std::string& key, const std::string& value, bool soundOnly) {
    for (const MicDef& d : micDefs())
        if (d.key == key) {
            double v;
            if ((soundOnly && !d.inPreset) || !parseNum(value, d.min, d.max, v)) return false;
            d.set(p, v);
            return true;
        }
    return false;
}

bool setMicParam(MicBankParams& p, const std::string& key, const std::string& value) {
    if (key.size() > 5 && key.compare(0, 3, "mic") == 0 && key[4] == '.' && key[3] >= '1' && key[3] < '1' + kMics) {
        size_t i = size_t(key[3] - '1');
        std::string rest = key.substr(5);
        if (rest == "name") { p.name[i] = value.substr(0, 40); return true; }
        return setOne(p.mic[i], rest, value, false);
    }
    for (const MicSharedDef& d : micSharedDefs())
        if (d.key == key) {
            double v;
            if (!parseNum(value, d.min, d.max, v)) return false;
            d.set(p, v);
            return true;
        }
    return false;
}

template <class F>
static int eachLine(const std::string& text, F f) {
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (f(line.substr(0, eq), line.substr(eq + 1))) ++n;
    }
    return n;
}

int loadMicText(MicBankParams& p, const std::string& text) {
    return eachLine(text, [&](const std::string& k, const std::string& v) { return setMicParam(p, k, v); });
}

static std::string fmt(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.6g", v);
    return buf;
}

std::string dumpMics(const MicBankParams& p) {
    std::string s;
    for (int i = 0; i < kMics; ++i) {
        std::string pre = "mic" + std::to_string(i + 1) + ".";
        s += pre + "name=" + p.name[i] + "\n";
        for (const MicDef& d : micDefs()) s += pre + d.key + "=" + fmt(d.get(p.mic[i])) + "\n";
    }
    for (const MicSharedDef& d : micSharedDefs()) s += d.key + "=" + fmt(d.get(p)) + "\n";
    return s;
}

std::string dumpMicPreset(const MicParams& p) {
    std::string s;
    for (const MicDef& d : micDefs()) if (d.inPreset) s += d.key + "=" + fmt(d.get(p)) + "\n";
    return s;
}

int loadMicPreset(MicParams& p, const std::string& text) {
    static const MicParams fresh;
    for (const MicDef& d : micDefs()) if (d.inPreset) d.set(p, d.get(fresh));     // a setting the file does not mention goes to its default
    return eachLine(text, [&](const std::string& k, const std::string& v) { return setOne(p, k, v, true); });
}

const std::vector<std::pair<std::string, std::string>>& micFactoryPresets() {
    static const std::vector<std::pair<std::string, std::string>> f = {
        {"Natural", ""},
        {"Flat (filter and limiter only)",
         "deess.on=0\ngate.on=0\neq1.on=0\nlev.on=0\ndyn.on=0\neq2.on=0\n"},
        {"Warm and close",
         "hpf.freq=70\neq1.1.freq=110\neq1.1.gain=3\neq1.2.freq=350\neq1.2.gain=-2.5\neq1.2.q=1.2\neq1.3.freq=3500\neq1.3.gain=1.5\n"
         "dyn.band.1.threshold=-28\ndyn.band.1.ratio=3.5\ndyn.band.1.gain=2\ndyn.band.2.ratio=3\neq2.4.freq=9000\neq2.4.gain=1.5\n"},
        {"Bright and clear",
         "hpf.freq=100\neq1.2.freq=280\neq1.2.gain=-3\neq1.3.freq=4000\neq1.3.gain=3\neq1.3.q=0.8\neq1.4.freq=10000\neq1.4.gain=3\n"
         "deess.max=10\ndyn.band.3.threshold=-30\ndyn.band.3.gain=1.5\n"},
        {"Loud and dense",
         "hpf.freq=80\nlev.target=-20\nlev.maxGain=12\neq1.1.gain=2\neq1.2.freq=300\neq1.2.gain=-2\neq1.3.freq=3200\neq1.3.gain=2.5\n"
         "dyn.band.1.threshold=-32\ndyn.band.1.ratio=5\ndyn.band.1.gain=4\ndyn.band.2.threshold=-32\ndyn.band.2.ratio=5\ndyn.band.2.gain=4\n"
         "dyn.band.3.threshold=-36\ndyn.band.3.ratio=5\ndyn.band.3.gain=4\ndeess.max=12\ngate.range=24\nlim.ceiling=-2\n"},
        {"Phone or remote guest",
         "hpf.freq=150\ngate.range=12\ngate.band.1.threshold=-40\neq1.2.freq=400\neq1.2.gain=-3\neq1.3.freq=2500\neq1.3.gain=3\neq1.4.freq=6000\neq1.4.gain=2\n"
         "lev.maxGain=15\nlev.rise=2\ndyn.band.2.ratio=4\ndeess.max=5\n"},
        {"Deep and punchy",
         "hpf.on=1\nhpf.freq=32\ndeess.on=0\ndeess.max=6\ndeess.q=4\ngate.on=0\ngate.range=60\ngate.hold=1350\ngate.release=310\n"
         "gate.band.1.mode=3\ngate.band.2.mode=2\ngate.band.3.mode=2\ngate.band.1.threshold=-66.4\ngate.band.2.threshold=-52.8\n"
         "gate.band.3.threshold=-57.7\neq1.on=0\nlev.on=0\ndyn.on=1\ndyn.hold=-55\ndyn.xover.1=90\ndyn.xover.2=2110\n"
         "dyn.band.1.threshold=-23.7\ndyn.band.2.threshold=-32.2\ndyn.band.3.threshold=-29.4\ndyn.band.1.ratio=2.2\n"
         "dyn.band.2.ratio=2.2\ndyn.band.3.ratio=2.2\ndyn.band.1.attack=12\ndyn.band.2.attack=12\ndyn.band.3.attack=12\n"
         "dyn.band.1.release=100\ndyn.band.2.release=100\ndyn.band.3.release=100\ndyn.band.1.gain=15.5\ndyn.band.2.gain=13\n"
         "dyn.band.3.gain=13.5\neq2.on=1\neq2.1.type=0\neq2.1.freq=80\neq2.1.gain=0\neq2.1.q=0.6\neq2.2.type=0\neq2.2.freq=250\n"
         "eq2.2.gain=0\neq2.2.q=0.8\neq2.3.type=0\neq2.3.freq=2500\neq2.3.gain=0\neq2.3.q=0.8\neq2.4.type=0\neq2.4.freq=12000\n"
         "eq2.4.gain=2.8\neq2.4.q=0.6\nlim.on=1\nlim.ceiling=-6.2\nlim.release=40\n"},
        {"Presenter with a light gate",
         "hpf.on=1\nhpf.freq=80\ndeess.on=0\ndeess.max=6\ndeess.q=4\ngate.on=1\ngate.range=9\ngate.hold=150\ngate.release=400\n"
         "gate.band.1.mode=3\ngate.band.2.mode=2\ngate.band.3.mode=2\ngate.band.1.threshold=-66\ngate.band.2.threshold=-53\n"
         "gate.band.3.threshold=-61\neq1.on=0\nlev.on=0\ndyn.on=1\ndyn.hold=-80\ndyn.xover.1=90\ndyn.xover.2=2260\n"
         "dyn.band.1.threshold=-4.9\ndyn.band.2.threshold=-9.4\ndyn.band.3.threshold=-10.6\ndyn.band.1.ratio=1.9\n"
         "dyn.band.2.ratio=1.9\ndyn.band.3.ratio=1.9\ndyn.band.1.attack=30\ndyn.band.2.attack=30\ndyn.band.3.attack=30\n"
         "dyn.band.1.release=260\ndyn.band.2.release=260\ndyn.band.3.release=260\ndyn.band.1.gain=7\ndyn.band.2.gain=0.5\n"
         "dyn.band.3.gain=5\neq2.on=1\neq2.1.type=0\neq2.1.freq=80\neq2.1.gain=1.2\neq2.1.q=1.3\neq2.2.type=0\neq2.2.freq=310\n"
         "eq2.2.gain=-1.6\neq2.2.q=1\neq2.3.type=0\neq2.3.freq=1640\neq2.3.gain=1.2\neq2.3.q=1.1\neq2.4.type=0\neq2.4.freq=8920\n"
         "eq2.4.gain=2.8\neq2.4.q=1\nlim.on=1\nlim.ceiling=-8.2\nlim.release=80\n"},
    };
    return f;
}

} // namespace airproc
