// Self-test on synthetic signals.  Exit code 0 only if every check passes.
#include "airproc/processor.h"
#include "airproc/uecp.h"
#include "airproc/playout.h"
#include "airproc/finite.h"
#include "airproc/rdstext.h"
#include "airproc/winquote.h"
#include <cstring>
#include "airproc/params.h"
#include "airproc/sts_import.h"
#include "airproc/mic.h"
#include "airproc/assist.h"
#include "../app/mic_fast.h"
#include "analysis.h"
#include "audible.h"
#include <cstdio>
#include <random>

using namespace airproc;

static int failures = 0;
static void check(const char* name, bool ok, const char* fmt, double v, double v2 = 0) {
    char detail[160];
    std::snprintf(detail, sizeof detail, fmt, v, v2);
    std::printf("%-4s %-46s %s\n", ok ? "ok" : "FAIL", name, detail);
    if (!ok) ++failures;
}

static std::vector<float> sine(double fs, double f, double amp, double secs) {
    std::vector<float> x(size_t(fs * secs));
    for (size_t i = 0; i < x.size(); ++i) x[i] = float(amp * std::sin(2 * kPi * f * double(i) / fs));
    return x;
}

int main() {
    // 1. crossover bands sum to a flat response
    {
        double worst = 0;
        for (double f : {40.0, 120.0, 300.0, 500.0, 1000.0, 2000.0, 4000.0, 6000.0, 12000.0, 18000.0}) {
            Crossover5 xo;
            xo.setup(48000, {{120, 500, 2000, 6000}});
            auto x = sine(48000, f, 0.5, 1.0);
            std::vector<float> y(x.size());
            for (size_t i = 0; i < x.size(); ++i) {
                double b[kBands];
                xo.process(x[i], b);
                y[i] = float(b[0] + b[1] + b[2] + b[3] + b[4]);
            }
            double err = std::fabs(linToDb(std::abs(analysis::tone(y, 48000, f, 24000)) / 0.5));
            worst = std::max(worst, err);
        }
        check("crossover sums flat", worst < 0.05, "worst error %.4f dB", worst);
    }

    // 2. pre-emphasis matches the analogue 50 us curve
    {
        double worst = 0;
        for (double f : {1000.0, 5000.0, 10000.0, 15000.0}) {
            PreEmphasis pe;
            pe.setup(kMpxRate, 50);
            auto x = sine(kMpxRate, f, 0.1, 0.5);
            for (float& v : x) v = pe.pre(v);
            double got = linToDb(std::abs(analysis::tone(x, kMpxRate, f, 9600)) / 0.1);
            double want = 10 * std::log10(1 + std::pow(2 * kPi * f * 50e-6, 2));
            worst = std::max(worst, std::fabs(got - want));
        }
        check("pre-emphasis curve (50 us)", worst < 0.15, "worst error %.3f dB", worst);
    }

    // 3. look-ahead limiter never exceeds its ceiling
    {
        LookaheadLimiter lim;
        lim.setup(48000, -1.0);
        std::mt19937 rng(1);
        std::uniform_real_distribution<float> u(-3.0f, 3.0f);
        double pk = 0;
        for (int i = 0; i < 480000; ++i) {
            float l = (i / 4800) % 2 ? u(rng) : u(rng) * 0.1f, r = u(rng);
            lim.process(l, r);
            pk = std::max(pk, double(std::max(std::fabs(l), std::fabs(r))));
        }
        check("stream limiter ceiling (-1 dBFS)", linToDb(pk) <= -0.999, "peak %.3f dBFS", linToDb(pk));
    }

    // 4. stereo encoder: pilot level and separation (clipper not involved)
    {
        MpxParams mp;
        mp.rdsEnabled = false;
        MpxEncoder enc;
        enc.setup(mp);
        auto l = sine(kMpxRate, 1000, 0.5, 2.0);
        std::vector<float> mpx(l.size());
        for (size_t i = 0; i < l.size(); ++i) mpx[i] = enc.process(l[i], 0.0f, nullptr);
        double pilot = std::abs(analysis::tone(mpx, kMpxRate, 19000, 19200));
        check("pilot level", std::fabs(pilot - 0.09) < 0.0005, "%.3f %% (want 9)", 100 * pilot);
        std::vector<float> dl, dr;
        analysis::stereoDecode(mpx, enc.audioLevel(), dl, dr);
        double al = std::abs(analysis::tone(dl, kMpxRate, 1000, 19200)), ar = std::abs(analysis::tone(dr, kMpxRate, 1000, 19200));
        check("decoded left level", std::fabs(linToDb(al / 0.5)) < 0.05, "%.3f dB", linToDb(al / 0.5));
        check("stereo separation at 1 kHz", linToDb(al / ar) > 60, "%.1f dB", linToDb(al / ar));
    }

    // 5. whole chain on a hostile signal: peak control, spectrum, RDS
    {
        const size_t n = 48000 * 20;
        std::vector<float> l(n), r(n);
        std::mt19937 rng(7);
        std::normal_distribution<float> g(0.0f, 0.25f);
        for (size_t i = 0; i < n; ++i) {
            double t = double(i) / 48000.0;
            float sq = std::fmod(t * 80.0, 1.0) < 0.5 ? 0.6f : -0.6f;              // 80 Hz square
            float hf = (int(t * 3) % 2) ? float(0.7 * std::sin(2 * kPi * 9000 * t)) : 0.0f;   // 9 kHz bursts
            float burst = (int(t * 5) % 3 == 0) ? 1.0f : 0.15f;                   // level jumps
            l[i] = burst * (sq + g(rng)) + hf;
            r[i] = burst * (g(rng) - 0.5f * sq) + 0.5f * hf;
        }
        Params p;
        p.rdsPs = "TEST FM";
        p.rdsPi = 0xC201;
        p.rdsRt = "Now playing: Artist - Title";
        Processor proc(p);
        Output out;
        proc.process(l.data(), r.data(), n, out);
        size_t skip = 192000;
        double pk = analysis::peak(out.mpx, skip);
        check("MPX peak on hostile signal", pk <= 1.02, "%.2f %% of full modulation", 100 * pk);
        analysis::Spectrum sp = analysis::welch(out.mpx, kMpxRate);
        double guard = std::max(sp.bandDb(18000, 18900), sp.bandDb(19100, 20000));
        check("pilot guard bands clean", guard < -60, "%.1f dB re 100 %% sine", guard);
        check("nothing above 60 kHz", sp.bandDb(60000, 96000) < -60, "%.1f dB re 100 %% sine", sp.bandDb(60000, 96000));
        double pilot = std::abs(analysis::tone(out.mpx, kMpxRate, 19000, skip));
        check("pilot level with programme", std::fabs(pilot - 0.09) < 0.003, "%.3f %%", 100 * pilot);
        double spk = std::max(analysis::peak(out.streamL), analysis::peak(out.streamR));
        check("stream output ceiling", linToDb(spk) <= -0.999, "peak %.3f dBFS", linToDb(spk));
        double dpk = std::max(analysis::peak(out.dabL), analysis::peak(out.dabR));
        check("DAB output ceiling (-2 dBFS)", linToDb(dpk) <= -1.999 && out.dabL.size() == out.streamL.size(), "peak %.3f dBFS", linToDb(dpk));
        analysis::RdsResult rd = analysis::rdsDecode(out.mpx);
        check("RDS blocks decode without errors", rd.groups > 150 && rd.blocksBad == 0, "%.0f groups, %.0f bad blocks", rd.groups, rd.blocksBad);
        bool psOk = rd.ps == "TEST FM " && rd.pi == 0xC201;
        std::printf("%-4s %-46s PI %04X PS \"%s\"\n", psOk ? "ok" : "FAIL", "RDS PI and PS", rd.pi, rd.ps.c_str());
        if (!psOk) ++failures;
        bool rtOk = rd.rt.compare(0, 27, "Now playing: Artist - Title") == 0;
        std::printf("%-4s %-46s \"%.40s\"\n", rtOk ? "ok" : "FAIL", "RDS radiotext", rd.rt.c_str());
        if (!rtOk) ++failures;
    }

    // 6. a clean 1 kHz tone below the clipper comes out clean on the monitor
    {
        const size_t n = 48000 * 8;
        auto l = sine(48000, 1000, 0.1, 8.0);
        Params p;
        p.agc.enabled = false;
        p.mbagc.enabled = false;                 // a gain that is still moving would count as distortion here
        Processor proc(p);
        Output out;
        proc.process(l.data(), l.data(), n, out);
        std::vector<float> tail(out.monL.end() - 48000 * 2, out.monL.end());
        double fund = std::abs(analysis::tone(tail, 48000, 1000));
        double tot = std::pow(10.0, analysis::rmsDb(tail) / 10.0);
        double resid = tot - fund * fund / 2;
        double thd = 10 * std::log10(std::max(resid, 1e-20) / (fund * fund / 2));
        check("1 kHz tone distortion + noise (monitor)", thd < -50, "%.1f dB", thd);
    }

    // 7. Stereo Tool settings import (made-up values, real key names)
    {
        std::string sts =
            "[FM Transmitter]\r\nEnabled=1\r\nPre-emphasize=1\r\nPre-emphasis time=75\r\nPilot signal volume=8.5\r\n"
            "RDS signal volume=3\r\nStereo encoder enabled=1\r\nRDS encoder enabled=0\r\nRDS PI=49665\r\nRDS PS text=MY FM\r\n"
            "[Pre Compressor]\r\nEnabled=1\r\nAttack (time to drop 86%% in ms)=4000\r\nRelease (time to rise 10 dB in ms)=8000\r\n"
            "[Multiband Compressor 5]\r\nEnabled=1\r\nNumber of bands=2\r\n"
            "Center frequency band 1=100\r\nCenter frequency band 2=5000\r\n"
            "Threshold level band 1=16384\r\nThreshold level band 2=8192\r\nRatio band 1=4\r\nRatio band 2=2\r\n"
            "Attack (time to drop 86% in ms) band 1=100\r\nAttack (time to drop 86% in ms) band 2=20\r\n"
            "Release (time to rise 10 dB in ms) band 1=800\r\nRelease (time to rise 10 dB in ms) band 2=300\r\n"
            "Limit level band 1=2097152\r\nLimit level band 2=32768\r\n"
            "[Declipper]\r\nEnabled=1\r\n[Equalizer]\r\nEnabled=0\r\n";
        Params p;
        StsReport rep = importSts(sts, p, false);
        bool ok = rep.ok && p.preEmphasisUs == 75 && std::fabs(p.mpx.pilotLevel - 0.085) < 1e-9 && !p.mpx.rdsEnabled &&
                  std::fabs(p.agc.fallSec - 2.0) < 1e-9 && std::fabs(p.agc.riseSec - 8.0) < 1e-9 &&
                  p.chain[0].comp[0].ratio == 4 && p.chain[0].comp[4].ratio == 2 && p.chain[0].comp[0].attackMs == 50 && p.chain[0].comp[4].releaseMs == 300 &&
                  std::fabs((p.chain[0].comp[0].thresholdDb - p.chain[0].comp[4].thresholdDb) - 6.0206) < 0.26 &&   // 16384 vs 8192 = 6 dB apart (0.5 dB steps)
                  p.chain[0].limit[0].thresholdDb == 0 && p.chain[2].comp[4].ratio == 2 && p.chain[1].limit[0].thresholdDb == 0 && p.rdsPi == 0x1000 && p.rdsPs == "AIRPROC" &&
                  rep.unsupported.size() == 1 && rep.unsupported[0] == "Declipper";
        check("Stereo Tool import maps settings", ok, "%.0f settings changed, %.0f unsupported sections", double(rep.applied.size()), double(rep.unsupported.size()));
        Params q;
        StsReport st = importSts(sts, q, true);
        check("import takes station identity only when asked", st.ok && q.rdsPi == 0xC201 && q.rdsPs == "MY FM", "PI %04.0f", double(q.rdsPi));
        Params own;
        setParam(own, "dab.band.2.comp.ratio", "7");
        Params back;
        loadText(back, dumpPreset(own));
        check("each output keeps its own band settings", back.chain[kChainDab].comp[1].ratio == 7 && back.chain[kChainFm].comp[1].ratio == 3 && back.chain[kChainStream].comp[1].ratio == 3, "DAB band 2 ratio %.0f", back.chain[kChainDab].comp[1].ratio);
        Params z;
        StsReport bad = importSts("hello\nworld=1\n", z, false);
        check("import rejects other files", !bad.ok, "%.0f", double(bad.ok));
    }

    // 8. loudness meter against the ITU-R BS.1770 reference points
    {
        LoudnessMeter lm;
        auto x = sine(48000, 1000, std::pow(10.0, -23.0 / 20.0), 12.0);      // stereo 1 kHz at -23 dBFS reads -23.0 LUFS
        for (float v : x) lm.process(v, v);
        check("loudness: 1 kHz stereo at -23 dBFS", std::fabs(lm.integrated() + 23.0) < 0.1 && std::fabs(lm.momentary() + 23.0) < 0.1 && std::fabs(lm.shortTerm() + 23.0) < 0.1,
              "integrated %.2f, short-term %.2f LUFS", lm.integrated(), lm.shortTerm());
        LoudnessMeter one;
        auto full = sine(48000, 997, 1.0, 5.0);                              // one channel at 0 dBFS reads -3.01
        for (float v : full) one.process(v, 0);
        check("loudness: 997 Hz one channel at 0 dBFS", std::fabs(one.integrated() + 3.01) < 0.1, "%.2f LUFS", one.integrated());
        auto quiet = sine(48000, 1000, std::pow(10.0, -50.0 / 20.0), 12.0);  // 27 dB down: the gate must leave it out
        for (float v : quiet) lm.process(v, v);
        check("loudness: quiet passage is gated out", std::fabs(lm.integrated() + 23.0) < 0.2, "%.2f LUFS", lm.integrated());
    }

    // 9. true peak: a tone at a quarter of the rate, sampled 45 degrees off its peaks
    {
        TruePeak tp;
        float m = 0, sm = 0;
        for (int i = 0; i < 4800; ++i) {
            float v = float(0.5 * std::sin(2 * kPi * 0.25 * i + kPi / 4));
            float t = tp.process(v);
            if (i > 100) { m = std::max(m, t); sm = std::max(sm, std::fabs(v)); }
        }
        check("true peak reads between the samples", std::fabs(linToDb(m / 0.5)) < 0.2 && linToDb(sm / 0.5) < -2.9, "true %.2f dB, sample peak %.2f dB re the tone", linToDb(m / 0.5), linToDb(sm / 0.5));
    }

    // 10. phase rotator: level unchanged at every frequency, lopsided wave made more even
    {
        double worst = 0;
        for (double f : {40.0, 100.0, 200.0, 400.0, 1000.0, 8000.0}) {
            PhaseRotator r;
            r.setup(48000, RotatorParams{});
            auto x = sine(48000, f, 0.5, 1.0);
            for (float& v : x) v = float(r.process(v));
            worst = std::max(worst, std::fabs(linToDb(std::abs(analysis::tone(x, 48000, f, 24000)) / 0.5)));
        }
        check("phase rotator leaves levels alone", worst < 0.01, "worst error %.4f dB", worst);
        PhaseRotator r;
        r.setup(48000, RotatorParams{});
        double pos0 = 0, neg0 = 0, pos1 = 0, neg1 = 0;
        for (int i = 0; i < 48000; ++i) {
            double t = double(i) / 48000.0;
            double x = 0.4 * std::cos(2 * kPi * 150 * t) + 0.2 * std::cos(2 * kPi * 300 * t);   // peaks +0.6 / -0.3
            double y = r.process(x);
            if (i > 24000) { pos0 = std::max(pos0, x); neg0 = std::max(neg0, -x); pos1 = std::max(pos1, y); neg1 = std::max(neg1, -y); }
        }
        double before = std::max(pos0, neg0) / std::min(pos0, neg0), after = std::max(pos1, neg1) / std::min(pos1, neg1);
        check("phase rotator evens out a lopsided wave", before > 1.9 && after < 1.5, "peak ratio %.2f -> %.2f", before, after);
    }

    // 11. multiband AGC: bands 4 dB hot come down 4 dB; a nearly empty band is left alone; coupling holds
    {
        const double f[kBands] = {60, 250, 1000, 3500, 10000};
        auto run = [&](const MbAgcParams& p, const double* ampDb, double secs, double* gains) {
            Crossover5 xo; xo.setup(48000, {{120, 500, 2000, 6000}});
            MultibandAgc mb; mb.setup(48000, p);
            for (size_t i = 0; i < size_t(48000 * secs); ++i) {
                double x = 0, b[kBands], c[kBands];
                for (int k = 0; k < kBands; ++k) x += dbToLin(ampDb[k]) * std::sqrt(2.0) * std::sin(2 * kPi * f[k] * double(i) / 48000.0);
                xo.process(x, b);
                for (int k = 0; k < kBands; ++k) c[k] = b[k];
                mb.process(b, c);
            }
            for (int k = 0; k < kBands; ++k) gains[k] = mb.gainDb(k);
        };
        MbAgcParams p;
        p.targetDb = {{-30, -30, -30, -30, -30}}; p.riseSec = 2; p.fallSec = 2;
        p.couplingDb = 12;
        // One tone in the middle band.  The two crossovers beside it each take 0.53 dB off a 1 kHz tone,
        // so -24.94 dBFS in is -26 dB in the band: 4 dB over its level.
        double hot[kBands] = {-90, -90, -24.94, -90, -90}, g[kBands];
        run(p, hot, 20, g);
        double worst = std::max({std::fabs(g[0]), std::fabs(g[1]), std::fabs(g[3]), std::fabs(g[4])});
        check("multiband AGC brings a band to its level", std::fabs(g[2] + 4.0) < 0.2 && worst < 0.01, "band 3 %.2f dB, empty bands moved %.3f dB", g[2], worst);
        double low[kBands] = {-70, -70, -70, -70, -70};
        run(p, low, 10, g);
        worst = 0;
        for (double v : g) worst = std::max(worst, std::fabs(v));
        check("multiband AGC leaves nearly empty bands alone", worst < 0.01, "moved %.3f dB", worst);
        p.rangeDb = 12; p.couplingDb = 3;
        double one[kBands] = {-18, -30, -30, -30, -30};
        run(p, one, 30, g);
        double lo = *std::min_element(g, g + kBands), hi = *std::max_element(g, g + kBands), avg = (g[0] + g[1] + g[2] + g[3] + g[4]) / 5;
        check("multiband AGC band coupling", hi - lo < 6.05 && std::fabs(g[0] - (avg - 3.0)) < 0.3, "bass %.1f dB, others up to %.1f dB", g[0], hi);
    }

    // 12. whole chain on a dense test signal: true-peak ceiling, loudness target, BS.412
    {
        const size_t n = 48000 * 150;
        std::mt19937 rng(7);
        std::normal_distribution<float> nd(0, 1);
        std::vector<float> l(n), r(n);
        Biquad lp[2]; lp[0].setLowpass(48000, 1800, 0.6); lp[1].setLowpass(48000, 1800, 0.6);
        for (size_t i = 0; i < n; ++i) {                       // music-like: low-passed noise with a slow beat
            double env = 0.6 + 0.4 * std::sin(2 * kPi * 2.0 * double(i) / 48000.0);
            l[i] = float(0.5 * env * lp[0].process(nd(rng)));
            r[i] = float(0.5 * env * lp[1].process(nd(rng)));
        }
        Params p;
        p.streamLoud.enabled = true; p.streamLoud.targetLufs = -14;
        p.dabLoud.enabled = true; p.dabLoud.targetLufs = -16;
        p.mpxPower.enabled = true; p.mpxPower.targetDbr = 0;
        Processor proc(p);
        Output out;
        const size_t half = 48000 * 75;
        proc.process(l.data(), r.data(), half, out);
        proc.resetLoudness();                                   // judge the second half: the controls have settled
        proc.process(l.data() + half, r.data() + half, n - half, out);
        Meters m = proc.meters();
        check("stream holds its loudness target (-14 LUFS)", std::fabs(m.loudness[kChainStream] + 14.0) < 0.5, "%.2f LUFS, trim %+.1f dB", m.loudness[kChainStream], m.trimDb[kChainStream]);
        check("DAB holds its loudness target (-16 LUFS)", std::fabs(m.loudness[kChainDab] + 16.0) < 0.5, "%.2f LUFS, trim %+.1f dB", m.loudness[kChainDab], m.trimDb[kChainDab]);
        // true peak measured independently: 8x interpolation of the output
        auto truePeak8 = [](const std::vector<float>& a, const std::vector<float>& b) {
            auto proto = designResamplerProto(8, 1, 32, 90);
            double m = 0;
            for (const std::vector<float>* ch : {&a, &b}) {
                Resampler rs(8, 1, proto);
                std::vector<float> o;
                for (size_t i = 48000 * 80; i < ch->size(); ++i) { o.clear(); rs.push((*ch)[i], o); for (float v : o) m = std::max(m, double(std::fabs(v))); }
            }
            return linToDb(m);
        };
        double stp = truePeak8(out.streamL, out.streamR), dtp = truePeak8(out.dabL, out.dabR);
        check("stream true peak at its ceiling (-1 dBTP)", stp < -0.85, "%.2f dBTP", stp);
        check("DAB true peak at its ceiling (-2 dBTP)", dtp < -1.85, "%.2f dBTP", dtp);
        check("BS.412: 60 s multiplex power held at 0 dBr", m.mpxPowerMaxDbr <= 0.0 && m.mpxPowerDbr > -1.0, "highest %.2f, last %.2f dBr", m.mpxPowerMaxDbr, m.mpxPowerDbr);
        Params q;                                               // and the same signal without the limit is over it
        Processor free(q);
        free.setActive(true, false, false);
        Output o2;
        free.process(l.data(), r.data(), n, o2);
        check("  (without the limit the same signal is over)", free.meters().mpxPowerDbr > 1.0, "%.2f dBr", free.meters().mpxPowerDbr);
    }

    // 13. speech detector on made-up signals: syllables with gaps against a steady mix
    {
        std::mt19937 rng(3);
        std::normal_distribution<float> nd(0, 1);
        SpeechDetector sp, mu;
        Biquad hp; hp.setHighpass(48000, 4000, 0.7);
        for (size_t i = 0; i < 48000 * 12; ++i) {
            double t = double(i) / 48000.0;
            int syl = int(t * 4.5);                             // 4.5 syllables a second
            double ph = t * 4.5 - syl, x = 0;
            if (syl % 7 != 6 && ph < 0.7) {                     // a pause every seventh syllable, a gap after each one
                double env = std::sin(kPi * ph / 0.7);
                x = (syl % 3 == 2) ? 0.15 * env * hp.process(nd(rng))                       // unvoiced: hiss
                                   : 0.3 * env * (std::sin(2 * kPi * 130 * t) + 0.5 * std::sin(2 * kPi * 260 * t) + 0.3 * std::sin(2 * kPi * 390 * t));
            }
            sp.process(x, x);
            double m = 0.2 * (std::sin(2 * kPi * 110 * t) + std::sin(2 * kPi * 277 * t) + std::sin(2 * kPi * 659 * t)) * (0.85 + 0.15 * std::sin(2 * kPi * 2 * t)) + 0.03 * nd(rng);
            mu.process(m, m);
        }
        check("speech detector: syllables with gaps", sp.speech() && sp.probability() > 0.65, "probability %.2f", sp.probability());
        check("speech detector: steady music-like mix", !mu.speech() && mu.probability() < 0.35, "probability %.2f", mu.probability());
    }


    // ---- microphone chain ----
    {
        const int lat = MicProcessor::kLatency;
        auto flat = [] {
            MicParams p;
            p.hpfOn = p.deessOn = p.gateOn = p.eq1On = p.dynOn = p.eq2On = p.limOn = false;
            p.lev.enabled = false;
            return p;
        };
        auto run = [](const MicParams& p, std::vector<float> x, MicMeters* last = nullptr) {
            MicProcessor mp;
            mp.update(p);
            MicMeters m;
            for (size_t i = 0; i < x.size(); i += 480) mp.process(x.data() + i, std::min<size_t>(480, x.size() - i), m);
            if (last) *last = m;
            return x;
        };
        auto gainAt = [&](const MicParams& p, double f, double amp = 0.1) {
            auto y = run(p, sine(48000, f, amp, 1.0));
            return linToDb(std::abs(analysis::tone(y, 48000, f, 24000)) / amp);
        };
        std::mt19937 rng(11);
        std::normal_distribution<float> nd(0, 1);

        {   // everything off: the input comes out untouched, 3.5 ms later
            std::vector<float> x(48000);
            for (float& v : x) v = 0.1f * nd(rng);
            auto y = run(flat(), x);
            double worst = 0;
            for (size_t i = size_t(lat); i < x.size(); ++i) worst = std::max(worst, double(std::fabs(y[i] - x[i - size_t(lat)])));
            check("mic: all off is a plain delay", worst < 1e-6 && lat == 167, "worst error %.2g, %.0f samples", worst, double(lat));
            MicParams off = flat(); off.on = false;
            check("mic: off is silent", analysis::peak(run(off, x), 4800) < 1e-6, "peak %.2g", analysis::peak(run(off, x), 4800));
            MicParams by; by.bypass = true; by.gainDb = 12;
            auto z = run(by, x);
            worst = 0;
            for (size_t i = size_t(lat); i < x.size(); ++i) worst = std::max(worst, double(std::fabs(z[i] - x[i - size_t(lat)])));
            check("mic: bypass is the input with the same delay", worst < 1e-6, "worst error %.2g", worst);
        }
        {   // live: look-ahead off, one sample of delay, and the limiter still holds its ceiling
            std::vector<float> x(48000);
            for (float& v : x) v = 0.1f * nd(rng);
            MicProcessor mp;
            mp.update(flat()); mp.setLive(true);
            std::vector<float> y = x;
            MicMeters mm;
            for (size_t i = 0; i < y.size(); i += 64) mp.process(y.data() + i, std::min<size_t>(64, y.size() - i), mm);
            double worst = 0;
            for (size_t i = 1; i < x.size(); ++i) worst = std::max(worst, double(std::fabs(y[i] - x[i - 1])));
            check("mic live: all off is one sample of delay", worst < 1e-6 && mp.latency() == 1, "worst error %.2g, %.0f sample", worst, double(mp.latency()));
            MicParams lp = flat(); lp.limOn = true; lp.limCeilingDb = -6; lp.gainDb = 12;
            MicProcessor ml;
            ml.update(lp); ml.setLive(true);
            std::vector<float> z = sine(48000, 220, 0.5, 1.0);
            for (size_t i = 0; i < z.size(); i += 64) ml.process(z.data() + i, 64 <= z.size() - i ? 64 : z.size() - i, mm);
            check("mic live: the limiter holds its ceiling with no look-ahead", analysis::peak(z, 0) <= dbToLin(-6) * 1.0005, "peak %.2f dBFS", linToDb(analysis::peak(z, 0)));
            mp.setLive(false);
            MicBank bank;
            MicBankParams bp;
            int a = bank.latency(), b = bank.mixLatency();
            bp.live = true; bank.update(bp);
            check("mic live: delay of a microphone and of the mix, ordinary and live", a == 167 && b == 238 && bank.latency() == 1 && bank.mixLatency() == 2 && mp.latency() == 167,
                  "%.0f samples ordinary, %.0f live", double(a), double(bank.latency()));
            MicBankParams fromText;
            check("mic live: the switch goes through the settings text", setMicParam(fromText, "mics.live", "1") && fromText.live && dumpMics(fromText).find("mics.live=1") != std::string::npos && !MicBankParams().live, "%.0f", 0.0);
        }
        {   // the chain gives the same audio whatever size of block it is handed (the low-delay path hands it small ones)
            std::vector<float> x(96000);
            for (size_t i = 0; i < x.size(); ++i) x[i] = 0.3f * float(std::sin(2 * M_PI * 180 * i / 48000.0)) * (i % 24000 < 14000 ? 1.0f : 0.01f) + 0.01f * nd(rng);
            MicParams p;
            std::vector<float> a = x, b = x;
            MicProcessor pa, pb;
            pa.update(p); pb.update(p);
            MicMeters mm;
            for (size_t i = 0; i < a.size(); i += 480) pa.process(a.data() + i, 480, mm);
            for (size_t i = 0; i < b.size();) { size_t n = std::min<size_t>(1 + (i * 7) % 96, b.size() - i); pb.process(b.data() + i, n, mm); i += n; }
            double worst = 0;
            for (size_t i = 0; i < a.size(); ++i) worst = std::max(worst, double(std::fabs(a[i] - b[i])));
            check("mic: the same audio in 10 ms blocks and in small uneven ones", worst < 1e-7, "worst difference %.2g", worst);
        }
        {   // low-delay path: what the sound card hands in comes back in the same call, late only by the chain
            MicBank bank;
            MicBankParams bp;
            for (MicParams& m : bp.mic) { m = flat(); m.inMix = true; }
            bp.autoMix = false; bp.mixCeilingDb = 0;
            bank.update(bp);
            int pick[4] = {1, -1, -1, -1};                 // microphone 1 on the right channel
            bool fed[4] = {false, true, false, false};     // microphone 2 comes from the processing loop
            MicFast fast([&bank](const float* const* in, size_t n, std::vector<float>* out, std::vector<float>& mix, MicBankMeters& m) { bank.process(in, n, out, mix); m = bank.meters(); },
                         pick, fed, 0);
            const size_t blk = 96, total = 48000;
            std::vector<float> in(total * 2, 0.0f), out(total * 2, 0.0f), two(480, 0.25f);
            in[2 * 5000 + 1] = 0.5f;                       // one click on the right channel
            in[2 * 5000] = 0.9f;                           // and something on the left, which must not come through
            std::vector<float> tin[4], tout[4], tmix, gotOut, gotMix;
            MicBankMeters mm;
            float peakIn = 0;
            for (size_t at = 0; at < total; at += blk) {
                if (at % 480 == 0) fast.feed(1, two.data(), 480);
                fast.audio(in.data() + 2 * at, out.data() + 2 * at, blk);
                if (at % 480 == 384 && fast.take(480, tin, tout, tmix, mm)) {
                    gotOut.insert(gotOut.end(), tout[0].begin(), tout[0].end());
                    gotMix.insert(gotMix.end(), tmix.begin(), tmix.end());
                    peakIn = std::max(peakIn, mm.mic[0].inPeak);
                }
            }
            size_t where = 0, n = 0;
            for (size_t i = 0; i < total; ++i) if (std::fabs(out[2 * i]) > 0.01f) { where = i; ++n; }
            check("mic low delay: a click comes back the chain's delay later and nothing more", n == 1 && where == 5000 + 167 && std::fabs(out[2 * where] - 0.5f) < 1e-6 && out[2 * where + 1] == out[2 * where],
                  "%.0f samples late", double(where) - 5000);
            size_t seen = 0;
            for (float v : gotOut) if (std::fabs(v - 0.5f) < 1e-6) ++seen;
            float mixTop = 0;
            for (float v : gotMix) mixTop = std::max(mixTop, std::fabs(v));
            check("mic low delay: the processing loop gets the same audio, the meters and the other microphones in the mix",
                  seen == 1 && std::fabs(peakIn - 0.5f) < 1e-6 && std::fabs(mixTop - 0.75f) < 1e-3 && gotOut.size() > 40000 && fast.slips() == 0,
                  "%.0f samples collected, mix peak %.2f", double(gotOut.size()), mixTop);
        }
        {   // EQ shapes
            MicParams p = flat(); p.eq1On = true;
            p.eq1[1] = {0, 1000, 6, 1.0};
            double at = gainAt(p, 1000), far = gainAt(p, 60);
            p = flat(); p.eq2On = true;
            p.eq2[0] = {1, 200, 6, 0.7}; p.eq2[3] = {2, 6000, -4, 0.7};
            double lo = gainAt(p, 30), mid = gainAt(p, 1000), hi = gainAt(p, 18000);
            check("mic: EQ bell", std::fabs(at - 6) < 0.05 && std::fabs(far) < 0.1, "%.2f dB at 1 kHz, %.2f dB at 60 Hz", at, far);
            check("mic: EQ shelves", std::fabs(lo - 6) < 0.2 && std::fabs(mid) < 0.5 && std::fabs(hi + 4) < 0.2, "low %.2f dB, high %.2f dB", lo, hi);
            p = flat(); p.hpfOn = true; p.hpfHz = 80;
            double cut = gainAt(p, 40), keep = gainAt(p, 200);
            check("mic: high-pass", cut < -22 && std::fabs(keep) < 0.2, "%.1f dB at 40 Hz, %.2f dB at 200 Hz", cut, keep);
        }
        {   // gate
            MicParams p = flat(); p.gateOn = true;
            double worst = 0;
            for (double f : {100.0, 200.0, 1000.0, 3000.0, 8000.0}) worst = std::max(worst, std::fabs(gainAt(p, f, 0.3)));
            check("mic: open gate is flat", worst < 0.05, "worst error %.3f dB", worst);
            std::vector<float> q(48000);
            for (float& v : q) v = 0.0003f * nd(rng);
            double shut = analysis::rmsDb(run(p, q), 24000) - analysis::rmsDb(q, 24000);
            check("mic: shut gate takes off its range", std::fabs(shut + 18) < 1.0, "%.1f dB (range 18)", shut);
            std::vector<float> b(48000, 0.0f);                       // silence, then a word starts
            for (size_t i = 24000; i < b.size(); ++i) b[i] = float(0.3 * std::sin(2 * kPi * 1000 * double(i - 24000) / 48000.0));
            auto y = run(p, b);
            MicParams open = p; open.gateRangeDb = 0;                 // the same filters with nothing taken off
            auto ref = run(open, b);
            double ein = 0, eout = 0;
            for (size_t i = 24000; i < 24048; ++i) { ein += double(ref[i + size_t(lat)]) * ref[i + size_t(lat)]; eout += double(y[i + size_t(lat)]) * y[i + size_t(lat)]; }
            check("mic: gate does not clip the start of a word", std::fabs(10 * std::log10(eout / ein)) < 0.5, "first millisecond %.2f dB", 10 * std::log10(eout / ein));
            auto hum = sine(48000, 60, 0.1, 1.0);                     // a table bump: plenty of low, nothing else
            double slave = analysis::rmsDb(run(p, hum), 24000) - analysis::rmsDb(hum, 24000);
            p.gateMode[0] = 1;
            double alone = analysis::rmsDb(run(p, hum), 24000) - analysis::rmsDb(hum, 24000);
            check("mic: a slave low band does not open the gate", slave < -15 && std::fabs(alone) < 0.3, "slave %.1f dB, alone %.2f dB", slave, alone);
        }
        {   // de-esser
            MicParams p = flat(); p.deessOn = true;
            std::vector<float> x(48000);
            for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.03 * std::sin(2 * kPi * 300 * double(i) / 48000.0) + 0.2 * std::sin(2 * kPi * 7000 * double(i) / 48000.0));
            MicMeters m;
            auto y = run(p, x, &m);
            double ess = linToDb(std::abs(analysis::tone(y, 48000, 7000, 24000)) / 0.2), body = linToDb(std::abs(analysis::tone(y, 48000, 300, 24000)) / 0.03);
            check("mic: de-esser takes down an \"s\"", ess < -6 && ess > -8.5 && std::fabs(body) < 0.3, "7 kHz %.1f dB, 300 Hz %.2f dB", ess, body);
            check("mic: de-esser finds where the \"s\" is", std::fabs(m.deessHz - 7000) < 400, "%.0f Hz", m.deessHz);
            for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.2 * std::sin(2 * kPi * 300 * double(i) / 48000.0) + 0.1 * std::sin(2 * kPi * 1500 * double(i) / 48000.0));
            run(p, x, &m);
            check("mic: de-esser leaves a vowel alone", m.deessGr < 0.1, "%.2f dB", m.deessGr);
        }
        {   // leveller, compressor, limiter
            MicParams p = flat(); p.lev.enabled = true;
            MicMeters m;
            run(p, sine(48000, 1000, 0.02, 20.0), &m);               // -37 dB RMS, target -22
            double up = m.levGainDb;
            run(p, sine(48000, 1000, 0.5, 20.0), &m);                // -9 dB RMS
            check("mic: leveller brings voices to one level", std::fabs(up - 9) < 0.3 && std::fabs(m.levGainDb + 12) < 0.3, "quiet %+.1f dB, loud %+.1f dB", up, m.levGainDb);
            p = flat(); p.dynOn = true;
            double g = gainAt(p, 1000, 0.5);                          // -6 dBFS into -24 at 3:1 = 12 dB off
            check("mic: compressor ratio", std::fabs(g + 11.3) < 1.0, "%.1f dB (about -12 less attack and release ripple)", g);
            {   // a pause after a loud word: with the hold the gain stays, without it the gain comes back
                std::vector<float> w(96000);
                for (size_t i = 0; i < w.size(); ++i) w[i] = float((i < 48000 ? 0.5 : 0.001) * std::sin(2 * kPi * 1000 * double(i) / 48000.0));
                auto tail = [&](double holdDb) {
                    MicParams q = flat(); q.dynOn = true; q.dynHoldDb = holdDb;
                    auto y = run(q, w);
                    double e = 0;
                    for (size_t i = 84000; i < 96000; ++i) e += double(y[i]) * y[i];
                    return linToDb(std::sqrt(e / 12000.0) * std::sqrt(2.0) / 0.001);
                };
                double held = tail(-50), freed = tail(-80);
                check("mic: compressor holds its gain in a pause", held < -7 && freed > -1, "held %.1f dB, not held %.1f dB", held, freed);
            }
            p = flat(); p.limOn = true; p.gainDb = 20;
            std::vector<float> x(96000);
            for (float& v : x) v = 0.2f * nd(rng);
            double pk = linToDb(analysis::peak(run(p, x)));
            check("mic: limiter ceiling (-3 dBFS)", pk <= -2.999, "peak %.3f dBFS", pk);
        }
        {   // four together
            MicBankParams bp;
            for (MicParams& m : bp.mic) m = flat();
            bp.mic[0].lead = true; bp.mic[1].duckDb = 12; bp.autoMix = false; bp.prioHoldMs = 100; bp.prioReleaseMs = 100;
            MicBank bank;
            bank.update(bp);
            auto t = sine(48000, 500, 0.1, 3.0);
            std::vector<float> lead(t.size(), 0.0f), out[kMics], mix, got;
            for (size_t i = 48000; i < 96000; ++i) lead[i] = t[i];    // the lead talks during the second second
            for (size_t i = 0; i < t.size(); i += 480) {
                const float* in[kMics] = {lead.data() + i, t.data() + i, nullptr, nullptr};
                bank.process(in, 480, out, mix);
                got.insert(got.end(), out[1].begin(), out[1].end());
            }
            auto lvl = [&](size_t a, size_t b) { double s = 0; for (size_t i = a; i < b; ++i) s += double(got[i]) * got[i]; return 10 * std::log10(s / double(b - a)) - (-23.01); };
            check("mic: a lead voice turns the others down", std::fabs(lvl(24000, 43200)) < 0.1 && std::fabs(lvl(72000, 91200) + 12) < 0.3 && std::fabs(lvl(134400, 144000)) < 0.3,
                  "before %.2f dB, under the lead %.1f dB", lvl(24000, 43200), lvl(72000, 91200));

            bp = MicBankParams();
            for (MicParams& m : bp.mic) m = flat();
            MicBank share;
            share.update(bp);
            std::vector<float> all;
            for (size_t i = 0; i < 96000; i += 480) {
                const float* in[kMics] = {t.data() + i, t.data() + i, t.data() + i, nullptr};
                share.process(in, 480, out, mix);
                all.insert(all.end(), mix.begin(), mix.end());
            }
            double one = analysis::rmsDb(all, 48000) + 23.01;
            check("mic: shared mix stays at one microphone's level", std::fabs(one) < 0.2, "three open: %+.2f dB", one);
            bp.autoMix = false;
            for (MicParams& m : bp.mic) m.gainDb = 20;
            MicBank hot;
            hot.update(bp);
            double pk = 0;
            for (size_t i = 0; i < 96000; i += 480) {
                const float* in[kMics] = {t.data() + i, t.data() + i, t.data() + i, t.data() + i};
                hot.process(in, 480, out, mix);
                for (float v : mix) pk = std::max(pk, double(std::fabs(v)));
            }
            check("mic: the mix cannot overload", linToDb(pk) <= -2.999, "peak %.3f dBFS", linToDb(pk));
        }
        {   // settings by name
            MicBankParams a;
            a.name[1] = "Pete";
            int n = loadMicText(a, "mic2.gate.range=30\nmic2.eq1.3.freq=4200\nmic3.lead=1\nmics.autoMix=0\nmic9.gain=3\nmic1.nothing=1\n");
            MicBankParams b;
            loadMicText(b, dumpMics(a));
            bool ok = n == 4 && b.mic[1].gateRangeDb == 30 && b.mic[1].eq1[2].freqHz == 4200 && b.mic[2].lead && !b.autoMix && b.name[1] == "Pete" && dumpMics(a) == dumpMics(b);
            check("mic: settings round trip by name", ok, "%.0f applied", double(n));
            MicParams v = a.mic[2];
            v.gateRangeDb = 40;
            int bad = 0;
            for (const auto& f : micFactoryPresets()) {
                int lines = 0;
                for (char c : f.second) if (c == '\n') ++lines;
                MicParams t;
                if (loadMicPreset(t, f.second) != lines) ++bad;
            }
            loadMicPreset(v, "gate.range=22\nlead=0\n");
            check("mic: a voice preset leaves the desk set-up alone", v.lead && v.gateRangeDb == 22 && bad == 0, "%.0f factory presets with a bad line", double(bad));
        }
    }

    {   // audible distortion judge (audible.h), on a music-like test signal
        std::mt19937 rng(7);
        std::normal_distribution<double> nd;
        const double fs = 48000;
        const size_t n = size_t(fs * 30);
        std::vector<float> x(n);
        double nz = 0, env = 0;
        for (size_t i = 0; i < n; ++i) {
            double t = double(i) / fs;
            double chord = 0;
            const double notes[4] = {220.0, 277.2, 329.6, 440.0};
            for (int k = 0; k < 4; ++k)
                for (int h = 1; h <= 6; ++h) chord += std::sin(2 * kPi * notes[k] * h * t * (1 + 0.002 * std::sin(t))) / (h * h);
            nz = 0.97 * nz + 0.03 * nd(rng);
            env = 0.5 + 0.4 * std::sin(2 * kPi * 0.7 * t);
            x[i] = float(0.08 * env * chord + 0.05 * nz);
        }
        double pk = analysis::peak(x);
        auto clipped = [&](double db) {
            std::vector<float> y(x);
            float lim = float(pk * std::pow(10.0, -db / 20.0));
            for (auto& v : y) v = std::clamp(v, -lim, lim);
            return y;
        };
        audible::Judge j(fs, 16000.0);
        const size_t settle = size_t(fs * 2);
        audible::Result same = j.judge(x, x, settle);
        check("audible: identical audio is clean", same.audiblePct == 0, "%.1f %% of frames", same.audiblePct);
        std::vector<float> ride(n + 300, 0.f);
        for (size_t i = 0; i < n; ++i) ride[i + 300] = x[i] * float(0.5 + 0.3 * std::sin(2 * kPi * 0.5 * double(i) / fs));
        audible::Result r = j.judge(x, ride, settle);
        check("audible: delay and gain riding are not distortion", r.audiblePct < 0.5 && r.lag == 300, "%.1f %%, delay %.0f", r.audiblePct, double(r.lag));
        {   // a pause in the middle of the programme, where the delay used to be looked for
            std::vector<float> gap(x), gy(n + 300, 0.f);
            for (size_t i = n / 2 - size_t(fs * 4); i < n / 2 + size_t(fs * 4); ++i) gap[i] = 0.f;
            for (size_t i = 0; i < n; ++i) gy[i + 300] = gap[i];
            audible::Result g = j.judge(gap, gy, settle);
            check("audible: the delay is found across a pause", g.lag == 300 && g.audiblePct < 0.5, "delay %.0f, %.1f %%", double(g.lag), g.audiblePct);
        }
        double a3 = j.judge(x, clipped(3), settle).audiblePct, a9 = j.judge(x, clipped(9), settle).audiblePct;
        check("audible: harder clipping is more audible", a9 > a3 + 10 && a9 > 20, "3 dB %.1f %%, 9 dB %.1f %%", a3, a9);
        // the processor with nothing moving (no AGC, level far under every threshold) is linear
        Params p;
        p.agc.enabled = false;
        p.mbagc.enabled = false;
        Processor proc(p);
        Output out;
        std::vector<float> lo(x);
        for (auto& v : lo) v *= 0.05f;
        for (size_t i = 0; i < n; i += 4800) proc.process(&lo[i], &lo[i], std::min<size_t>(4800, n - i), out);
        audible::Result lin = j.judge(lo, out.streamL, settle);
        check("audible: a linear pass through the processor is clean", lin.audiblePct < 2.0, "%.1f %% of frames", lin.audiblePct);
        {   // the phase rotator alone, judged against the reference the tools use
            std::vector<float> rl(lo), rr(lo), yl(lo), yr(lo);
            audible::reference(p, false, rl, rr);
            PhaseRotator rot;
            rot.setup(fs, p.rotator);
            for (auto& v : yl) v = float(rot.process(v));
            audible::Result ph = j.judge(rl, yl, settle);
            check("audible: phase rotation is not distortion", p.rotator.enabled && ph.audiblePct == 0, "%.1f %% of frames", ph.audiblePct);
            audible::Result lin2 = j.judge(rl, out.streamL, settle);
            check("audible: a linear pass is as clean against the rotated reference", lin2.audiblePct <= lin.audiblePct, "%.1f %%, bare input %.1f %%", lin2.audiblePct, lin.audiblePct);
        }

        // the live judge (clipwatch.h) on the same pairs
        auto live = [&](const std::vector<float>& y) {
            ClipWatch w(fs, 15000.0);
            long jd = 0, au = 0;
            for (size_t i = settle; i < n; ++i)
                if (w.push(x[i], x[i], y[i], y[i]) && w.judged()) { ++jd; if (w.audible()) ++au; }
            return jd ? 100.0 * double(au) / double(jd) : -1.0;
        };
        check("clip watch: identical audio is clean", live(x) == 0, "%.1f %% of frames", live(x));
        double l3 = live(clipped(3)), l9 = live(clipped(9));
        check("clip watch: harder clipping is more audible", l9 > l3 + 10 && l9 > 20, "3 dB %.1f %%, 9 dB %.1f %%", l3, l9);

        // adaptive drive: holds still with nothing to clip, comes down when the clipper is heard
        auto runFm = [&](bool adapt, float level, double driveDb) {
            Params q;
            q.fmDriveDb = driveDb;
            q.clipAdapt.enabled = adapt;
            Processor pq(q);
            pq.setActive(true, false, false);
            Output o;
            std::vector<float> in(x);
            for (auto& v : in) v *= level;
            for (size_t i = 0; i < n; i += 4800) { o.clear(); pq.process(&in[i], &in[i], std::min<size_t>(4800, n - i), o); }
            return pq.meters();
        };
        Meters quiet = runFm(true, 0.05f, 3.0);
        check("adaptive drive: no rise while the clipper has nothing to do", quiet.fmAdaptMaxDb == 0 && quiet.fmAudiblePct == 0,
              "%+.1f dB, %.1f %% audible", quiet.fmAdaptMaxDb, quiet.fmAudiblePct);
        Meters hot = runFm(false, 1.0f, 12.0), held = runFm(true, 1.0f, 12.0);
        check("adaptive drive: comes down when the clipper is heard", held.fmAdaptDb < -1 && held.fmAudiblePct < hot.fmAudiblePct,
              "%+.1f dB", held.fmAdaptDb);
        check("adaptive drive: less audible than fixed drive", held.fmAudiblePct < hot.fmAudiblePct,
              "fixed %.1f %%, adaptive %.1f %%", hot.fmAudiblePct, held.fmAudiblePct);
        {   // a loud song cuts the drive; a quieter one after it gets the drive back
            Params q;
            q.agc.enabled = false;
            q.mbagc.enabled = false;
            q.fmDriveDb = 12.0;
            q.clipAdapt.enabled = true;
            Processor pq(q);
            pq.setActive(true, false, false);
            Output o;
            std::vector<float> in(x);
            for (size_t i = 0; i < n; i += 4800) { o.clear(); pq.process(&in[i], &in[i], std::min<size_t>(4800, n - i), o); }
            double cut = pq.meters().fmAdaptDb;
            for (auto& v : in) v *= 0.1f;
            for (int rep = 0; rep < 3; ++rep)
                for (size_t i = 0; i < n; i += 4800) { o.clear(); pq.process(&in[i], &in[i], std::min<size_t>(4800, n - i), o); }
            double after = pq.meters().fmAdaptDb;
            check("adaptive drive: a cut comes back once nothing is heard", cut < -2 && after > cut + 2 && after <= 0,
                  "%+.1f dB after the loud part, %+.1f dB after 90 s of a quieter one", cut, after);
        }
    }

    {   // downward expander
        ExpanderParams ep; ep.enabled = true; ep.thresholdDb = -50; ep.ratio = 2; ep.rangeDb = 12; ep.releaseMs = 100;
        auto run = [&](double amp) {
            Expander e; e.setup(48000, ep);
            auto x = sine(48000, 1000, amp, 2.0);
            std::vector<float> y(x.size());
            for (size_t i = 0; i < x.size(); ++i) { double l = x[i], r = x[i]; e.process(l, r); y[i] = float(l); }
            return linToDb(std::abs(analysis::tone(y, 48000, 1000, 48000)) / amp);
        };
        double loud = run(dbToLin(-30)), low = run(dbToLin(-58)), floor_ = run(dbToLin(-80));
        check("expander: programme is left alone", std::fabs(loud) < 0.05, "%.2f dB at -30 dBFS", loud);
        check("expander: turns down what is under the threshold", std::fabs(low + 8) < 1.0 && std::fabs(floor_ + 12) < 0.3,
              "%.1f dB at -58 dBFS, %.1f dB at -80", low, floor_);
        Params q; q.expander = ep; q.expander.enabled = false;
        ep.enabled = false;
        check("expander: off is off", std::fabs(run(dbToLin(-70))) < 1e-6, "%.3f dB", run(dbToLin(-70)));
    }
    {   // equaliser
        EqParams ep; ep.enabled = true; ep.mid2Hz = 1000; ep.mid2Db = 6; ep.mid2Q = 1; ep.lowHz = 100; ep.lowDb = -4; ep.highHz = 8000; ep.highDb = 3;
        auto at = [&](double f, const EqParams& e) {
            Eq4 q; q.setup(48000, e);
            auto x = sine(48000, f, 0.25, 1.0);
            std::vector<float> y(x.size());
            for (size_t i = 0; i < x.size(); ++i) y[i] = float(q.process(x[i]));
            return linToDb(std::abs(analysis::tone(y, 48000, f, 24000)) / 0.25);
        };
        double bell = at(1000, ep), lo = at(30, ep), hi = at(16000, ep), between = at(300, ep);
        check("equaliser: bell, low shelf and high shelf", std::fabs(bell - 6) < 0.3 && std::fabs(lo + 4) < 0.4 && std::fabs(hi - 3) < 0.4,
              "1 kHz %+.1f dB, 30 Hz %+.1f dB (16 kHz %+.1f)", bell, lo);
        (void)hi;
        check("equaliser: the rest is left alone", std::fabs(between) < 1.2, "300 Hz %+.2f dB", between);
        ep.enabled = false;
        check("equaliser: off is off", std::fabs(at(1000, ep)) < 1e-6, "%.3f dB", at(1000, ep));
    }
    {   // bass clipper
        BassClipParams bp; bp.enabled = true; bp.splitHz = 150; bp.levelDb = 0;
        const double fs = 48000, t = 0.5;
        auto run = [&](double bassAmp, double& bassPk, double& hiDb, double& buzzDb) {
            BassClipper b; b.setup(fs, bp);
            auto lo = sine(fs, 60, bassAmp, 2.0), hi = sine(fs, 3000, 0.2, 2.0);
            std::vector<float> y(lo.size()), yb(lo.size());
            BassClipper only; only.setup(fs, bp);
            for (size_t i = 0; i < lo.size(); ++i) {
                double v = lo[i] + hi[i]; b.process(v, t); y[i] = float(v);
                double w = lo[i]; only.process(w, t); yb[i] = float(w);
            }
            bassPk = analysis::peak(yb, 48000);
            hiDb = linToDb(std::abs(analysis::tone(y, fs, 3000, 48000)) / 0.2);
            buzzDb = linToDb(std::abs(analysis::tone(yb, fs, 60 * 21, 48000)) / (std::abs(analysis::tone(yb, fs, 60, 48000)) + 1e-12));
        };
        double pk, hiDb, buzz;
        run(1.0, pk, hiDb, buzz);
        check("bass clipper: holds the bass within 1 dB of its level", pk < t * 1.13 && pk > t * 0.9, "peak %.3f for a level of %.2f, 6 dB over", pk, t);
        check("bass clipper: what rides on the bass is untouched", std::fabs(hiDb) < 0.1, "3 kHz %+.3f dB", hiDb);
        check("bass clipper: the buzz of the clipping is filtered off", buzz < -50, "21st harmonic %.0f dB under the bass", buzz);
        run(0.3, pk, hiDb, buzz);
        check("bass clipper: bass under its level passes whole", std::fabs(pk - 0.3) < 0.003, "peak %.4f", pk);
    }
    {   // HF limiter
        const double fs = kMpxRate;
        HfLimitParams hp; hp.enabled = true; hp.allowDb = 0; hp.releaseMs = 50;
        auto run = [&](double f1, double a1, double f2, double a2, double& prePk, double& d1, double& d2, double& red) {
            HfLimiter h; h.setup(fs, 50, 1.0, hp);
            PreEmphasis pe; pe.setup(fs, 50);
            auto x1 = sine(fs, f1, a1, 1.0), x2 = sine(fs, f2, a2, 1.0);
            std::vector<float> y(x1.size()), py(x1.size());
            for (size_t i = 0; i < y.size(); ++i) { float l = x1[i] + x2[i], r = l; h.process(l, r); y[i] = l; py[i] = pe.pre(l); }
            prePk = analysis::peak(py, size_t(fs / 2));
            d1 = linToDb(std::abs(analysis::tone(y, fs, f1, size_t(fs / 2))) / a1);
            d2 = a2 > 0 ? linToDb(std::abs(analysis::tone(y, fs, f2, size_t(fs / 2))) / a2) : 0;
            red = h.takeReductionDb();
        };
        double pk, d1, d2, red;
        run(400, 0.9, 10000, 0.0, pk, d1, d2, red);
        check("HF limiter: leaves alone what fits", std::fabs(d1) < 0.01 && red < 0.01, "400 Hz %+.3f dB, took off %.2f dB", d1, red);
        run(400, 0.4, 10000, 0.4, pk, d1, d2, red);
        check("HF limiter: bright peaks stay at the clipper's level", pk < 1.03, "pre-emphasised peak %.3f (%.2f without it)", pk, 0.4 * 1.004 + 0.4 * 3.296);
        check("HF limiter: only the highs come down", std::fabs(d1) < 0.15 && d2 < -3, "400 Hz %+.2f dB, 10 kHz %+.1f dB", d1, d2);
        run(60, 1.4, 8000, 0.02, pk, d1, d2, red);
        check("HF limiter: a bass peak over the clipper's level does not take the highs away", d2 > -0.5, "8 kHz %+.2f dB under 60 Hz at 1.4", d2);
        {   // steady bright noise: what it takes off must hold still, not follow every peak
            HfLimitParams sp; sp.enabled = true; sp.allowDb = 2; sp.releaseMs = 15;
            HfLimiter h; h.setup(fs, 50, 1.0, sp);
            std::mt19937 rng(5); std::normal_distribution<double> nd;
            double z = 0, prev = 0, lo = 99, hi = 0;
            const int blk = int(fs / 100);
            for (int b = 0; b < 300; ++b) {
                for (int i = 0; i < blk; ++i) {
                    double w = nd(rng); z = 0.9 * z + 0.1 * (w - prev); prev = w;      // 192 kHz noise, tilted up, kept under 15 kHz-ish
                    float l = float(0.9 * z), r = l; h.process(l, r);
                }
                double d = h.takeReductionDb();
                if (b >= 150) { lo = std::min(lo, d); hi = std::max(hi, d); }
            }
            check("HF limiter: holds still on a steady bright sound", hi > 1 && hi - lo < 2.0, "took off %.1f to %.1f dB at 10 kHz", lo, hi);
        }
        hp.enabled = false;
        run(400, 0.4, 10000, 0.4, pk, d1, d2, red);
        check("HF limiter: off is off", std::fabs(d2) < 0.01 && red < 0.01, "10 kHz %+.3f dB", d2);
    }
    {   // the HF limiter in the chain: a bright programme reaches the clipper less far over its level
        std::mt19937 rng(11);
        std::normal_distribution<double> nd;
        const double fs = 48000;
        const size_t n = size_t(fs * 20);
        std::vector<float> x(n);
        double hpz = 0, prev = 0;
        for (size_t i = 0; i < n; ++i) {
            double t = double(i) / fs, w = nd(rng);
            hpz = 0.6 * hpz + 0.4 * (w - prev); prev = w;                 // hiss, tilted up: cymbals
            double burst = std::fmod(t, 0.5) < 0.12 ? 1.0 : 0.15;
            x[i] = float(0.25 * std::sin(2 * kPi * 220 * t) + 0.12 * std::sin(2 * kPi * 880 * t) + 0.35 * burst * hpz);
        }
        auto runFm = [&](bool hf) {
            Params q;
            q.hfLimit.enabled = hf;
            Processor pq(q);
            pq.setActive(true, false, false);
            Output o;
            for (size_t i = 0; i < n; i += 4800) { o.clear(); pq.process(&x[i], &x[i], std::min<size_t>(4800, n - i), o); }
            return pq.meters();
        };
        Meters off = runFm(false), on = runFm(true);
        check("HF limiter: the clipper has less to do on bright audio", on.clipFraction < 0.95 * off.clipFraction && on.hfLimitMaxDb > 1,
              "clipped %.2f %% -> %.2f %%", 100 * off.clipFraction, 100 * on.clipFraction);
        check("HF limiter: loudness is kept", std::fabs(on.loudness[kChainFm] - off.loudness[kChainFm]) < 1.5,
              "%.1f -> %.1f LUFS", off.loudness[kChainFm], on.loudness[kChainFm]);
    }
    {   // the new settings go through the preset text
        Params a;
        int nset = loadText(a, "expander.enabled=1\nexpander.threshold=-55\nfm.eq.enabled=1\nfm.eq.low.gain=3\nstream.eq.mid2.freq=4000\nfm.bassClip=1\nfm.bassClipLevel=-4\nfm.hfLimit=1\nfm.hfLimitAllow=1.5\n");
        Params b;
        loadText(b, dumpPreset(a));
        bool ok = nset == 9 && b.expander.enabled && b.expander.thresholdDb == -55 && b.chain[kChainFm].eq.enabled && b.chain[kChainFm].eq.lowDb == 3 &&
                  b.chain[kChainStream].eq.mid2Hz == 4000 && !b.chain[kChainDab].eq.enabled && b.bassClip.enabled && b.bassClip.levelDb == -4 && b.hfLimit.enabled && b.hfLimit.allowDb == 1.5;
        check("new stages: settings round trip by name", ok, "%.0f applied", double(nset));
    }

    {   // stereo tools
        auto run = [&](const StereoParams& sp, double f, double& side, double& mid) {
            StereoTool t; t.setup(48000, sp);
            auto x = sine(48000, f, 0.3, 1.0);
            std::vector<float> ys(x.size()), ym(x.size());
            for (size_t i = 0; i < x.size(); ++i) { double l = x[i], r = 0; t.process(l, r); ys[i] = float(l - r); ym[i] = float(l + r); }
            side = linToDb(std::abs(analysis::tone(ys, 48000, f, 24000)) / 0.3);
            mid = linToDb(std::abs(analysis::tone(ym, 48000, f, 24000)) / 0.3);
        };
        StereoParams sp; double side, mid;
        run(sp, 1000, side, mid);
        check("stereo: 100 % and no mono bass is untouched", std::fabs(side) < 1e-6 && std::fabs(mid) < 1e-6, "difference %+.3f dB, sum %+.3f dB", side, mid);
        sp.widthPct = 150; run(sp, 1000, side, mid);
        check("stereo: width scales the difference only", std::fabs(side - 3.52) < 0.05 && std::fabs(mid) < 1e-6, "difference %+.2f dB, sum %+.2f dB", side, mid);
        sp.widthPct = 0; run(sp, 1000, side, mid);
        check("stereo: 0 % is mono", side < -100, "difference %.0f dB", side);
        sp.widthPct = 100; sp.monoBassHz = 120;
        double lo, hi; run(sp, 40, lo, mid); run(sp, 1000, hi, mid);
        check("stereo: mono bass takes the difference out of the lows", lo < -18 && std::fabs(hi) < 0.1, "40 Hz %.1f dB, 1 kHz %+.2f dB", lo, hi);
    }
    {   // bass enhancement
        BassEnhParams bp; bp.enabled = true; bp.freqHz = 90; bp.amountDb = -12;
        auto run = [&](double f, double amp, double& h2, double& h3, double& fund) {
            BassEnhancer b; b.setup(48000, bp);
            auto x = sine(48000, f, amp, 2.0);
            std::vector<float> y(x.size());
            for (size_t i = 0; i < x.size(); ++i) { double l = x[i], r = x[i]; b.process(l, r); y[i] = float(l); }
            double a1 = std::abs(analysis::tone(y, 48000, f, 48000));
            fund = linToDb(a1 / amp);
            h2 = linToDb(std::abs(analysis::tone(y, 48000, 2 * f, 48000)) / amp);
            h3 = linToDb(std::abs(analysis::tone(y, 48000, 3 * f, 48000)) / amp);
        };
        double h2, h3, fund, q2, q3, qf;
        run(50, 0.3, h2, h3, fund);
        check("bass enhancement: adds harmonics of a low note", h2 > -24 && h2 < -8 && h3 > -34 && std::fabs(fund) < 0.5, "2nd %.1f dB, 3rd %.1f dB under the note", h2, h3);
        run(50, 0.03, q2, q3, qf);
        check("bass enhancement: harmonics follow the level of the bass", std::fabs(q2 - h2) < 0.5 && std::fabs(q3 - h3) < 0.5, "20 dB quieter: 2nd %.1f dB, 3rd %.1f dB", q2, q3);
        {   // one note gives its second and third harmonic and nothing else; two notes add nothing louder than their harmonics
            bp.amountDb = -18;
            BassEnhancer b; b.setup(48000, bp);
            auto x = sine(48000, 55, 0.3, 3.0);
            std::vector<float> add(x.size());
            for (size_t i = 0; i < x.size(); ++i) { double l = x[i], r = x[i]; b.process(l, r); add[i] = float(l - x[i]); }
            auto lev = [&](const std::vector<float>& y, double f, double ref) { return linToDb(std::abs(analysis::tone(y, 48000, f, 48000)) / ref + 1e-12); };
            double a1 = lev(add, 55, 0.3), a2 = lev(add, 110, 0.3), a3 = lev(add, 165, 0.3), a4 = lev(add, 220, 0.3), a5 = lev(add, 275, 0.3);
            check("bass enhancement: second and third harmonic only", std::fabs(a2 + 20) < 3 && std::fabs(a3 + 26) < 3 && a1 < -40 && a4 < -60 && a5 < -60, "2nd %.1f dB under the note, loudest other tone %.0f dB", a2, std::max(a1, std::max(a4, a5)));
            BassEnhancer b2; b2.setup(48000, bp);
            std::vector<float> add2(x.size());
            auto y = sine(48000, 82, 0.2, 3.0);
            double worst = -200;
            for (size_t i = 0; i < x.size(); ++i) { double v = x[i] * (0.2 / 0.3) + y[i]; double l = v, r = v; b2.process(l, r); add2[i] = float(l - v); }
            for (double f : {27.0, 137.0, 192.0, 219.0, 246.0, 274.0, 301.0}) worst = std::max(worst, lev(add2, f, 0.2));
            check("bass enhancement: two notes make nothing louder than a harmonic", worst < -20, "loudest other tone %.1f dB under the notes (the first version: -14)", worst);
            bp.amountDb = -12;
        }
        run(1000, 0.3, h2, h3, fund);
        check("bass enhancement: leaves the rest alone", h2 < -70 && h3 < -70 && std::fabs(fund) < 0.01, "1 kHz: 2nd %.0f dB, 3rd %.0f dB", h2, h3);
    }
    {   // codec filters
        CodecParams cp; cp.enabled = true; cp.lowpassHz = 13000; cp.sideLowpassHz = 8000;
        auto run = [&](const CodecParams& c, double f, bool oneSide, double& sum, double& side) {
            CodecFilter cf; cf.setup(48000, c);
            auto x = sine(48000, f, 0.3, 1.0);
            std::vector<float> ys(x.size()), ym(x.size());
            for (size_t i = 0; i < x.size(); ++i) { double l = x[i], r = oneSide ? 0 : x[i]; cf.process(l, r); ys[i] = float(l - r); ym[i] = float(l + r); }
            sum = linToDb(std::abs(analysis::tone(ym, 48000, f, 24000)) / (oneSide ? 0.3 : 0.6));
            side = linToDb(std::abs(analysis::tone(ys, 48000, f, 24000)) / 0.3 + 1e-12);
        };
        double sum, side, s2, d2, s3, d3;
        run(cp, 1000, true, sum, side); run(cp, 16000, false, s2, d2); run(cp, 11500, true, s3, d3);
        check("codec: low-pass is flat below and steep above", std::fabs(sum) < 0.05 && s2 < -12, "1 kHz %+.2f dB, 16 kHz %.0f dB", sum, s2);
        check("codec: the highs go to mono, the rest stays stereo", std::fabs(side) < 0.1 && d3 < -11 && s3 > -3.5, "difference at 1 kHz %+.2f dB, at 11.5 kHz %.1f dB", side, d3);
        cp.enabled = false; run(cp, 16000, true, sum, side);
        check("codec: off is off", std::fabs(sum) < 1e-6 && std::fabs(side) < 1e-6, "%.3f dB", sum);
    }
    {   // output delay, presenter monitor, correlation meter
        Params q;
        q.station.delayMs[kChainDab] = 250;
        Processor pq(q);
        Output o;
        auto x = sine(48000, 440, 0.2, 3.0);
        std::vector<float> xr(x.size());
        for (size_t i = 0; i < x.size(); ++i) xr[i] = -x[i];
        for (size_t i = 0; i < x.size(); i += 4800) pq.process(&x[i], &x[i], 4800, o);
        size_t firstDab = 0, firstStream = 0;
        while (firstDab < o.dabL.size() && std::fabs(o.dabL[firstDab]) < 1e-4f) ++firstDab;
        while (firstStream < o.streamL.size() && std::fabs(o.streamL[firstStream]) < 1e-4f) ++firstStream;
        check("delay: an output is held back by what is set", std::fabs(double(firstDab) - double(firstStream) - 12000) <= 2, "%.1f ms later than the undelayed one", (double(firstDab) - double(firstStream)) / 48.0);
        size_t firstCue = 0;
        while (firstCue < o.cueL.size() && std::fabs(o.cueL[firstCue]) < 1e-4f) ++firstCue;
        double cuePk = analysis::peak(o.cueL, 48000);
        check("presenter monitor: there at once, and under full level", firstCue < 48 && cuePk > 0.05 && cuePk < 0.9, "after %.2f ms, peak %.2f", firstCue / 48.0, cuePk);
        double monoCorr = pq.blockMeters().corr[kChainStream];
        Processor p2(q);
        Output o2;
        for (size_t i = 0; i < x.size(); i += 4800) p2.process(&x[i], &xr[i], 4800, o2);
        check("stereo meter: +1 for mono, -1 for out of phase", monoCorr > 0.99 && p2.blockMeters().corr[kChainStream] < -0.99, "%+.2f and %+.2f", monoCorr, double(p2.blockMeters().corr[kChainStream]));
    }
    {   // RDS: alternative frequencies and RT+
        RdsEncoder e;
        e.setPi(0xC123); e.setPs("TEST FM "); e.setTp(true); e.setTa(true);
        e.setAf("96.7, 102.4 104.9");
        e.setRt("The Pogues - Fairytale of New York");
        e.setRtPlus(true);
        std::vector<int> afs; bool tp = true, ta = false, saw3a = false; int t1 = -1, s1 = 0, l1 = 0, t2 = -1, s2 = 0, l2 = 0, count = -1;
        for (int g = 0; g < 64; ++g) {
            uint16_t b[4]; e.nextGroup(b);
            int type = b[1] >> 11;
            tp = tp && ((b[1] >> 10) & 1);
            if (type == 0) {                                   // 0A
                ta = ta || ((b[1] >> 4) & 1);
                int hi = b[2] >> 8, lo = b[2] & 255;
                if (hi > 224 && hi < 250) { count = hi - 224; if (afs.empty()) afs.push_back(lo); }
                else if (!afs.empty() && int(afs.size()) < count) { afs.push_back(hi); if (lo != 205 && int(afs.size()) < count) afs.push_back(lo); }
            } else if (type == 6) {                            // 3A
                saw3a = b[3] == 0x4BD7 && (b[1] & 31) == 0x16;
            } else if (type == 22) {                           // 11A
                t1 = (b[1] & 7) << 3 | b[2] >> 13; s1 = (b[2] >> 7) & 63; l1 = (b[2] >> 1) & 63;
                t2 = (b[2] & 1) << 5 | b[3] >> 11; s2 = (b[3] >> 5) & 63; l2 = b[3] & 31;
            }
        }
        check("RDS: alternative frequencies are sent (method A)", count == 3 && afs.size() == 3 && afs[0] == 92 && afs[1] == 149 && afs[2] == 174, "%.0f frequencies, first code %.0f", double(count), afs.empty() ? -1.0 : double(afs[0]));
        check("RDS: TP and TA flags are sent", tp && ta, "TP %.0f TA %.0f", double(tp), double(ta));
        check("RDS: RT+ marks the artist and the title", saw3a && t1 == 4 && s1 == 0 && l1 == 9 && t2 == 1 && s2 == 13 && l2 == 20, "artist at %.0f, title at %.0f", double(s1), double(s2));
    }
    {   // UECP frames
        auto frame = [](std::vector<uint8_t> msg) {
            std::vector<uint8_t> body = {0x00, 0x00, 0x01, uint8_t(msg.size())};
            body.insert(body.end(), msg.begin(), msg.end());
            uint16_t crc = uecpCrc(body.data(), body.size());
            body.push_back(uint8_t(crc >> 8)); body.push_back(uint8_t(crc & 255));
            std::vector<uint8_t> f = {0xFE};
            for (uint8_t v : body) { if (v >= 0xFD) { f.push_back(0xFD); f.push_back(uint8_t(v - 0xFD)); } else f.push_back(v); }
            f.push_back(0xFF);
            return f;
        };
        std::vector<uint8_t> msg = {0x01, 0, 0, 0xC1, 0xFE,  0x02, 0, 0, 'A', 'I', 'R', 'P', 'R', 'O', 'C', '1',  0x03, 0, 0, 0x03,  0x07, 0, 0, 10};
        std::string rt = "Wham! - Last Christmas";
        msg.insert(msg.end(), {0x0A, 0, 0, uint8_t(rt.size() + 1), 0x01});
        msg.insert(msg.end(), rt.begin(), rt.end());
        std::vector<uint8_t> f = frame(msg);
        UecpUpdate u;
        bool ok = uecpParse(f.data(), f.size(), u);
        check("UECP: PI, PS, radiotext, PTY and TP/TA are read", ok && u.pi == 0xC1FE && u.ps == "AIRPROC1" && u.rt == rt && u.pty == 10 && u.tp == 1 && u.ta == 1, "%.0f messages", double(u.messages));
        check("UECP: CCITT check value", uecpCrc(reinterpret_cast<const uint8_t*>("123456789"), 9) == uint16_t(0x29B1 ^ 0xFFFF), "%04.0f", double(uecpCrc(reinterpret_cast<const uint8_t*>("123456789"), 9)));
        f[6] ^= 0x10;
        UecpUpdate bad;
        check("UECP: a damaged frame is refused", !uecpParse(f.data(), f.size(), bad) && bad.pi == -1, "%.0f messages", double(bad.messages));
    }
    {   // station settings stay out of presets and survive them
        Params a;
        int nset = loadText(a, "delay.fm=350\nrds.af=96.7,102.4\nrds.rtplus=1\nrds.tp=1\ncue.gain=3\nfm.stereo.width=120\ndab.codec.enabled=1\ndab.codec.lowpass=14000\nstream.bassEnh.enabled=1\n");
        std::string preset = dumpPreset(a), station = dumpStation(a);
        Params b;
        loadText(b, preset + station);
        bool ok = nset == 9 && preset.find("delay.") == std::string::npos && preset.find("rds.") == std::string::npos && preset.find("cue.") == std::string::npos &&
                  b.station.delayMs[kChainFm] == 350 && b.station.rdsAf == "96.7,102.4" && b.station.rdsRtPlus && b.station.rdsTp && b.station.cueGainDb == 3 &&
                  b.chain[kChainFm].stereo.widthPct == 120 && b.chain[kChainDab].codec.enabled && b.chain[kChainDab].codec.lowpassHz == 14000 && b.chain[kChainStream].bassEnh.enabled;
        check("station settings: kept apart from presets", ok, "%.0f applied", double(nset));
    }

    {   // test tones: level and frequency of each, and that the programme is replaced
        auto amp = [](const std::vector<float>& x, double f, double fs) {      // amplitude of the part of x at f
            double c = 0, q = 0;
            for (size_t i = 0; i < x.size(); ++i) { double w = 6.283185307179586 * f * double(i) / fs; c += x[i] * std::cos(w); q += x[i] * std::sin(w); }
            return 2.0 * std::sqrt(c * c + q * q) / double(x.size());
        };
        auto peak = [](const std::vector<float>& x) { double m = 0; for (float v : x) m = std::max(m, double(std::fabs(v))); return m; };
        std::vector<float> in(48000);
        for (size_t i = 0; i < in.size(); ++i) in[i] = float(0.5 * std::sin(6.283185307179586 * 3000.0 * double(i) / 48000.0));
        auto run = [&](int mode, Output& all) {
            Params p;
            p.station.tone = mode;
            Processor pr(p);
            Output o;
            all.clear();
            for (size_t i = 0; i < in.size(); i += 4800) {
                pr.process(&in[i], &in[i], 4800, o);
                all.streamL.insert(all.streamL.end(), o.streamL.begin(), o.streamL.end());
                all.streamR.insert(all.streamR.end(), o.streamR.begin(), o.streamR.end());
                all.dabL.insert(all.dabL.end(), o.dabL.begin(), o.dabL.end());
                all.mpx.insert(all.mpx.end(), o.mpx.begin(), o.mpx.end());
            }
        };
        Output o;
        run(1, o);
        double a1 = amp(o.streamL, 1000, 48000), d1 = amp(o.dabL, 1000, 48000), prog = amp(o.streamL, 3000, 48000);
        check("test tone: 1 kHz at -18 dBFS on the audio outputs", std::fabs(20 * std::log10(a1) + 18) < 0.05 && std::fabs(20 * std::log10(d1) + 18) < 0.05 && prog < 1e-4, "%.2f dBFS, programme left %.5f", 20 * std::log10(a1), prog);
        run(2, o);
        check("test tone: left only is silent on the right", std::fabs(20 * std::log10(amp(o.streamL, 1000, 48000)) + 18) < 0.05 && peak(o.streamR) == 0, "left %.2f dBFS, right peak %.4f", 20 * std::log10(amp(o.streamL, 1000, 48000)), peak(o.streamR));
        run(3, o);
        double m3 = amp(o.mpx, 400, 192000), pil3 = amp(o.mpx, 19000, 192000);
        check("test tone: FM 400 Hz is 100 % with no pilot", std::fabs(m3 - 1) < 0.002 && pil3 < 1e-3 && peak(o.mpx) <= 1.0001, "%.2f %%, pilot %.3f %%", 100 * m3, 100 * pil3);
        run(4, o);
        double pil4 = amp(o.mpx, 19000, 192000);
        check("test tone: pilot only at the pilot level", std::fabs(pil4 - 0.09) < 0.0005 && std::fabs(peak(o.mpx) - 0.09) < 0.001 && peak(o.streamL) == 0, "%.2f %%, peak %.2f %%", 100 * pil4, 100 * peak(o.mpx));
        run(5, o);
        // 31 187.3 Hz = 75 000 / 2.40483, the first zero of the Bessel function J0
        double m5 = amp(o.mpx, 31187.3, 192000);
        check("test tone: carrier-null tone is 75 kHz / 2.405 at 100 %", std::fabs(m5 - 1) < 0.002 && std::fabs(31187.3 - 75000.0 / 2.404826) < 0.1, "%.2f %%, %.1f Hz", 100 * m5, 75000.0 / 2.404826);
        run(0, o);
        check("test tone: off leaves the programme", amp(o.streamL, 3000, 48000) > 0.01 && amp(o.streamL, 1000, 48000) < 0.01, "3 kHz %.3f, 1 kHz %.4f", amp(o.streamL, 3000, 48000), amp(o.streamL, 1000, 48000));
        Params p;
        loadText(p, "tone=3\n");
        check("test tone: never saved", p.station.tone == 3 && dumpStation(p).find("tone") == std::string::npos && dumpPreset(p).find("tone") == std::string::npos, "%.0f", double(p.station.tone));
    }
    {   // every preset built into the program loads completely
        static const std::pair<const char*, const char*> shipped[] = {
#include "shipped_presets.inc"
            {nullptr, nullptr}};
        int n = 0, bad = 0;
        for (const auto* sp = shipped; sp->first; ++sp, ++n) {
            std::string text = sp->second;
            int lines = 0;
            for (size_t a = 0; a < text.size();) {
                size_t e = text.find('\n', a);
                if (e == std::string::npos) e = text.size();
                if (e > a && text[a] != '#' && text.find('=', a) < e) ++lines;
                a = e + 1;
            }
            Params p;
            int applied = loadText(p, text);
            if (applied != lines) { ++bad; std::printf("     %s: %d of %d lines applied\n", sp->first, applied, lines); }
        }
        check("shipped presets: every line of every preset is understood", n >= 6 && bad == 0, "%.0f presets, %.0f with a line not understood", double(n), double(bad));
    }

    {   // now playing read from a playout system's answer
        std::string t, e;
        bool ok = playout::read("azuracast", R"({"station":{"id":1,"shortcode":"nova"},"now_playing":{"sh_id":5,"song":{"id":"x","text":"Wham! - Last Christmas","artist":"Wham!","title":"Last Christmas – \"Pudding Mix\" 🎄"}},"live":{"is_live":false,"streamer_name":""}})", "nova", t, e);
        check("playout: AzuraCast artist and title, with escapes", ok && t == "Wham! - Last Christmas \xE2\x80\x93 \"Pudding Mix\" \xF0\x9F\x8E\x84", "%.0f bytes", double(t.size()));
        ok = playout::read("azuracast", R"({"code":404,"type":"NotFoundException","message":"Station not found.","success":false})", "x", t, e);
        check("playout: AzuraCast's own error is passed on", !ok && e.find("Station not found") != std::string::npos, "%.0f", double(e.size()));
        ok = playout::read("azuracast", "[{\"station\":{}}]", "", t, e);
        check("playout: AzuraCast list of all stations is refused", !ok && !e.empty(), "%.0f", double(e.size()));
        ok = playout::read("libretime", R"({"env":"production","schedulerTime":"2026-12-11 14:00:00","previous":null,"current":{"starts":"a","ends":"b","type":"track","name":"Simon &amp; Garfunkel - Mrs. Robinson","media_item_played":true,"metadata":{"id":3,"artist_name":"Simon &amp; Garfunkel","track_title":"Mrs. Robinson"},"record":"0"},"next":null})", "", t, e);
        check("playout: LibreTime track, web escapes undone", ok && t == "Simon & Garfunkel - Mrs. Robinson", "%.0f bytes", double(t.size()));
        ok = playout::read("libretime", R"({"env":"production","schedulerTime":"x","current":{"type":"track","name":" - Station Ident","metadata":{"artist_name":"","track_title":""}},"next":null})", "", t, e);
        bool ok2 = ok && t == "Station Ident";
        ok = playout::read("libretime", R"({"schedulerTime":"x","current":{"type":"livestream","name":"Breakfast - Live Stream"}})", "", t, e);
        ok2 = ok2 && ok && t == "Breakfast - Live Stream";
        ok = playout::read("libretime", R"({"station":{"env":"production"},"tracks":{"previous":null,"current":{"name":"A - B","metadata":{"artist_name":"A","track_title":"B"}},"next":null}})", "", t, e);
        check("playout: LibreTime no artist, live show, and the v2 layout", ok2 && ok && t == "A - B", "%.0f", double(t.size()));
        ok = playout::read("libretime", R"({"env":"production","schedulerTime":"x","previous":null,"current":null,"next":null})", "", t, e);
        ok2 = ok && t.empty();
        ok = playout::read("libretime", "You are not allowed to access this resource.", "", t, e);
        check("playout: LibreTime nothing playing is not an error; a closed API is", ok2 && !ok && e.find("public API") != std::string::npos, "%.0f", double(e.size()));
        const char* ice = R"({"icestats":{"admin":"a","host":"h","source":[{"listenurl":"http://h:8000/raw","server_name":"x","title":"Slade - Merry Xmas Everybody"},{"artist":"Mud","title":"Lonely This Christmas","listenurl":"http://h:8000/live.ogg"}]}})";
        ok = playout::read("icecast", ice, "raw", t, e);
        ok2 = ok && t == "Slade - Merry Xmas Everybody";
        ok = playout::read("icecast", ice, "/live.ogg", t, e);
        ok2 = ok2 && ok && t == "Mud - Lonely This Christmas";
        ok = playout::read("icecast", ice, "", t, e);
        ok2 = ok2 && !ok;
        ok = playout::read("icecast", ice, "/gone", t, e);
        ok2 = ok2 && !ok && e.find("/gone") != std::string::npos;
        ok = playout::read("icecast", R"({"icestats":{"source":{"listenurl":"http://h:8000/one","title":"Only"}}})", "", t, e);
        check("playout: Icecast mount picked from several, one alone needs no name", ok2 && ok && t == "Only", "%.0f", double(t.size()));
        ok = playout::read("text", "Kate Bush - December Will Be Magic Again\r\nsecond line\n", "", t, e);
        ok2 = ok && t == "Kate Bush - December Will Be Magic Again";
        ok = playout::read("text", "<html><body>404</body></html>", "", t, e);
        check("playout: one line of text; a web page is refused", ok2 && !ok, "%.0f", double(t.size()));
        std::string longT = std::string(62, 'a') + "\xC3\xA9\xC3\xA9";
        check("playout: a long title is cut without splitting a character", playout::tidy(longT) == std::string(62, 'a') + "\xC3\xA9" && playout::tidy("  a \t\n b  ") == "a b", "%.0f bytes", double(playout::tidy(longT).size()));
        check("playout: where each system is asked", playout::address("azuracast", "https://r.example.org/", "my station") == "https://r.example.org/api/nowplaying/my%20station" && playout::address("libretime", "http://lt", "") == "http://lt/api/live-info" &&
              playout::address("icecast", "http://h:8000", "/live") == "http://h:8000/status-json.xsl" && playout::address("text", "http://h/x?sid=1", "") == "http://h/x?sid=1", "%.0f", 4.0);
        playout::Json j;
        check("playout: broken data is refused, not half read", !playout::parseJson("{\"a\":[1,2", j) && !playout::parseJson("{\"a\":1} extra", j) && !playout::read("azuracast", "{\"now_playing\":{\"song\":", "x", t, e) && playout::parseJson(" {\"a\":[1,-2.5e3,true,null,{}]} ", j), "%.0f", 0.0);
    }

    {   // settings that are not numbers
        Params p, q;
        std::string before = dumpPreset(p) + dumpStation(p);
        int taken = 0;
        for (const char* v : {"nan", "NaN", "-nan", "nan(1)", "inf", "-inf", "INFINITY", "1e999", "", "abc"})
            for (const char* k : {"input.hpf", "agc.target", "fm.xover.2", "stream.target", "delay.fm", "cue.gain"}) taken += setParam(p, k, v) ? 1 : 0;
        check("settings: nan, inf and text are refused everywhere", taken == 0 && dumpPreset(p) + dumpStation(p) == before, "%.0f taken", double(taken));
        check("settings: a real number still goes in", setParam(q, "delay.fm", "250") && q.station.delayMs[kChainFm] == 250 && setParam(q, "agc.target", "-20.5") && setParam(q, "cue.gain", "1e1") && q.station.cueGainDb == 10, "%.0f", q.station.delayMs[kChainFm]);
        float fn, fi;
        uint32_t nb = 0x7FC00000u, ib = 0x7F800000u;
        std::memcpy(&fn, &nb, 4); std::memcpy(&fi, &ib, 4);
        check("settings: the bit test knows nan and inf", !finiteBits(fn) && !finiteBits(fi) && !finiteBits(double(fn)) && finiteBits(1.0f) && finiteBits(0.0) && finiteBits(-1e300), "%.0f", 0.0);
        // a bad sample in the input does not stay in the processing
        Processor pr(q);
        Output o;
        std::vector<float> x(4800);
        for (size_t i = 0; i < x.size(); ++i) x[i] = float(0.3 * std::sin(6.283185307179586 * 440.0 * double(i) / 48000.0));
        std::vector<float> bad = x;
        bad[100] = fn; bad[200] = fi;
        pr.process(bad.data(), bad.data(), 4800, o);
        bool clean = true;
        double level = 0;
        for (int b = 0; b < 30; ++b) {
            pr.process(x.data(), x.data(), 4800, o);
            for (const std::vector<float>* buf : {&o.streamL, &o.dabL, &o.monL, &o.mpx, &o.cueL}) if (!allFinite(buf->data(), buf->size())) clean = false;
            if (b == 29) for (float v : o.streamL) level = std::max(level, double(std::fabs(v)));
        }
        check("audio: a nan or inf sample in the input does not stick", clean && level > 0.01, "stream peak %.3f afterwards", level);
    }
    {   // helper programs on Windows
        using airproc::winQuote;
        check("windows: arguments are quoted so that none runs into the next",
              winQuote("plain") == "\"plain\"" && winQuote("C:\\AirProc\\web\\") == "\"C:\\AirProc\\web\\\\\"" && winQuote("{\"text\":\"a\"}") == "\"{\\\"text\\\":\\\"a\\\"}\"" &&
              winQuote("a\\\"b") == "\"a\\\\\\\"b\"" && winQuote("") == "\"\"" && winQuote("two words\\x") == "\"two words\\x\"", "%.0f", 0.0);
        check("playout: an address is logged without its password or key", playout::forLog("https://user:secret@radio.example.org/api/x?key=abc") == "https://radio.example.org/api/x?\xE2\x80\xA6" && playout::forLog("http://h:8000/status-json.xsl") == "http://h:8000/status-json.xsl", "%.0f", 0.0);
    }

    {   // RDS text from UTF-8
        check("rds text: accents come off, nothing else changes",
              rdsText("Beyonc\xC3\xA9 - D\xC3\xA9j\xC3\xA0 Vu") == "Beyonce - Deja Vu" && rdsText("K\xC3\xB6ln Stra\xC3\x9F" "e") == "Koln Strasse" && rdsText("plain ASCII ~ ok") == "plain ASCII ~ ok" &&
              rdsText("\xC5\x81\xC3\xB3\x64\xC5\xBA \xC4\x8C\x65sk\xC3\xBD \xC5\x92uvre") == "Lodz Cesky OEuvre", "%.0f", 0.0);
        check("rds text: typographic marks, unknown characters and broken text",
              rdsText("\xE2\x80\x9CHi\xE2\x80\x9D \xE2\x80\x93 it\xE2\x80\x99s\xE2\x80\xA6") == "\"Hi\" - it's..." && rdsText("\xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\xB5") == "?? ?" &&
              rdsText("abc\xC3") == "abc" && rdsText("a\xA9" "b\x01" "c") == "abc" && rdsText("") == "", "%.0f", 0.0);
        Params p;
        setParam(p, "rds.ps", "Caf\xC3\xA9 FM!");
        setParam(p, "rds.rt", std::string(70, 'x'));
        check("rds text: PS and radiotext are kept as they go on air", p.rdsPs == "Cafe FM!" && p.rdsRt.size() == 64, "%.0f", double(p.rdsPs.size()));
    }

    {   // declipper
        const size_t n = 48000 * 6;
        // music-like: a few drifting tones under a slow envelope, peaks well above the average
        std::vector<float> x(n);
        std::mt19937 rng(7);
        std::normal_distribution<float> g(0.0f, 1.0f);
        double ph[5] = {0, 1, 2, 3, 4};
        const double f[5] = {110, 331, 523, 1244, 2960}, a[5] = {0.5, 0.3, 0.25, 0.12, 0.08};
        float lp = 0;
        for (size_t i = 0; i < n; ++i) {
            double v = 0, t = double(i) / 48000.0;
            for (int k = 0; k < 5; ++k) { ph[k] += 2 * 3.14159265358979 * f[k] * (1 + 0.01 * std::sin(0.7 * t + k)) / 48000.0; v += a[k] * std::sin(ph[k]); }
            lp += 0.2f * (g(rng) - lp);
            x[i] = float((v + 0.02 * lp) * (0.55 + 0.45 * std::sin(2 * 3.14159265358979 * 2.1 * t)));
        }
        auto run = [&](const std::vector<float>& in, std::vector<float>& out, double& level) {
            Declipper d;
            out.assign(in.size(), 0.0f);
            for (size_t i = 0; i < in.size() + Declipper::kDelay; ++i) {
                float v = d.process(i < in.size() ? in[i] : 0.0f);
                if (i >= size_t(Declipper::kDelay)) out[i - Declipper::kDelay] = v;
            }
            level = std::max(d.level(0), d.level(1));
        };
        std::vector<float> y;
        double lvl = 0;
        run(x, y, lvl);
        check("declipper: unclipped audio comes out sample for sample", y == x && lvl == 0, "level %.2f", lvl);

        const float c = 0.7f;                               // clip well into the peaks
        std::vector<float> cl(x);
        size_t nc = 0;
        for (auto& v : cl) { if (v > c) { v = c; ++nc; } else if (v < -c) { v = -c; ++nc; } }
        run(cl, y, lvl);
        double e0 = 0, e1 = 0;
        bool beyond = true, sane = true;
        const size_t from = 48000 * 3 + 9600;               // once it has seen enough to be sure
        for (size_t i = from; i < n; ++i) {
            if (std::fabs(x[i]) <= c) continue;
            e0 += double(x[i] - cl[i]) * (x[i] - cl[i]); e1 += double(x[i] - y[i]) * (x[i] - y[i]);
            if (y[i] != cl[i] && std::fabs(y[i]) < 0.95f * c) beyond = false;
            if (y[i] * cl[i] < 0 || std::fabs(y[i]) > 4 * c) sane = false;
        }
        const double gain = 10 * std::log10(e0 / (e1 + 1e-30));
        check("declipper: finds the clip level", std::fabs(lvl / c - Declipper::kMarginPublic) < 0.03, "%.3f of the clip level", lvl / c);
        check("declipper: puts clipped peaks back", gain > 4.0, "error on the clipped samples down %.1f dB (%.1f %% were clipped)", gain, 100.0 * double(nc) / double(n));
        check("declipper: restored samples lie beyond the clip level, same sign", beyond && sane, "%.0f", double(beyond && sane));
        bool below = true;
        for (size_t i = from; i < n; ++i) if (std::fabs(cl[i]) < 0.9f * c && y[i] != cl[i]) below = false;
        check("declipper: nothing under the clip level is touched", below, "%.0f", double(below));

        std::vector<float> sq(n), sn(n);
        for (size_t i = 0; i < n; ++i) { sn[i] = float(0.98 * std::sin(2 * 3.14159265358979 * 1000.0 * double(i) / 48000.0)); sq[i] = (i / 240) % 2 ? -0.5f : 0.5f; }
        run(sn, y, lvl);
        bool sineOk = y == sn;
        run(sq, y, lvl);
        check("declipper: a full-level sine and a square wave are left alone", sineOk && y == sq, "%.0f", double(sineOk));

        {   // in the processor: off by default, off changes nothing, on goes through the preset text
            Params p;
            Params q;
            setParam(q, "declip.enabled", "1");
            Params back;
            loadText(back, dumpPreset(q));
            check("declipper: off by default, and the switch goes through the preset text", !p.declip.enabled && back.declip.enabled, "%.0f", double(back.declip.enabled));
            Processor on(q);
            Output out;
            for (size_t i = 0; i + 4800 <= n; i += 4800) on.process(&cl[i], &cl[i], 4800, out);
            double pkOut = 0;
            for (float v : out.streamL) pkOut = std::max(pkOut, double(std::fabs(v)));
            check("declipper: the processor runs with it on", out.streamL.size() == n / 4800 * 4800 && pkOut > 0.05 && pkOut <= 1.0 && on.blockMeters().declipPct > 0, "output peak %.2f, %.2f %% rebuilt in the last block", pkOut, double(on.blockMeters().declipPct));
        }
    }

    {   // tuning assistant: requests, answers, and the check on what a model proposes
        using namespace assist;
        Params p;
        Config c;
        c.provider = "claude";
        const std::string sys = systemText("fm.drive: Gain into the \"final\" clipper.\n"), user = userText(p, "Input peak dBFS: -3\n", "voices are harsh\non FM");
        playout::Json j;
        bool ok = playout::parseJson(claudeBody(c, sys, user), j);
        check("assistant: the Claude request is well formed", ok && j["model"].str() == "claude-opus-5-5" && j["fallbacks"].str() == "default" &&
              j["output_config"]["effort"].str() == "medium" && j["output_config"]["format"]["type"].str() == "json_schema" &&
              j["output_config"]["format"]["schema"]["required"].items.size() == 2 && j["system"].items.size() == 1 &&
              j["system"].items[0]["cache_control"]["type"].str() == "ephemeral" && j["messages"].items[0]["content"].str() == user &&
              j["thinking"].type == playout::Json::kNull && j["temperature"].type == playout::Json::kNull, "%.0f bytes", double(claudeBody(c, sys, user).size()));
        c.model = "claude-haiku-5-5";
        playout::Json jh;
        playout::parseJson(claudeBody(c, sys, user), jh);
        c.provider = "ollama"; c.model.clear();
        playout::Json jo;
        ok = playout::parseJson(ollamaBody(c, sys, user), jo);
        check("assistant: no fallback asked of a model without one; the Ollama request is well formed",
              jh["fallbacks"].type == playout::Json::kNull && ok && jo["model"].str() == "llama3.1" && jo["messages"].items.size() == 2 && jo["format"]["type"].str() == "object", "%.0f", double(ok));
        check("assistant: what is sent names every setting and nothing about the station",
              sys.find("fm.drive | FM | Clipper drive") != std::string::npos && sys.find("LOCKED") != std::string::npos &&
              user.find("fm.drive=3") != std::string::npos && user.find("rds.") == std::string::npos && sys.find("rds.ps") == std::string::npos, "%.0f characters", double(sys.size()));

        std::string text, model, err;
        const std::string good = "{\"model\":\"claude-opus-5-5\",\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"thinking\",\"thinking\":\"\"},{\"type\":\"text\",\"text\":\"{\\\"reply\\\":\\\"ok\\\",\\\"changes\\\":[]}\"}]}";
        bool r1 = readClaude(good, 200, text, model, err) && text == "{\"reply\":\"ok\",\"changes\":[]}" && model == "claude-opus-5-5";
        bool r2 = !readClaude("{\"model\":\"m\",\"stop_reason\":\"refusal\",\"content\":[]}", 200, text, model, err) && err.find("declined") != std::string::npos;
        bool r3 = !readClaude("{\"type\":\"error\",\"error\":{\"type\":\"authentication_error\",\"message\":\"invalid x-api-key\"}}", 401, text, model, err) && err.find("key was not accepted") != std::string::npos;
        bool r4 = !readClaude("<html>gateway</html>", 502, text, model, err) && !readClaude("{\"model\":\"m\",\"stop_reason\":\"max_tokens\",\"content\":[]}", 200, text, model, err);
        bool r5 = readOllama("{\"model\":\"x\",\"message\":{\"content\":\"{}\"}}", 200, text, model, err) && !readOllama("{\"error\":\"model 'x' not found\"}", 404, text, model, err) && err.find("not found") != std::string::npos;
        check("assistant: answers, refusals and errors are read", r1 && r2 && r3 && r4 && r5, "%.0f of 5", double(r1 + r2 + r3 + r4 + r5));

        Answer a = vet(p, "{\"reply\":\"Eased the drive.\",\"changes\":["
                          "{\"key\":\"fm.drive\",\"value\":1.55,\"why\":\"cleaner\"},"
                          "{\"key\":\"fm.drive\",\"value\":0,\"why\":\"twice\"},"
                          "{\"key\":\"fm.band.5.limit.threshold\",\"value\":-999,\"why\":\"lower\"},"
                          "{\"key\":\"mpx.pilot\",\"value\":12,\"why\":\"locked\"},"
                          "{\"key\":\"rds.ps\",\"value\":1,\"why\":\"identity\"},"
                          "{\"key\":\"declip.enabled\",\"value\":0,\"why\":\"same\"},"
                          "{\"key\":\"declip.enabled\",\"value\":\"1\",\"why\":\"text\"},"
                          "{\"key\":\"fm.adapt\",\"value\":0.7,\"why\":\"switch\"}]}");
        bool v = a.ok && a.changes.size() == 3 && a.changes[0].key == "fm.drive" && std::fabs(a.changes[0].to - 1.6) < 1e-9 && a.changes[0].from == 3 &&
                 a.changes[1].to == -30 && a.changes[2].key == "fm.adapt" && a.changes[2].to == 1 && a.dropped.size() == 4;
        check("assistant: a proposal is held to the settings list, its range and step; locked and unknown ones are dropped", v, "%.0f kept, %.0f dropped", double(a.changes.size()), double(a.dropped.size()));
        Params after = p;
        for (const Change& ch : a.changes) setParam(after, ch.key, numText(ch.to));
        check("assistant: an accepted proposal changes only what it names", std::fabs(after.fmDriveDb - 1.6) < 1e-9 && after.mpx.pilotLevel == p.mpx.pilotLevel && after.rdsPs == p.rdsPs && !after.declip.enabled, "drive %.1f dB", after.fmDriveDb);
        check("assistant: an answer that is not in the form asked for is refused", !vet(p, "Sure! Turn the drive down.").ok && !vet(p, "[]").ok && !vet(p, "{\"reply\":\"\",\"changes\":[]}").ok, "%.0f", 0.0);
        playout::Json out;
        check("assistant: what goes back to the page is well formed", playout::parseJson(json(a), out) && out["changes"].items.size() == 3 && out["changes"].items[0]["label"].str() == "Clipper drive", "%.0f", 0.0);
    }

    {   // hearing-model clipper (maskclip.h)
        const int D = MaskedPass::kDelay, N = 96000;
        auto rmsDiff = [&](const std::vector<float>& a, const std::vector<float>& b, int lag) {
            double e = 0; int c = 0;
            for (int i = 30000; i + lag < N; ++i, ++c) { double d = double(a[size_t(i + lag)]) - double(b[size_t(i)]); e += d * d; }
            return std::sqrt(e / std::max(1, c));
        };
        auto tone = [&](double amp) {
            std::vector<float> x(static_cast<size_t>(N));
            for (int i = 0; i < N; ++i) x[size_t(i)] = float(amp * (0.8 * std::sin(2 * kPi * 1000.0 * i / 192000.0) + 0.2 * std::sin(2 * kPi * 3170.0 * i / 192000.0)));
            return x;
        };
        auto runPass = [&](const std::vector<float>& x, double marginDb) {
            MaskedPass m; m.set(50.0, 1.0, marginDb, 1.0);
            std::vector<float> y(x.size()); bool over = false;
            for (size_t i = 0; i < x.size(); ++i) y[i] = m.process(x[i], over);
            return y;
        };
        std::vector<float> quiet = tone(0.5), loud = tone(1.5);
        check("masked clipper: under the clip level the pass is a plain delay", rmsDiff(runPass(quiet, -6), quiet, D) < 1e-6, "%.2e off, %.0f samples late", rmsDiff(runPass(quiet, -6), quiet, D), double(D));
        std::vector<float> clip(loud.size());
        for (size_t i = 0; i < loud.size(); ++i) clip[i] = hardClip(loud[i], 1.0f);
        double open = rmsDiff(runPass(loud, 200), clip, D), shut = rmsDiff(runPass(loud, -80), loud, D), dist = rmsDiff(clip, loud, 0);
        check("masked clipper: with nothing to hide it is the band-limited clipper", open < 0.05 * dist, "%.4f against a clipped-off part of %.4f", open, dist);
        check("masked clipper: told that nothing is masked, it puts the clipped-off part back", shut < 0.1 * dist, "%.4f against %.4f", shut, dist);
        // a tone clipped hard: the distortion left in the band next to it (harmonics well away from the tone are under its mask less)
        double mid = rmsDiff(runPass(loud, -6), loud, D);
        check("masked clipper: at its normal setting it keeps what the tone hides and no more", mid < 0.9 * dist && mid > shut, "%.4f of %.4f", mid, dist);

        ClipParams cp; cp.masked = true; cp.iterations = 4;
        FinalClipper fc; fc.setup(cp);
        check("masked clipper: the whole clipper reports its delay", fc.delay() == 3 * D + 4 * 160, "%.0f samples", double(fc.delay()));
        std::vector<float> yq(quiet.size());
        for (size_t i = 0; i < quiet.size(); ++i) yq[i] = fc.process(quiet[i]);
        check("masked clipper: quiet audio comes out as it went in, that much later", rmsDiff(yq, quiet, fc.delay()) < 1e-3, "%.2e", rmsDiff(yq, quiet, fc.delay()));
        uint32_t seed = 7; double lp = 0, peak = 0;
        FinalClipper fn; fn.setup(cp);
        Fir band(audioLowpassTaps());
        for (int i = 0; i < 4 * N; ++i) {
            seed = seed * 1664525u + 1013904223u;
            lp += 0.02 * ((double(seed >> 8) / 8388608.0 - 1.0) - lp);
            float y = fn.process(band.process(float(lp * 22.0)));
            if (i > N) peak = std::max(peak, std::fabs(double(y)));
        }
        check("masked clipper: hard-driven noise still stays at the ceiling", peak < 1.08 && fn.clippedFraction() > 0.02, "peak %.3f, %.1f %% clipped", peak, 100 * fn.clippedFraction());
        Params mp;
        check("masked clipper: off unless asked for, and the switch goes through the settings", !mp.clip.masked && setParam(mp, "fm.mask", "1") && mp.clip.masked && setParam(mp, "fm.maskPasses", "2") && mp.clip.maskPasses == 2, "%.0f", 0.0);
    }

    std::printf("\n%s\n", failures ? "SELF-TEST FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
