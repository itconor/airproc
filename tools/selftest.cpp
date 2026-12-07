// Self-test on synthetic signals.  Exit code 0 only if every check passes.
#include "airproc/processor.h"
#include "airproc/sts_import.h"
#include "analysis.h"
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

    std::printf("\n%s\n", failures ? "SELF-TEST FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
