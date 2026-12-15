#include "airproc/rdstext.h"
#include "airproc/finite.h"
#include "airproc/params.h"
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace airproc {

static std::vector<ParamDef> build() {
    std::vector<ParamDef> d;
    auto num = [&](std::string key, std::string label, std::string group, std::string unit,
                   double mn, double mx, double step,
                   std::function<double&(Params&)> ref, double scale = 1.0) {
        d.push_back({key, label, group, unit, mn, mx, step, false,
                     [ref, scale](const Params& p) { return ref(const_cast<Params&>(p)) * scale; },
                     [ref, scale](Params& p, double v) { ref(p) = v / scale; }});
    };
    auto flag = [&](std::string key, std::string label, std::string group, std::function<bool&(Params&)> ref) {
        d.push_back({key, label, group, "", 0, 1, 1, true,
                     [ref](const Params& p) { return ref(const_cast<Params&>(p)) ? 1.0 : 0.0; },
                     [ref](Params& p, double v) { ref(p) = v >= 0.5; }});
    };

    num("input.hpf", "High-pass", "Input", "Hz", 10, 80, 1, [](Params& p) -> double& { return p.hpfHz; });

    flag("rotator.enabled", "Phase rotator on", "Input", [](Params& p) -> bool& { return p.rotator.enabled; });
    flag("declip.enabled", "Declipper on", "Declipper", [](Params& p) -> bool& { return p.declip.enabled; });
    num("rotator.freq", "Rotator frequency", "Input", "Hz", 100, 400, 10, [](Params& p) -> double& { return p.rotator.freqHz; });

    flag("expander.enabled", "Expander on", "Expander", [](Params& p) -> bool& { return p.expander.enabled; });
    num("expander.threshold", "Threshold", "Expander", "dB", -70, -30, 1, [](Params& p) -> double& { return p.expander.thresholdDb; });
    num("expander.ratio", "Ratio", "Expander", ":1", 1.2, 4, 0.1, [](Params& p) -> double& { return p.expander.ratio; });
    num("expander.range", "Most taken off", "Expander", "dB", 0, 24, 1, [](Params& p) -> double& { return p.expander.rangeDb; });
    num("expander.release", "Release", "Expander", "ms", 50, 1000, 10, [](Params& p) -> double& { return p.expander.releaseMs; });

    flag("agc.enabled", "AGC on", "AGC", [](Params& p) -> bool& { return p.agc.enabled; });
    num("agc.target", "Target level", "AGC", "dB", -30, -10, 0.5, [](Params& p) -> double& { return p.agc.targetDb; });
    num("agc.gate", "Gate", "AGC", "dB", -70, -25, 1, [](Params& p) -> double& { return p.agc.gateDb; });
    num("agc.maxGain", "Maximum gain", "AGC", "dB", 0, 24, 0.5, [](Params& p) -> double& { return p.agc.maxGainDb; });
    num("agc.minGain", "Maximum cut", "AGC", "dB", -24, 0, 0.5, [](Params& p) -> double& { return p.agc.minGainDb; });
    num("agc.rise", "Rise time", "AGC", "s", 0.5, 30, 0.5, [](Params& p) -> double& { return p.agc.riseSec; });
    num("agc.fall", "Fall time", "AGC", "s", 0.2, 15, 0.1, [](Params& p) -> double& { return p.agc.fallSec; });

    flag("mbagc.enabled", "Multiband AGC on", "Multiband AGC", [](Params& p) -> bool& { return p.mbagc.enabled; });
    num("mbagc.range", "Range", "Multiband AGC", "dB", 0, 12, 0.5, [](Params& p) -> double& { return p.mbagc.rangeDb; });
    num("mbagc.coupling", "Band coupling", "Multiband AGC", "dB", 0, 12, 0.5, [](Params& p) -> double& { return p.mbagc.couplingDb; });
    num("mbagc.rise", "Rise time", "Multiband AGC", "s", 1, 60, 0.5, [](Params& p) -> double& { return p.mbagc.riseSec; });
    num("mbagc.fall", "Fall time", "Multiband AGC", "s", 1, 60, 0.5, [](Params& p) -> double& { return p.mbagc.fallSec; });
    num("mbagc.bandGate", "Hold a band this far under its level", "Multiband AGC", "dB", 6, 40, 1, [](Params& p) -> double& { return p.mbagc.bandGateDb; });
    for (int b = 0; b < kBands; ++b) {
        size_t i = size_t(b);
        num("mbagc.band." + std::to_string(b + 1), "Band " + std::to_string(b + 1) + " level", "Multiband AGC", "dB", -40, 0, 0.5,
            [i](Params& p) -> double& { return p.mbagc.targetDb[i]; });
    }

    static const char* ckey[kChains] = {"fm", "dab", "stream"};
    static const char* cname[kChains] = {"FM", "DAB", "Streaming"};
    for (int c = 0; c < kChains; ++c) {
        size_t ci = size_t(c);
        std::string pre = std::string(ckey[c]) + ".", gp = std::string(cname[c]) + " ";
        for (int i = 0; i < kBands - 1; ++i) {
            static const double lo[4] = {60, 250, 1000, 3500}, hi[4] = {250, 1000, 3500, 10000};
            num(pre + "xover." + std::to_string(i + 1), "Crossover " + std::to_string(i + 1), gp + "Crossover", "Hz", lo[i], hi[i], i < 2 ? 5 : 50,
                [ci, i](Params& p) -> double& { return p.chain[ci].crossover[size_t(i)]; });
        }
        for (int b = 0; b < kBands; ++b) {
            std::string g = gp + "Band " + std::to_string(b + 1), k = pre + "band." + std::to_string(b + 1) + ".";
            size_t i = size_t(b);
            num(k + "comp.threshold", "Comp threshold", g, "dB", -50, 0, 0.5, [ci, i](Params& p) -> double& { return p.chain[ci].comp[i].thresholdDb; });
            num(k + "comp.ratio", "Comp ratio", g, ":1", 1, 10, 0.1, [ci, i](Params& p) -> double& { return p.chain[ci].comp[i].ratio; });
            num(k + "comp.attack", "Comp attack", g, "ms", 1, 200, 1, [ci, i](Params& p) -> double& { return p.chain[ci].comp[i].attackMs; });
            num(k + "comp.release", "Comp release", g, "ms", 50, 2000, 10, [ci, i](Params& p) -> double& { return p.chain[ci].comp[i].releaseMs; });
            num(k + "comp.makeup", "Comp makeup", g, "dB", 0, 20, 0.5, [ci, i](Params& p) -> double& { return p.chain[ci].comp[i].makeupDb; });
            num(k + "limit.threshold", "Limit threshold", g, "dB", -30, 0, 0.5, [ci, i](Params& p) -> double& { return p.chain[ci].limit[i].thresholdDb; });
            num(k + "limit.attack", "Limit attack", g, "ms", 0.1, 20, 0.1, [ci, i](Params& p) -> double& { return p.chain[ci].limit[i].attackMs; });
            num(k + "limit.release", "Limit release", g, "ms", 10, 500, 5, [ci, i](Params& p) -> double& { return p.chain[ci].limit[i].releaseMs; });
            num(k + "mix", "Band mix", g, "dB", -12, 12, 0.5, [ci, i](Params& p) -> double& { return p.chain[ci].bandMixDb[i]; });
        }
        {
            std::string g = gp + "Stereo";
            num(pre + "stereo.width", "Stereo width", g, "%", 0, 200, 5, [ci](Params& p) -> double& { return p.chain[ci].stereo.widthPct; });
            num(pre + "stereo.monoBass", "Mono bass below (0 = off)", g, "Hz", 0, 300, 10, [ci](Params& p) -> double& { return p.chain[ci].stereo.monoBassHz; });
            g = gp + "Bass enhancement";
            flag(pre + "bassEnh.enabled", "Bass enhancement on", g, [ci](Params& p) -> bool& { return p.chain[ci].bassEnh.enabled; });
            num(pre + "bassEnh.freq", "Made from the bass below", g, "Hz", 50, 160, 5, [ci](Params& p) -> double& { return p.chain[ci].bassEnh.freqHz; });
            num(pre + "bassEnh.amount", "Harmonics level", g, "dB", -36, -6, 1, [ci](Params& p) -> double& { return p.chain[ci].bassEnh.amountDb; });
            if (c != kChainFm) {
                g = gp + "Codec";
                flag(pre + "codec.enabled", "Codec filters on", g, [ci](Params& p) -> bool& { return p.chain[ci].codec.enabled; });
                num(pre + "codec.lowpass", "Low-pass (20000 = none)", g, "Hz", 5000, 20000, 500, [ci](Params& p) -> double& { return p.chain[ci].codec.lowpassHz; });
                num(pre + "codec.sideLowpass", "Highs in mono above (20000 = never)", g, "Hz", 2000, 20000, 500, [ci](Params& p) -> double& { return p.chain[ci].codec.sideLowpassHz; });
            }
        }
        {
            std::string g = gp + "Equaliser", k = pre + "eq.";
            flag(k + "enabled", "Equaliser on", g, [ci](Params& p) -> bool& { return p.chain[ci].eq.enabled; });
            num(k + "low.freq", "Low shelf", g, "Hz", 30, 300, 5, [ci](Params& p) -> double& { return p.chain[ci].eq.lowHz; });
            num(k + "low.gain", "Low shelf gain", g, "dB", -12, 12, 0.5, [ci](Params& p) -> double& { return p.chain[ci].eq.lowDb; });
            num(k + "mid1.freq", "Bell 1", g, "Hz", 60, 2000, 10, [ci](Params& p) -> double& { return p.chain[ci].eq.mid1Hz; });
            num(k + "mid1.gain", "Bell 1 gain", g, "dB", -12, 12, 0.5, [ci](Params& p) -> double& { return p.chain[ci].eq.mid1Db; });
            num(k + "mid1.q", "Bell 1 width (Q)", g, "", 0.3, 6, 0.1, [ci](Params& p) -> double& { return p.chain[ci].eq.mid1Q; });
            num(k + "mid2.freq", "Bell 2", g, "Hz", 500, 12000, 50, [ci](Params& p) -> double& { return p.chain[ci].eq.mid2Hz; });
            num(k + "mid2.gain", "Bell 2 gain", g, "dB", -12, 12, 0.5, [ci](Params& p) -> double& { return p.chain[ci].eq.mid2Db; });
            num(k + "mid2.q", "Bell 2 width (Q)", g, "", 0.3, 6, 0.1, [ci](Params& p) -> double& { return p.chain[ci].eq.mid2Q; });
            num(k + "high.freq", "High shelf", g, "Hz", 2000, 14000, 100, [ci](Params& p) -> double& { return p.chain[ci].eq.highHz; });
            num(k + "high.gain", "High shelf gain", g, "dB", -12, 12, 0.5, [ci](Params& p) -> double& { return p.chain[ci].eq.highDb; });
        }
    }

    num("fm.preemphasis", "Pre-emphasis (0, 50 or 75)", "FM", "us", 0, 75, 25, [](Params& p) -> double& { return p.preEmphasisUs; });
    num("fm.drive", "Clipper drive", "FM", "dB", -6, 12, 0.1, [](Params& p) -> double& { return p.fmDriveDb; });
    num("fm.lfCancel", "LF distortion cancel", "FM", "", 0, 1, 0.05, [](Params& p) -> double& { return p.clip.lfCancel; });
    flag("fm.mask", "Hide clipper distortion under the music", "FM hearing-model clipper", [](Params& p) -> bool& { return p.clip.masked; });
    num("fm.maskMargin", "Distortion allowed against what the music hides", "FM hearing-model clipper", "dB", -12, 6, 0.5, [](Params& p) -> double& { return p.clip.maskMarginDb; });
    d.push_back({"fm.maskPasses", "Passes", "FM hearing-model clipper", "", 1, 3, 1, false,
                 [](const Params& p) { return double(p.clip.maskPasses); },
                 [](Params& p, double v) { p.clip.maskPasses = int(v + 0.5); }});
    flag("fm.adapt", "Adaptive drive on", "FM adaptive drive", [](Params& p) -> bool& { return p.clipAdapt.enabled; });
    num("fm.adaptTarget", "Audible distortion allowed", "FM adaptive drive", "%", 0.5, 10, 0.5, [](Params& p) -> double& { return p.clipAdapt.targetPct; });
    num("fm.adaptBoost", "Most added", "FM adaptive drive", "dB", 0, 6, 0.5, [](Params& p) -> double& { return p.clipAdapt.maxBoostDb; });
    num("fm.adaptCut", "Most taken off", "FM adaptive drive", "dB", 0, 6, 0.5, [](Params& p) -> double& { return p.clipAdapt.maxCutDb; });
    d.push_back({"fm.iterations", "Overshoot passes", "FM", "", 0, 6, 1, false,
                 [](const Params& p) { return double(p.clip.iterations); },
                 [](Params& p, double v) { p.clip.iterations = int(v + 0.5); }});

    flag("fm.bassClip", "Bass clipper on", "FM bass clipper", [](Params& p) -> bool& { return p.bassClip.enabled; });
    num("fm.bassClipFreq", "Works below", "FM bass clipper", "Hz", 60, 250, 5, [](Params& p) -> double& { return p.bassClip.splitHz; });
    num("fm.bassClipLevel", "Clip level, under the final clipper's", "FM bass clipper", "dB", -12, 0, 0.5, [](Params& p) -> double& { return p.bassClip.levelDb; });
    flag("fm.hfLimit", "HF limiter on", "FM HF limiter", [](Params& p) -> bool& { return p.hfLimit.enabled; });
    num("fm.hfLimitAllow", "Left for the clipper", "FM HF limiter", "dB", 0, 6, 0.5, [](Params& p) -> double& { return p.hfLimit.allowDb; });
    num("fm.hfLimitRelease", "Release", "FM HF limiter", "ms", 10, 300, 5, [](Params& p) -> double& { return p.hfLimit.releaseMs; });

    flag("mpx.stereo", "Stereo (off sends mono)", "Stereo & RDS", [](Params& p) -> bool& { return p.mpx.stereo; });
    num("mpx.pilot", "Pilot level", "Stereo & RDS", "%", 6, 12, 0.1, [](Params& p) -> double& { return p.mpx.pilotLevel; }, 100.0);
    flag("mpx.rds", "RDS on", "Stereo & RDS", [](Params& p) -> bool& { return p.mpx.rdsEnabled; });
    num("mpx.rdsLevel", "RDS level", "Stereo & RDS", "%", 1, 10, 0.1, [](Params& p) -> double& { return p.mpx.rdsLevel; }, 100.0);
    flag("mpx.compositeClip", "Composite clipper on", "Stereo & RDS", [](Params& p) -> bool& { return p.mpx.compositeClip; });
    num("mpx.compositeDrive", "Composite drive", "Stereo & RDS", "dB", 0, 3, 0.1, [](Params& p) -> double& { return p.mpx.compositeDriveDb; });

    flag("fm.bs412", "Limit multiplex power (ITU-R BS.412)", "FM power", [](Params& p) -> bool& { return p.mpxPower.enabled; });
    num("fm.bs412Target", "Power limit", "FM power", "dBr", -3, 6, 0.1, [](Params& p) -> double& { return p.mpxPower.targetDbr; });

    flag("out.truePeak", "Limit to true peak", "Loudness", [](Params& p) -> bool& { return p.truePeak; });
    flag("stream.loudness", "Hold streaming loudness", "Loudness", [](Params& p) -> bool& { return p.streamLoud.enabled; });
    num("stream.target", "Streaming target", "Loudness", "LUFS", -30, -9, 0.5, [](Params& p) -> double& { return p.streamLoud.targetLufs; });
    num("stream.loudnessRange", "Streaming trim range", "Loudness", "dB", 0, 12, 0.5, [](Params& p) -> double& { return p.streamLoud.rangeDb; });
    flag("dab.loudness", "Hold DAB loudness", "Loudness", [](Params& p) -> bool& { return p.dabLoud.enabled; });
    num("dab.target", "DAB target", "Loudness", "LUFS", -30, -9, 0.5, [](Params& p) -> double& { return p.dabLoud.targetLufs; });
    num("dab.loudnessRange", "DAB trim range", "Loudness", "dB", 0, 12, 0.5, [](Params& p) -> double& { return p.dabLoud.rangeDb; });


    num("stream.drive", "Limiter drive", "Streaming", "dB", -6, 12, 0.1, [](Params& p) -> double& { return p.streamDriveDb; });
    num("stream.ceiling", "Ceiling", "Streaming", "dBFS", -6, 0, 0.1, [](Params& p) -> double& { return p.streamCeilingDb; });
    num("dab.drive", "Limiter drive", "DAB", "dB", -6, 12, 0.1, [](Params& p) -> double& { return p.dabDriveDb; });
    num("dab.ceiling", "Ceiling", "DAB", "dBFS", -6, 0, 0.1, [](Params& p) -> double& { return p.dabCeilingDb; });
    return d;
}

const std::vector<ParamDef>& paramDefs() {
    static const std::vector<ParamDef> d = build();
    return d;
}

bool setParam(Params& p, const std::string& key, const std::string& value) {
    if (key == "rds.ps") { p.rdsPs = rdsText(value).substr(0, 8); return true; }        // as it goes on air: see rdstext.h
    if (key == "rds.rt") { p.rdsRt = rdsText(value).substr(0, 64); return true; }
    if (key == "rds.pi") { p.rdsPi = uint16_t(std::strtoul(value.c_str(), nullptr, 16)); return true; }
    {
        StationParams& st = p.station;
        auto ms = [&](double& d) { double v; if (!parseFinite(value, v)) return false; d = v < 0 ? 0 : (v > 10000 ? 10000 : v); return true; };
        if (key == "delay.fm") return ms(st.delayMs[kChainFm]);
        if (key == "delay.dab") return ms(st.delayMs[kChainDab]);
        if (key == "delay.stream") return ms(st.delayMs[kChainStream]);
        if (key == "cue.gain") { double v; if (!parseFinite(value, v)) return false; st.cueGainDb = v < -12 ? -12 : (v > 24 ? 24 : v); return true; }
        if (key == "tone") { int v = std::atoi(value.c_str()); st.tone = v < 0 || v > 5 ? 0 : v; return true; }
        if (key == "rds.tp") { st.rdsTp = std::atoi(value.c_str()) != 0; return true; }
        if (key == "rds.ta") { st.rdsTa = std::atoi(value.c_str()) != 0; return true; }
        if (key == "rds.ms") { st.rdsMusic = std::atoi(value.c_str()) != 0; return true; }
        if (key == "rds.rtplus") { st.rdsRtPlus = std::atoi(value.c_str()) != 0; return true; }
        if (key == "rds.af") { st.rdsAf = value.substr(0, 200); return true; }
    }
    if (key == "rds.pty") { int v = std::atoi(value.c_str()); p.rdsPty = v < 0 ? 0 : (v > 31 ? 31 : v); return true; }
    // A key without an output name ("band.2.comp.ratio", "xover.1") is the
    // older single-chain form and sets FM, DAB and streaming together.
    if (key.compare(0, 5, "band.") == 0 || key.compare(0, 6, "xover.") == 0) {
        bool any = false;
        for (const char* c : {"fm.", "dab.", "stream."}) any = setParam(p, c + key, value) || any;
        return any;
    }
    for (const ParamDef& d : paramDefs())
        if (d.key == key) {
            double v;
            if (!parseFinite(value, v)) return false;        // not a number, or nan / inf: see finite.h
            if (v < d.min) v = d.min;
            if (v > d.max) v = d.max;
            d.set(p, v);
            return true;
        }
    return false;
}

std::string dumpPreset(const Params& p) {
    std::string s;
    char buf[64];
    for (const ParamDef& d : paramDefs()) {
        std::snprintf(buf, sizeof buf, "%.6g", d.get(p));
        s += d.key + "=" + buf + "\n";
    }
    return s;
}

std::string dumpStation(const Params& p) {
    char pi[8];
    std::snprintf(pi, sizeof pi, "%04X", p.rdsPi);
    return "rds.pi=" + std::string(pi) + "\nrds.pty=" + std::to_string(p.rdsPty) + "\nrds.ps=" + p.rdsPs + "\nrds.rt=" + p.rdsRt + "\n" +
           "rds.tp=" + (p.station.rdsTp ? "1" : "0") + "\nrds.ta=" + (p.station.rdsTa ? "1" : "0") + "\nrds.ms=" + (p.station.rdsMusic ? "1" : "0") +
           "\nrds.rtplus=" + (p.station.rdsRtPlus ? "1" : "0") + "\nrds.af=" + p.station.rdsAf +
           "\ndelay.fm=" + std::to_string(int(p.station.delayMs[kChainFm] + 0.5)) + "\ndelay.dab=" + std::to_string(int(p.station.delayMs[kChainDab] + 0.5)) +
           "\ndelay.stream=" + std::to_string(int(p.station.delayMs[kChainStream] + 0.5)) + "\ncue.gain=" + std::to_string(p.station.cueGainDb) + "\n";
}

int loadText(Params& p, const std::string& text) {
    std::istringstream in(text);
    std::string line;
    int n = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        if (setParam(p, line.substr(0, eq), line.substr(eq + 1))) ++n;
    }
    return n;
}

} // namespace airproc
