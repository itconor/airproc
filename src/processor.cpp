#include "airproc/finite.h"
#include "airproc/processor.h"
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_IX86)
#include <immintrin.h>
#define AIRPROC_X86 1
#endif

namespace airproc {

Params::Params() {
    for (int c = 0; c < kChains; ++c) {
        ChainParams& k = chain[size_t(c)];
        //                   thr    ratio knee  att   rel  makeup
        k.comp[0]  = DynParams{-26,  3.0,  8,   40,  600,  10};
        k.comp[1]  = DynParams{-26,  3.0,  8,   30,  500,  10};
        k.comp[2]  = DynParams{-28,  3.0,  8,   20,  400,  10};
        k.comp[3]  = DynParams{-30,  3.0,  8,   15,  300,  10};
        k.comp[4]  = DynParams{-34,  3.0,  8,   10,  250,  10};
        k.limit[0] = DynParams{-9,  20.0,  2,  4.0,  150,  0};
        k.limit[1] = DynParams{-9,  20.0,  2,  2.0,  100,  0};
        k.limit[2] = DynParams{-10, 20.0,  2,  1.0,   80,  0};
        if (c == kChainFm) {
            // On FM the top two limiters sit lower because pre-emphasis lifts
            // those bands before the final clipper.
            k.limit[3] = DynParams{-13, 20.0,  2,  0.5,   60,  0};
            k.limit[4] = DynParams{-18, 20.0,  2,  0.3,   40,  0};
        } else {
            k.limit[3] = DynParams{-11, 20.0,  2,  0.5,   60,  0};
            k.limit[4] = DynParams{-12, 20.0,  2,  0.3,   40,  0};
        }
    }
}

Processor::Processor(const Params& p) : p_(p) { apply(p, true); }

void Processor::update(const Params& p) { apply(p, false); }

void Processor::apply(const Params& p, bool first) {
    const double fs = 48000.0;
    if (!first && p.declip.enabled && !p_.declip.enabled)
        for (auto& k : dc_) for (Declipper& d : k) d.reset();
    for (int c = 0; c < 2; ++c) {
        for (int k = 0; k < kChains; ++k) {
            hpf_[k][c].setHighpass(fs, p.hpfHz, 0.7071067811865476);
            rot_[k][c].setup(fs, p.rotator);
            ch_[k].xo[c].setup(fs, p.chain[size_t(k)].crossover);
            ch_[k].eq[c].setup(fs, p.chain[size_t(k)].eq);
        }
        pre_[c].setup(kMpxRate, p.preEmphasisUs);
        bassClip_[c].setup(fs, p.bassClip);
        de_[c].setup(kMpxRate, p.preEmphasisUs);
        if (first) {
            // interpolate x4 and band-limit to 15 kHz in one filter
            up_[c].init(4, 1, audioLowpassTaps(4.0));
            ClipParams cp = p.clip; cp.tauUs = p.preEmphasisUs > 0 ? p.preEmphasisUs : 50.0;
            clip_[c].setup(cp);
        } else {
            ClipParams cp = p.clip; cp.tauUs = p.preEmphasisUs > 0 ? p.preEmphasisUs : 50.0;
            clip_[c].update(cp);
        }
    }
    for (int k = 0; k < kChains; ++k) { agc_[k].setup(fs, p.agc); exp_[k].setup(fs, p.expander); }
    for (int k = 0; k < kChains; ++k) {
        ch_[k].stereo.setup(fs, p.chain[size_t(k)].stereo);
        ch_[k].bassEnh.setup(fs, p.chain[size_t(k)].bassEnh);
        ch_[k].codec.setup(fs, p.chain[size_t(k)].codec);
        size_t d = size_t(std::max(0.0, std::min(10000.0, p.station.delayMs[k])) * 48.0 + 0.5);
        dly_[k][0].set(d); dly_[k][1].set(d);
        if (k == kChainFm) dlyMpx_.set(d * 4);
    }
    cueGain_ = dbToLin(p.station.cueGainDb);
    hfLim_.setup(kMpxRate, p.preEmphasisUs, p.clip.threshold, p.hfLimit);
    bassLevel_ = p.clip.threshold * dbToLin(p.bassClip.levelDb);
    MbAgcParams mb = p.mbagc;                // band targets are kept relative to the AGC target
    for (double& t : mb.targetDb) t += p.agc.targetDb;
    for (int k = 0; k < kChains; ++k) ch_[k].mb.setup(fs, mb);
    trim_[0].setup(p.dabLoud); trim_[1].setup(p.streamLoud);
    mpxCtl_.setup(p.mpxPower);
    if (first) for (auto& o : tpDelay_) for (Delay& d : o) d.set(TruePeak::kDelay);
    for (int k = 0; k < kChains; ++k)
        for (int b = 0; b < kBands; ++b) {
            const ChainParams& cp = p.chain[size_t(k)];
            ch_[k].comp[b].setup(fs, cp.comp[size_t(b)]);
            ch_[k].limit[b].setup(fs, cp.limit[size_t(b)]);
            ch_[k].mix[b] = dbToLin(cp.bandMixDb[size_t(b)]);
        }
    dabDrive_ = dbToLin(p.dabDriveDb);
    streamDrive_ = dbToLin(p.streamDriveDb);
    fmDrive_ = dbToLin(p.fmDriveDb);
    if (clip_[0].delay() != clipRefDelay_) {
        clipRefDelay_ = clip_[0].delay();
        for (Delay& d : clipRef_) d.set(clipRefDelay_);
    }
    adapt_.setup(p.clipAdapt, 48000.0 / double(ClipWatch::kHop));
    adaptTarget_ = dbToLin(adapt_.offsetDb());
    if (first) adaptLin_ = adaptTarget_;
    if (first) { streamLim_.setup(fs, p.streamCeilingDb); dabLim_.setup(fs, p.dabCeilingDb); enc_.setup(p.mpx); }
    else       { streamLim_.setCeiling(p.streamCeilingDb); dabLim_.setCeiling(p.dabCeilingDb); enc_.update(p.mpx); }
    rds_.setPi(p.rdsPi);
    rds_.setPty(p.rdsPty);
    if (first || p.rdsPs != p_.rdsPs) rds_.setPs(p.rdsPs);
    if (first || p.rdsRt != p_.rdsRt) rds_.setRt(p.rdsRt);
    rds_.setTp(p.station.rdsTp); rds_.setTa(p.station.rdsTa); rds_.setMusic(p.station.rdsMusic);
    rds_.setRtPlus(p.station.rdsRtPlus);
    rds_.setAf(p.station.rdsAf);
    p_ = p;
}

void Processor::process(const float* inL, const float* inR, size_t n, Output& out) {
    const float* l[kChains] = {inL, inL, inL};
    const float* r[kChains] = {inR, inR, inR};
    process(l, r, n, out);
}

void Processor::process(const float* const* inLs, const float* const* inRs, size_t n, Output& out) {
    // lead[k] = the first chain that has the same input as chain k; only that one's front end runs.
    int lead[kChains];
    for (int k = 0; k < kChains; ++k) {
        lead[k] = k;
        for (int j = 0; j < k; ++j) if (inLs[j] == inLs[k] && inRs[j] == inRs[k]) { lead[k] = j; break; }
    }
    const float *inL = inLs[kChainFm], *inR = inRs[kChainFm];
#ifdef AIRPROC_X86
    // Envelope followers and filters decay towards zero through denormal
    // numbers, which x86 processors handle many times slower.  Treat them as
    // zero on this thread while processing.
    const unsigned int mxcsr = _mm_getcsr();
    _mm_setcsr(mxcsr | 0x8040);                 // flush-to-zero + denormals-are-zero
    struct Restore { unsigned int v; ~Restore() { _mm_setcsr(v); } } restore{mxcsr};
#endif
    bm_ = BlockMeters{};
    long long c0 = clip_[0].clippedCount() + clip_[1].clippedCount(), t0 = clip_[0].totalCount() + clip_[1].totalCount();
    long long cc0 = enc_.clippedCount(), ct0 = enc_.totalCount();
    const long long bc0 = bassClipped_, bt0 = bassTotal_;
    auto pk = [](float& m, float v) { v = std::fabs(v); if (v > m) m = v; };
    const bool tp = p_.truePeak;
    // One output through its limiter: o = 0 DAB, 1 streaming.
    auto finish = [&](int o, int chain, LookaheadLimiter& lim, float& a, float& b, float& peak) {
        if (tp) {
            float t = std::max(tpIn_[o][0].process(a), tpIn_[o][1].process(b));
            a = tpDelay_[o][0].process(a); b = tpDelay_[o][1].process(b);
            lim.process(a, b, std::max(t, std::max(std::fabs(a), std::fabs(b))));
        } else {
            lim.process(a, b);
        }
        pk(peak, a); pk(peak, b);
        pk(bm_.truePeak[chain], tpOut_[o][0].process(a)); pk(bm_.truePeak[chain], tpOut_[o][1].process(b));
        if (loud_[chain].process(a, b)) trim_[o].hop(loud_[chain]);
    };

    // A sample that is not a number (a faulty driver or decoder can give one) would stay in the filters for ever.
    auto fin = [](float v) { return finiteOrZero(v); };
    for (size_t i = 0; i < n; ++i) {
        pk(bm_.inPeak[0], fin(inL[i]));
        pk(bm_.inPeak[1], fin(inR[i]));
        double fl_[kChains], fr_[kChains];
        for (int k = 0; k < kChains; ++k) {
            if (lead[k] != k) { fl_[k] = fl_[lead[k]]; fr_[k] = fr_[lead[k]]; continue; }
            float xl = fin(inLs[k][i]), xr = fin(inRs[k][i]);
            pk(bm_.chainInPeak[k], xl); pk(bm_.chainInPeak[k], xr);
            if (p_.declip.enabled) {
                if (dcStale_[k]) { dc_[k][0].reset(); dc_[k][1].reset(); dcStale_[k] = false; }
                xl = dc_[k][0].process(xl); xr = dc_[k][1].process(xr);
            }
            fl_[k] = rot_[k][0].process(hpf_[k][0].process(xl));
            fr_[k] = rot_[k][1].process(hpf_[k][1].process(xr));
            exp_[k].process(fl_[k], fr_[k]);
            if (exp_[k].reductionDb() > bm_.expanderDb[k]) bm_.expanderDb[k] = float(exp_[k].reductionDb());
            sp_[k].process(fl_[k], fr_[k]);
            agc_[k].process(fl_[k], fr_[k]);
        }

        {   // presenter monitor: the on-air input after the AGC, into a soft ceiling
            auto soft = [](double x) { double a = std::fabs(x); if (a <= 0.5) return x; double y = 0.5 + 0.39 * std::tanh((a - 0.5) / 0.39); return x < 0 ? -y : y; };
            out.cueL.push_back(float(soft(fl_[kChainFm] * cueGain_)));
            out.cueR.push_back(float(soft(fr_[kChainFm] * cueGain_)));
        }
        double sumL[kChains], sumR[kChains];
        for (int k = 0; k < kChains; ++k) {
            ChainState& c = ch_[k];
            if (!active_[k]) { sumL[k] = sumR[k] = 0; continue; }
            double bl[kBands], br[kBands], accL = 0, accR = 0;
            double xl = fl_[k], xr = fr_[k];
            c.stereo.process(xl, xr);
            c.bassEnh.process(xl, xr);
            c.xo[0].process(xl, bl);
            c.xo[1].process(xr, br);
            c.mb.process(bl, br);
            for (int b = 0; b < kBands; ++b) {
                c.comp[b].process(bl[b], br[b]);
                float g = float(c.comp[b].reductionDb());
                if (g > bm_.compGr[k][b]) bm_.compGr[k][b] = g;
                c.limit[b].process(bl[b], br[b]);
                g = float(c.limit[b].reductionDb());
                if (g > bm_.limitGr[k][b]) bm_.limitGr[k][b] = g;
                accL += bl[b] * c.mix[b];
                accR += br[b] * c.mix[b];
            }
            sumL[k] = c.eq[0].process(accL); sumR[k] = c.eq[1].process(accR);
            if (k != kChainFm) c.codec.process(sumL[k], sumR[k]);
        }
        const double sl = sumL[kChainFm], sr = sumR[kChainFm], dl = sumL[kChainDab], dr = sumR[kChainDab];
        const double stl = sumL[kChainStream], str = sumR[kChainStream];

        // DAB output
        float gl = 0, gr = 0;
        if (active_[kChainDab]) {
            double g = dabDrive_ * trim_[0].gain();
            gl = float(dl * g); gr = float(dr * g);
            finish(0, kChainDab, dabLim_, gl, gr, bm_.dabPeak);
        }
        corr(kChainDab, gl, gr);
        out.dabL.push_back(dly_[kChainDab][0].process(gl));
        out.dabR.push_back(dly_[kChainDab][1].process(gr));

        // streaming output
        float fl = 0, fr = 0;
        if (active_[kChainStream]) {
            double g = streamDrive_ * trim_[1].gain();
            fl = float(stl * g); fr = float(str * g);
            finish(1, kChainStream, streamLim_, fl, fr, bm_.streamPeak);
        }
        corr(kChainStream, fl, fr);
        out.streamL.push_back(dly_[kChainStream][0].process(fl));
        out.streamR.push_back(dly_[kChainStream][1].process(fr));

        // FM path at 192 kHz
        if (!active_[kChainFm]) {
            for (int q = 0; q < 4; ++q) out.mpx.push_back(dlyMpx_.process(0.0f));
            out.monL.push_back(dly_[kChainFm][0].process(0)); out.monR.push_back(dly_[kChainFm][1].process(0));
            continue;
        }
        adaptLin_ += (adaptTarget_ - adaptLin_) * (1.0 / 2400.0);   // ~50 ms glide
        double fmG = fmDrive_ * adaptLin_ * mpxCtl_.gain();
        upL_.clear(); upR_.clear();
        double bl2 = sl * fmG, br2 = sr * fmG;
        if (bassClip_[0].process(bl2, bassLevel_)) ++bassClipped_;
        if (bassClip_[1].process(br2, bassLevel_)) ++bassClipped_;
        bassTotal_ += 2;
        up_[0].push(float(bl2), upL_);
        up_[1].push(float(br2), upR_);
        for (size_t k = 0; k < upL_.size(); ++k) {
            hfLim_.process(upL_[k], upR_[k]);
            float rl = clipRef_[0].process(upL_[k]), rr = clipRef_[1].process(upR_[k]);
            float pl = pre_[0].pre(upL_[k]), pr = pre_[1].pre(upR_[k]);
            watchPeak_ = std::max(watchPeak_, std::max(std::fabs(pl), std::fabs(pr)));
            float cl = clip_[0].process(pl);
            float cr = clip_[1].process(pr);
            float mpx = enc_.process(cl, cr, &rds_);
            pk(bm_.mpxPeak, mpx);
            if (mpxPow_.process(mpx)) {
                mpxCtl_.hop(mpxPow_);
                m_.mpxPowerMaxDbr = std::max(m_.mpxPowerMaxDbr, mpxPow_.dbr60());
            }
            out.mpx.push_back(dlyMpx_.process(mpx));
            float ml = de_[0].de(cl), mr = de_[1].de(cr);
            if (k == 0) {
                pk(bm_.monPeak, ml); pk(bm_.monPeak, mr);
                loud_[kChainFm].process(ml, mr);
                corr(kChainFm, ml, mr);
                out.monL.push_back(dly_[kChainFm][0].process(ml)); out.monR.push_back(dly_[kChainFm][1].process(mr));
                bool done = watch_.push(rl, rr, ml, mr);
                if (done && watch_.judged()) {
                    ++watchJudged_;
                    if (watch_.audible()) ++watchAudible_;
                    // busy: peaks came within 3 dB of the clip level in this frame
                    bool busy = watchPeak_ > 0.708 * p_.clip.threshold;
                    adapt_.frame(watch_.audible(), busy);
                    adaptTarget_ = dbToLin(adapt_.offsetDb());
                    m_.fmAdaptMinDb = std::min(m_.fmAdaptMinDb, adapt_.offsetDb());
                    m_.fmAdaptMaxDb = std::max(m_.fmAdaptMaxDb, adapt_.offsetDb());
                }
                if (done) watchPeak_ = 0;
            }
        }
    }

    for (int k = 0; k < kChains; ++k) {
        if (lead[k] != k) {                              // keep the idle front ends in step, so a later split starts clean
            hpf_[k][0] = hpf_[lead[k]][0]; hpf_[k][1] = hpf_[lead[k]][1]; agc_[k] = agc_[lead[k]];
            rot_[k][0] = rot_[lead[k]][0]; rot_[k][1] = rot_[lead[k]][1]; sp_[k] = sp_[lead[k]];
            exp_[k] = exp_[lead[k]]; bm_.expanderDb[k] = bm_.expanderDb[lead[k]];
            dcStale_[k] = true;                          // too big to copy every block; it starts afresh instead
            bm_.chainInPeak[k] = bm_.chainInPeak[lead[k]];
        }
        bm_.chainAgcDb[k] = float(agc_[k].gainDb());
        for (int b = 0; b < kBands; ++b) bm_.mbGainDb[k][b] = float(ch_[k].mb.gainDb(b));
        bm_.loudM[k] = float(loud_[k].momentary());
        bm_.loudS[k] = float(loud_[k].shortTerm());
        bm_.speechProb[k] = float(sp_[k].probability());
        bm_.speech[k] = sp_[k].speech();
        {
            const ChainState& c = ch_[k];
            double den = std::sqrt(c.cLL * c.cRR);
            bm_.corr[k] = den > 1e-12 ? float(c.cLR / den) : 0.0f;
            double mm = c.cLL + c.cRR + 2 * c.cLR, ss = c.cLL + c.cRR - 2 * c.cLR;
            bm_.sideDb[k] = mm > 1e-12 && ss > 1e-14 ? float(10 * std::log10(ss / mm)) : -99.0f;
        }
        if (bm_.truePeak[k] > 0) m_.truePeakDb[k] = std::max(m_.truePeakDb[k], linToDb(bm_.truePeak[k]));
    }
    bm_.trimDb[kChainDab] = float(trim_[0].trimDb());
    bm_.trimDb[kChainStream] = float(trim_[1].trimDb());
    bm_.mpxPowerDbr = float(mpxPow_.dbr60());
    bm_.mpxPowerRedDb = float(mpxCtl_.reductionDb());
    bm_.fmAudibleShare = float(adapt_.sharePct());
    bm_.fmAdaptDb = float(adapt_.offsetDb());
    bm_.hfLimitDb = float(hfLim_.takeReductionDb());
    if (p_.declip.enabled) {
        const int f = lead[kChainFm];
        bm_.declipPct = float(50.0 * (dc_[f][0].takeRepairedShare() + dc_[f][1].takeRepairedShare()));
    }
    if (bassTotal_ > bt0) bm_.bassClipFraction = float(double(bassClipped_ - bc0) / double(bassTotal_ - bt0));
    m_.hfLimitMaxDb = std::max(m_.hfLimitMaxDb, double(bm_.hfLimitDb));
    m_.expanderMaxDb = std::max(m_.expanderMaxDb, double(bm_.expanderDb[kChainFm]));
    ++totalHops_;
    for (int b = 0; b < kBands; ++b) mbSum_[b] += ch_[kChainFm].mb.gainDb(b);
    if (sp_[kChainFm].speech()) ++speechHops_;
    bm_.agcGainDb = float(agc_[kChainFm].gainDb());
    for (int b = 0; b < kBands; ++b) {
        if (bm_.compGr[kChainFm][b] > m_.compMaxDb[b]) m_.compMaxDb[b] = bm_.compGr[kChainFm][b];
        if (bm_.limitGr[kChainFm][b] > m_.limitMaxDb[b]) m_.limitMaxDb[b] = bm_.limitGr[kChainFm][b];
    }
    m_.agcGainDb = agc_[kChainFm].gainDb();
    long long t1 = clip_[0].totalCount() + clip_[1].totalCount(), ct1 = enc_.totalCount();
    if (t1 > t0) bm_.clipFraction = float(double(clip_[0].clippedCount() + clip_[1].clippedCount() - c0) / double(t1 - t0));
    if (ct1 > ct0) bm_.compositeClipFraction = float(double(enc_.clippedCount() - cc0) / double(ct1 - ct0));
    if (p_.station.tone) tone(out);
}

void Processor::tone(Output& out) {
    const int mode = p_.station.tone;
    const double twoPi = 6.283185307179586, ref = 0.12589254117941673;      // -18 dBFS
    const double fa = mode == 3 ? 400.0 : 1000.0;
    const size_t n = out.streamL.size();
    const double ph0 = tonePh_;
    for (size_t i = 0; i < n; ++i) {
        float s = float(ref * std::sin(tonePh_));
        tonePh_ += twoPi * fa / 48000.0;
        if (tonePh_ > twoPi) tonePh_ -= twoPi;
        float l = mode >= 4 ? 0.0f : s, r = (mode == 2 || mode >= 4) ? 0.0f : s;
        out.streamL[i] = l; out.streamR[i] = r;
        if (i < out.dabL.size()) { out.dabL[i] = l; out.dabR[i] = r; }
        if (i < out.monL.size()) { out.monL[i] = l; out.monR[i] = r; }
        if (i < out.cueL.size()) { out.cueL[i] = l; out.cueR[i] = r; }
    }
    double pa = ph0;                                                        // the MPX copy of the audio tone, in step with it
    for (size_t i = 0; i < out.mpx.size(); ++i) {
        double v;
        if (mode == 1) v = ref * std::sin(pa);
        else if (mode == 2) v = 0.5 * ref * std::sin(pa);
        else if (mode == 3) v = std::sin(pa);
        else { v = (mode == 4 ? p_.mpx.pilotLevel : 1.0) * std::sin(tonePhM_); tonePhM_ += twoPi * (mode == 4 ? 19000.0 : 31187.3) / 192000.0; if (tonePhM_ > twoPi) tonePhM_ -= twoPi; }
        pa += twoPi * fa / 192000.0;
        out.mpx[i] = float(v);
    }
    // The meters show the tone, not the programme it replaced.
    const float a = mode >= 4 ? 0.0f : float(ref);
    bm_.streamPeak = bm_.dabPeak = bm_.monPeak = a;
    bm_.mpxPeak = float(mode == 1 ? ref : mode == 2 ? 0.5 * ref : mode == 4 ? p_.mpx.pilotLevel : 1.0);
}

Meters Processor::meters() const {
    Meters m = m_;
    m.clipFraction = 0.5 * (clip_[0].clippedFraction() + clip_[1].clippedFraction());
    m.compositeClipFraction = enc_.clippedFraction();
    for (int k = 0; k < kChains; ++k) m.loudness[k] = loud_[k].integrated();
    m.trimDb[kChainDab] = trim_[0].trimDb();
    m.trimDb[kChainStream] = trim_[1].trimDb();
    m.mpxPowerDbr = mpxPow_.dbr60();
    m.mpxPowerReductionDb = mpxCtl_.reductionDb();
    for (int b = 0; b < kBands; ++b) m.mbAvgDb[size_t(b)] = totalHops_ ? mbSum_[b] / double(totalHops_) : 0;
    m.speechShare = totalHops_ ? double(speechHops_) / double(totalHops_) : 0;
    m.fmAudiblePct = watchJudged_ ? 100.0 * double(watchAudible_) / double(watchJudged_) : 0;
    m.fmAdaptDb = adapt_.offsetDb();
    m.bassClipFraction = bassTotal_ ? double(bassClipped_) / double(bassTotal_) : 0;
    return m;
}

void Processor::resetLoudness() {
    for (LoudnessMeter& l : loud_) l.resetIntegrated();
    for (double& t : m_.truePeakDb) t = -120;
    m_.mpxPowerMaxDbr = -99;
    speechHops_ = totalHops_ = 0;
    for (double& v : mbSum_) v = 0;
}

} // namespace airproc
