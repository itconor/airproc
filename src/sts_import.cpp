#include "airproc/sts_import.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>

namespace airproc {
namespace {

using Section = std::map<std::string, std::string>;
using Sections = std::map<std::string, Section>;

Sections parse(const std::string& text) {
    Sections out;
    Section* cur = nullptr;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
            cur = &out[line.substr(1, line.size() - 2)];
        } else if (cur) {
            size_t eq = line.find('=');
            if (eq != std::string::npos) (*cur)[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    return out;
}

bool getNum(const Section& s, const std::string& key, double& v) {
    auto it = s.find(key);
    if (it == s.end()) return false;
    char* end = nullptr;
    double x = std::strtod(it->second.c_str(), &end);
    if (end == it->second.c_str() || !(x == x)) return false;
    v = x;
    return true;
}
bool isOn(const Section& s, const std::string& key = "Enabled") {
    double v = 0;
    return getNum(s, key, v) && v >= 0.5;
}
std::string fmt(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}
double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v.size() % 2 ? v[v.size() / 2] : 0.5 * (v[v.size() / 2 - 1] + v[v.size() / 2]);
}

struct Importer {
    Params& p;
    StsReport& r;

    // Set one of our settings; the registry clamps it, and the report shows
    // the value that was actually stored.
    void set(const std::string& key, double want, const std::string& from, std::string note = "") {
        if (!setParam(p, key, fmt(want))) return;
        for (const ParamDef& d : paramDefs())
            if (d.key == key || d.key == "fm." + key) {
                bool all = d.key != key;
                double got = d.get(p);
                if (std::fabs(got - want) > 1e-6 * (1 + std::fabs(want)) && std::fabs(got - want) > d.step / 2)
                    note += (note.empty() ? "" : "; ") + std::string("source value ") + fmt(want) + " is outside our range";
                r.applied.push_back({key, (all ? d.group.substr(3) : d.group) + ": " + d.label, fmt(got) + (d.unit.empty() ? "" : " " + d.unit), from, note});
                return;
            }
    }
};

// Levels in the file are linear with 32768 as full scale.
double levelDb(double v) { return 20 * std::log10(std::max(v, 1e-3) / 32768.0); }

} // namespace

StsReport importSts(const std::string& text, Params& p, bool includeStation) {
    StsReport r;
    Sections s = parse(text);
    static const char* known[] = {"FM Transmitter", "Multiband Compressor 5", "Multiband Compressor", "Pre Compressor", "Stereo Tool Configuration"};
    bool looksRight = false;
    for (const char* k : known) if (s.count(k)) looksRight = true;
    if (!looksRight) { r.error = "This does not look like a Stereo Tool settings file."; return r; }
    r.ok = true;
    if (s.count("ST Preset Info")) {
        auto it = s["ST Preset Info"].find("Software version");
        if (it != s["ST Preset Info"].end()) r.version = it->second;
    }
    Importer im{p, r};
    double v = 0;

    // ---- input high-pass ----
    if (s.count("Output Filter") && isOn(s["Output Filter"]) && getNum(s["Output Filter"], "Highpass filter", v) && v > 0)
        im.set("input.hpf", v, "Output Filter / Highpass filter");

    // ---- wideband AGC ----
    if (s.count("Pre Compressor")) {
        const Section& a = s["Pre Compressor"];
        bool on = isOn(a);
        // Our AGC is never switched off by an import: with it off nothing holds
        // the level into the multiband, and the source may be using another stage for that.
        if (!on) r.notes.push_back("The wideband AGC in this preset is switched off. Ours was left as it is.");
        if (on) {
            im.set("agc.enabled", 1, "Pre Compressor / Enabled");
            bool odd = false;
            // "time to drop 86 %" is two time constants of an exponential.
            if (getNum(a, "Attack (time to drop 86%% in ms)", v) || getNum(a, "Attack (time to drop 86% in ms)", v))
                { if (v >= 20) im.set("agc.fall", v / 2000.0, "Pre Compressor / Attack", "86 % time halved to a time constant"); else odd = true; }
            if (getNum(a, "Release (time to rise 10 dB in ms)", v))
                { if (v >= 100) im.set("agc.rise", v / 1000.0, "Pre Compressor / Release", "10 dB rise time used as the time constant"); else odd = true; }
            if (odd) r.notes.push_back("An AGC time in the file is too short to be a real attack or release time, so it was not imported.");
            r.notes.push_back("AGC target, gate and ratio were left alone: their units in the file do not correspond to ours.");
        }
    }

    // ---- multiband ----
    if (s.count("Multiband Compressor 5") && isOn(s["Multiband Compressor 5"])) {
        const Section& m = s["Multiband Compressor 5"];
        double nb = 0;
        getNum(m, "Number of bands", nb);
        int n = int(nb + 0.5);
        if (n < 1) n = 1;
        if (n > 9) n = 9;
        std::vector<double> centre(n, 0.0);
        bool haveCentres = true;
        for (int i = 0; i < n; ++i)
            if (!getNum(m, "Center frequency band " + std::to_string(i + 1), centre[size_t(i)]) || centre[size_t(i)] <= 0) haveCentres = false;

        // Each of our five bands takes its settings from the source band whose
        // centre frequency is nearest (on a log scale).
        double ours[kBands];
        const ChainParams& fm = p.chain[kChainFm];
        ours[0] = fm.crossover[0] / 2;
        for (int b = 1; b < kBands - 1; ++b) ours[b] = std::sqrt(fm.crossover[size_t(b) - 1] * fm.crossover[size_t(b)]);
        ours[kBands - 1] = std::sqrt(fm.crossover[kBands - 2] * 15000.0);
        int src[kBands];
        for (int b = 0; b < kBands; ++b) {
            src[b] = std::min(n - 1, b * n / kBands);
            if (haveCentres) {
                double best = 1e9;
                for (int i = 0; i < n; ++i) {
                    double d = std::fabs(std::log(centre[size_t(i)] / ours[b]));
                    if (d < best) { best = d; src[b] = i; }
                }
            }
        }
        auto band = [&](const std::string& stem, int i, double& out) { return getNum(m, stem + " band " + std::to_string(i + 1), out); };

        // Thresholds are carried over as a shape: each band's offset from the
        // source's middle band is applied around our own middle value, because
        // the two chains run at different internal levels.
        std::vector<double> thr, lim;
        for (int i = 0; i < n; ++i) {
            if (band("Threshold level", i, v)) thr.push_back(levelDb(v));
            if (band("Limit level", i, v) && v < 1e6) lim.push_back(levelDb(v));
        }
        std::vector<double> ourThr, ourLim;
        for (int b = 0; b < kBands; ++b) { ourThr.push_back(fm.comp[size_t(b)].thresholdDb); ourLim.push_back(fm.limit[size_t(b)].thresholdDb); }
        double mThr = median(thr), mLim = median(lim), oThr = median(ourThr), oLim = median(ourLim);

        bool oddTime = false;
        for (int b = 0; b < kBands; ++b) {
            int i = src[b];
            std::string k = "band." + std::to_string(b + 1) + ".", from = "Multiband Compressor 5 / band " + std::to_string(i + 1) + " ";
            if (band("Threshold level", i, v)) im.set(k + "comp.threshold", oThr + (levelDb(v) - mThr), from + "threshold", "relative to the other bands");
            if (band("Ratio", i, v)) im.set(k + "comp.ratio", v, from + "ratio");
            if (getNum(m, "Attack (time to drop 86% in ms) band " + std::to_string(i + 1), v) || getNum(m, "Attack (time to drop 86%% in ms) band " + std::to_string(i + 1), v))
                { if (v >= 0.1) im.set(k + "comp.attack", v / 2.0, from + "attack", "86 % time halved to a time constant"); else oddTime = true; }
            if (band("Release (time to rise 10 dB in ms)", i, v))
                { if (v >= 1) im.set(k + "comp.release", v, from + "release", "10 dB rise time used as the time constant"); else oddTime = true; }
            if (band("Limit level", i, v)) {
                if (v >= 1e6) im.set(k + "limit.threshold", 0, from + "limit level", "limiter is off in the source, so ours is set to its highest threshold");
                else im.set(k + "limit.threshold", oLim + (levelDb(v) - mLim), from + "limit level", "relative to the other bands");
            }
            if (band("Output Level", i, v) && v > 0) im.set(k + "mix", 20 * std::log10(v), from + "output level");
        }
        if (oddTime) r.notes.push_back("Some band times in the file are too short to be real attack or release times, so they were not imported.");
        r.notes.push_back("The source has " + std::to_string(n) + " band" + (n == 1 ? "" : "s") + "; we have five. Each of ours copies the source band nearest in frequency. Our crossover frequencies were not changed. The same band settings go to FM, DAB and streaming.");
        r.notes.push_back("Band coupling, knee, release shapes, gating and density settings were not imported.");
    } else if (s.count("Multiband Compressor") && isOn(s["Multiband Compressor"])) {
        r.notes.push_back("This preset uses the older multiband compressor, whose speeds and levels are stored in internal units we cannot convert. Our multiband settings were left alone.");
    } else {
        r.notes.push_back("No multiband compressor is switched on in this preset, so our multiband settings were left alone.");
    }

    // ---- FM, stereo, RDS levels ----
    if (s.count("FM Transmitter")) {
        const Section& f = s["FM Transmitter"];
        if (isOn(f)) {
            double pre = 0, t = 50;
            getNum(f, "Pre-emphasize", pre);
            getNum(f, "Pre-emphasis time", t);
            im.set("fm.preemphasis", pre >= 0.5 ? (t >= 62.5 ? 75 : 50) : 0, "FM Transmitter / Pre-emphasis");
            if (getNum(f, "Stereo encoder enabled", v)) im.set("mpx.stereo", v, "FM Transmitter / Stereo encoder enabled");
            if (getNum(f, "Pilot signal volume", v)) im.set("mpx.pilot", v, "FM Transmitter / Pilot signal volume");
            if (getNum(f, "RDS encoder enabled", v)) im.set("mpx.rds", v, "FM Transmitter / RDS encoder enabled");
            if (getNum(f, "RDS signal volume", v)) im.set("mpx.rdsLevel", v, "FM Transmitter / RDS signal volume");
            if (getNum(f, "FM lowpass frequency", v) && std::fabs(v - 15000) > 1)
                r.notes.push_back("The source audio low-pass is " + fmt(v) + " Hz; ours is fixed at 15 kHz.");
        } else {
            r.notes.push_back("The FM transmitter section is switched off in this preset, so our FM, stereo and RDS levels were left alone.");
        }
        if (includeStation) {
            auto text = [&](const char* key) { auto it = f.find(key); return it == f.end() ? std::string() : it->second; };
            if (getNum(f, "RDS PI", v) && v >= 0 && v <= 65535) {
                char b[8];
                std::snprintf(b, sizeof b, "%04X", unsigned(v + 0.5));
                setParam(p, "rds.pi", b);
                r.applied.push_back({"rds.pi", "Station: PI code", b, "FM Transmitter / RDS PI", ""});
            }
            if (getNum(f, "RDS PTY", v)) { setParam(p, "rds.pty", fmt(v)); r.applied.push_back({"rds.pty", "Station: programme type", std::to_string(p.rdsPty), "FM Transmitter / RDS PTY", ""}); }
            std::string ps = text("RDS PS text");
            if (!ps.empty() && ps.find('\\') == std::string::npos && ps.find('"') == std::string::npos) {
                setParam(p, "rds.ps", ps);
                r.applied.push_back({"rds.ps", "Station: name", p.rdsPs, "FM Transmitter / RDS PS text", ""});
            } else if (!ps.empty()) {
                r.notes.push_back("The station name in the file uses Stereo Tool's scripting codes, so it was not imported.");
            }
            r.notes.push_back("Radiotext, alternative frequencies and clock settings were not imported.");
        }
    }

    // ---- what is on in the source that we have nothing for ----
    static const char* handled[] = {"FM Transmitter", "Multiband Compressor 5", "Multiband Compressor", "Pre Compressor", "Output Filter",
                                    "Direct soundcard access", "Soundcard - Normal output", "Soundcard - Input 2", "Low latency output", "Output stream"};
    for (const auto& kv : s) {
        bool skip = false;
        for (const char* h : handled) if (kv.first == h) skip = true;
        if (!skip && isOn(kv.second)) r.unsupported.push_back(kv.first);
    }
    return r;
}

} // namespace airproc
