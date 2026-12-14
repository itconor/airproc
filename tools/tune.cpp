// airproc-tune: finds settings for one chain by trial.
//
// It runs the processor over your audio again and again, each time with one
// setting moved, keeps a change when the result is closer to what was asked
// for, and writes the best settings found as a preset.  "Closer" is a score
// made of plain measurements of the output:
//   - programme loudness (ITU-R BS.1770) against the target
//   - how much the loudness wanders from passage to passage
//   - peak-to-loudness ratio, as a guard against squashing the sound flat
//   - with --reference: tonal balance in eight bands, and the reference's own
//     loudness, wander and peak-to-loudness ratio become the targets
//   - audible distortion: the output judged against the input under the
//     masking of the programme (audible.h), held under --max-audible
// With --loudest there is no loudness target: it makes the chain as loud as
// it can go while the distortion stays inaudible.
// The masking model is a model, not an ear.  Listen before putting it on air.
#include "airproc/params.h"
#include "airproc/processor.h"
#include "analysis.h"
#include "audible.h"
#include "wav.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sstream>

using namespace airproc;

static void usage() {
    std::puts(
        "airproc-tune <audio.wav> [more.wav ...] --out <new.preset> [options]\n"
        "  --chain stream|dab|fm   which chain to tune (default stream)\n"
        "  --loudness <LUFS>       programme loudness to aim for (FM: of the receiver output)\n"
        "  --loudest               as loud as it will go with the distortion still inaudible\n"
        "  --max-audible <pct>     share of frames allowed audible distortion, in the worst file (default 2)\n"
        "  --reference <file.wav>  a recording whose loudness, density and tonal balance to aim for\n"
        "  --start <file.preset>   settings to start from (default: the built-in ones)\n"
        "  --seconds <n>           how much audio to use, spread over the files (default 90)\n"
        "  --tries <n>             how many trial runs (default 160)\n"
        "Give --loudness, --loudest, --reference or a mix.  Audio: WAV, any rate, music typical of the station.");
}

static bool loadWav48(const std::string& path, std::vector<float>& l, std::vector<float>& r) {
    WavData w;
    std::string err;
    if (!readWav(path, w, err)) { std::fprintf(stderr, "%s: %s\n", path.c_str(), err.c_str()); return false; }
    if (w.channels == 1) { w.ch.push_back(w.ch[0]); w.channels = 2; }
    if (w.rate != 48000) {
        int g = w.rate, b = 48000;
        while (b) { int t = g % b; g = b; b = t; }
        int L = 48000 / g, M = w.rate / g;
        if (L > 640) { std::fprintf(stderr, "%s: unsupported rate %d\n", path.c_str(), w.rate); return false; }
        auto proto = designResamplerProto(L, M);
        for (int c = 0; c < 2; ++c) {
            Resampler rs(L, M, proto);
            std::vector<float> o;
            for (float v : w.ch[size_t(c)]) rs.push(v, o);
            w.ch[size_t(c)].swap(o);
        }
    }
    l.swap(w.ch[0]); r.swap(w.ch[1]);
    size_t n = std::min(l.size(), r.size());
    l.resize(n); r.resize(n);
    return true;
}

struct Measure {
    double loudness = -70;      // gated programme loudness, LUFS
    double wander = 0;          // standard deviation of the 3 s loudness, LU
    double plr = 0;             // true peak minus loudness, dB
    double band[8] = {};        // level of each band relative to the whole, dB
    double clip = 0;            // FM: share of samples the final clipper touched
    double audible = 0;         // share of frames with audible distortion, %: the worst file's
    std::string worstFile;      // the file it was
    double nmr = -99;           // mean residue-to-mask ratio, dB
};

static const double kEdges[9] = {40, 120, 250, 500, 1000, 2000, 4000, 8000, 15000};

static Measure measure(const std::vector<float>& l, const std::vector<float>& r, size_t skip) {
    Measure m;
    LoudnessMeter lm;
    TruePeak tl, tr;
    double tp = 0, s1 = 0, s2 = 0;
    int cnt = 0, hops = 0;
    for (size_t i = skip; i < l.size(); ++i) {
        tp = std::max(tp, double(std::max(tl.process(l[i]), tr.process(r[i]))));
        if (lm.process(l[i], r[i]) && ++hops >= 30 && hops % 10 == 0) {
            double st = lm.shortTerm();
            if (st > -50) { s1 += st; s2 += st * st; ++cnt; }
        }
    }
    m.loudness = lm.integrated();
    if (cnt > 1) { double mean = s1 / cnt; m.wander = std::sqrt(std::max(0.0, s2 / cnt - mean * mean)); }
    m.plr = linToDb(tp) - m.loudness;
    std::vector<float> mono(l.size() - skip);
    for (size_t i = skip; i < l.size(); ++i) mono[i - skip] = 0.5f * (l[i] + r[i]);
    analysis::Spectrum sp = analysis::welch(mono, 48000.0, 8192);
    double all = sp.bandDb(kEdges[0], kEdges[8]);
    for (int b = 0; b < 8; ++b) m.band[b] = sp.bandDb(kEdges[b], kEdges[b + 1]) - all;
    return m;
}

struct Goal {
    bool haveLoudness = false, haveRef = false, loudest = false;
    double maxAudible = 2.0;
    double loudness = -16;
    Measure ref;
};

// Lower is better.  Each part is in rough decibels so the weights can be read.
static double score(const Measure& m, const Goal& g, int chain, std::string* why = nullptr) {
    double target = g.haveLoudness ? g.loudness : g.ref.loudness;
    // --loudest: every LU louder is worth as much as a LU nearer a target
    double eLoud = g.loudest ? -m.loudness : std::fabs(m.loudness - target);
    double eWander = g.haveRef ? std::fabs(m.wander - g.ref.wander) : std::max(0.0, m.wander - 1.0);
    // Without a reference the peak-to-loudness ratio only has a floor: under it the sound is being flattened.
    double floorPlr = chain == kChainFm ? 7.0 : 8.0;
    double ePlr = g.haveRef ? std::fabs(m.plr - g.ref.plr) : std::max(0.0, floorPlr - m.plr);
    double eTone = 0;
    if (g.haveRef) { for (int b = 0; b < 8; ++b) eTone += std::fabs(m.band[b] - g.ref.band[b]); eTone /= 8; }
    // Audible distortion over the limit: half a dB of score per percent of
    // frames.  This replaces the old "clipper on more than 3 % of samples"
    // rule, which could not tell a dense record that hides clipping from a
    // sparse one that shows it (at the same drive the clipper worked half as
    // hard on a jazz trio as on a pop record and was four times as audible).
    double eAud = 0.5 * std::max(0.0, m.audible - g.maxAudible);
    double s = 2.0 * eLoud + 1.0 * eWander + 1.0 * ePlr + 1.5 * eTone + eAud;
    if (why) {
        char b[200];
        std::snprintf(b, sizeof b, "loudness %.1f (off by %.1f), wander %.1f LU, peak-to-loudness %.1f dB%s", m.loudness, eLoud, m.wander, m.plr, g.haveRef ? "" : "");
        *why = b;
        if (g.haveRef) { std::snprintf(b, sizeof b, ", tone off by %.1f dB on average", eTone); *why += b; }
        if (chain == kChainFm) { std::snprintf(b, sizeof b, ", clipper on %.1f %% of samples", 100 * m.clip); *why += b; }
        std::snprintf(b, sizeof b, ", distortion audible in %.1f %% of frames at worst (residue-to-mask %.1f dB)", m.audible, m.nmr); *why += b;
        if (!m.worstFile.empty()) *why += " in " + m.worstFile.substr(m.worstFile.find_last_of('/') + 1);
    }
    return s;
}

int main(int argc, char** argv) {
    std::vector<std::string> files;
    std::string outPath, refPath, startPath, chainName = "stream";
    double seconds = 90;
    int tries = 160;
    Goal goal;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string { if (i + 1 >= argc) { usage(); std::exit(2); } return argv[++i]; };
        if (a == "--out") outPath = val();
        else if (a == "--chain") chainName = val();
        else if (a == "--loudness") { goal.loudness = std::atof(val().c_str()); goal.haveLoudness = true; }
        else if (a == "--reference") refPath = val();
        else if (a == "--loudest") goal.loudest = true;
        else if (a == "--max-audible") goal.maxAudible = std::atof(val().c_str());
        else if (a == "--start") startPath = val();
        else if (a == "--seconds") seconds = std::atof(val().c_str());
        else if (a == "--tries") tries = std::atoi(val().c_str());
        else if (a.compare(0, 2, "--") == 0) { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
        else files.push_back(a);
    }
    int chain = chainName == "fm" ? kChainFm : chainName == "dab" ? kChainDab : chainName == "stream" ? kChainStream : -1;
    if (files.empty() || outPath.empty() || chain < 0 || (!goal.haveLoudness && !goal.loudest && refPath.empty())) { usage(); return 2; }
    const std::string ck = chainName + ".";

    // Test audio: equal slices from the middle of each file.
    std::vector<float> L, R;
    std::vector<size_t> sliceAt;                            // where each file's slice starts
    double each = std::max(10.0, seconds / double(files.size()));
    for (const std::string& f : files) {
        std::vector<float> l, r;
        if (!loadWav48(f, l, r)) return 1;
        size_t want = std::min(l.size(), size_t(each * 48000)), from = (l.size() - want) / 2;
        sliceAt.push_back(L.size());
        L.insert(L.end(), l.begin() + long(from), l.begin() + long(from + want));
        R.insert(R.end(), r.begin() + long(from), r.begin() + long(from + want));
    }
    if (L.size() < 48000 * 20) { std::fprintf(stderr, "need at least 20 s of audio\n"); return 1; }
    const size_t skip = 48000 * 8;                          // let the AGC settle before measuring
    std::printf("test audio: %.0f s from %zu file%s\n", double(L.size()) / 48000.0, files.size(), files.size() == 1 ? "" : "s");

    if (!refPath.empty()) {
        std::vector<float> l, r;
        if (!loadWav48(refPath, l, r)) return 1;
        if (l.size() < 48000 * 15) { std::fprintf(stderr, "the reference needs at least 15 s\n"); return 1; }
        goal.ref = measure(l, r, 0);
        goal.haveRef = true;
        std::printf("reference:  loudness %.1f LUFS, wander %.1f LU, peak-to-loudness %.1f dB\n", goal.ref.loudness, goal.ref.wander, goal.ref.plr);
    }

    Params base;
    if (!startPath.empty()) {
        std::ifstream f(startPath, std::ios::binary);
        if (!f) { std::fprintf(stderr, "cannot open %s\n", startPath.c_str()); return 1; }
        std::stringstream ss;
        ss << f.rdbuf();
        loadText(base, ss.str());
    }
    // The loudness hold would mask what the other settings do, so it is off while searching.
    if (chain == kChainStream) base.streamLoud.enabled = false;
    if (chain == kChainDab) base.dabLoud.enabled = false;
    if (chain == kChainFm) base.mpxPower.enabled = false;

    // What may be moved: a name, the preset keys it sets together, and the first step size.
    struct Knob { std::string name; std::vector<std::string> keys; double step; };
    std::vector<Knob> knobs;
    auto bandKeys = [&](const std::string& tail) {
        std::vector<std::string> k;
        for (int b = 1; b <= kBands; ++b) k.push_back(ck + "band." + std::to_string(b) + "." + tail);
        return k;
    };
    knobs.push_back({"drive", {chain == kChainFm ? "fm.drive" : ck + "drive"}, 2.0});
    knobs.push_back({"compressor thresholds, all bands", bandKeys("comp.threshold"), 3.0});
    knobs.push_back({"compressor ratio, all bands", bandKeys("comp.ratio"), 0.5});
    knobs.push_back({"compressor make-up, all bands", bandKeys("comp.makeup"), 2.0});
    knobs.push_back({"compressor release, all bands", bandKeys("comp.release"), 100.0});
    if (goal.haveRef)
        for (int b = 1; b <= kBands; ++b) knobs.push_back({"band " + std::to_string(b) + " mix", {ck + "band." + std::to_string(b) + ".mix"}, 1.5});

    auto getKey = [](const Params& p, const std::string& key) {
        for (const ParamDef& d : paramDefs()) if (d.key == key) return d.get(p);
        return 0.0;
    };
    auto nudge = [&](Params& p, const Knob& k, double delta) {      // moves every key of the knob by delta; false if none could move
        bool moved = false;
        for (const std::string& key : k.keys) {
            double before = getKey(p, key);
            char v[40];
            std::snprintf(v, sizeof v, "%.6g", before + delta);
            setParam(p, key, v);
            if (std::fabs(getKey(p, key) - before) > 1e-9) moved = true;
        }
        return moved;
    };

    int runs = 0;
    const audible::Judge judge(48000.0, chain == kChainFm ? 15000.0 : 16000.0);
    auto evaluate = [&](const Params& p, Measure* mo = nullptr) {
        Processor proc(p);
        proc.setActive(chain == kChainFm, chain == kChainDab, chain == kChainStream);
        Output out;
        const size_t blk = 4800;
        for (size_t i = 0; i < L.size(); i += blk) proc.process(&L[i], &R[i], std::min(blk, L.size() - i), out);
        const std::vector<float>& ol = chain == kChainFm ? out.monL : chain == kChainDab ? out.dabL : out.streamL;
        const std::vector<float>& orr = chain == kChainFm ? out.monR : chain == kChainDab ? out.dabR : out.streamR;
        Measure m = measure(ol, orr, skip);
        m.clip = proc.meters().clipFraction;
        // Judged file by file, and the worst file counts: a listener hears
        // the song that breaks up, not the average.  The first tuned preset
        // held the average at 2 % while one record went to 8 %.
        std::vector<std::pair<size_t, bool>> fr;
        std::vector<float> xl(L), xr(R);
        audible::reference(p, chain == kChainFm, xl, xr);
        audible::Result ar = judge.judgeStereo(xl, xr, ol, orr, skip, &fr);
        m.nmr = ar.nmrDb;
        std::vector<double> hit(files.size(), 0), all(files.size(), 0);
        for (const auto& f : fr) {
            size_t at = f.first >= size_t(ar.lag) ? f.first - size_t(ar.lag) : 0;     // back to input time
            size_t k = size_t(std::upper_bound(sliceAt.begin(), sliceAt.end(), at) - sliceAt.begin()) - 1;
            all[k] += 1; hit[k] += f.second;
        }
        m.audible = 0;
        for (size_t k = 0; k < files.size(); ++k)
            if (all[k] >= 50 && 100 * hit[k] / all[k] >= m.audible) { m.audible = 100 * hit[k] / all[k]; m.worstFile = files[k]; }
        if (mo) *mo = m;
        ++runs;
        return score(m, goal, chain);
    };

    auto t0 = std::chrono::steady_clock::now();
    Params best = base;
    Measure bm;
    double bestScore = evaluate(best, &bm);
    std::string why;
    score(bm, goal, chain, &why);
    std::printf("start:      score %.2f  (%s)\n", bestScore, why.c_str());

    // Pattern search: try each knob up and down; keep what helps; halve the steps when a whole round helps nothing.
    double scale = 1.0;
    while (runs < tries && scale > 0.1) {
        bool improved = false;
        for (const Knob& k : knobs) {
            for (double dir : {1.0, -1.0}) {
                if (runs >= tries) break;
                Params trial = best;
                if (!nudge(trial, k, dir * k.step * scale)) continue;
                Measure m;
                double s = evaluate(trial, &m);
                if (s < bestScore - 0.02) {
                    bestScore = s; best = trial; bm = m; improved = true;
                    std::printf("  try %3d: %-34s %+6.2f -> score %.2f\n", runs, k.name.c_str(), dir * k.step * scale, s);
                    break;                                  // do not undo it by trying the other way
                }
            }
        }
        if (!improved) scale *= 0.5;
    }
    score(bm, goal, chain, &why);
    double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::printf("finished:   score %.2f after %d runs in %.0f s\n            %s\n", bestScore, runs, took, why.c_str());

    // The loudness hold goes back the way the starting settings had it, aimed at what was asked for.
    Params start;
    if (!startPath.empty()) { std::ifstream f(startPath, std::ios::binary); std::stringstream ss; ss << f.rdbuf(); loadText(start, ss.str()); }
    double target = goal.haveLoudness ? goal.loudness : goal.haveRef ? goal.ref.loudness : bm.loudness;
    if (chain == kChainStream) { best.streamLoud.enabled = start.streamLoud.enabled; best.streamLoud.targetLufs = std::clamp(target, -30.0, -9.0); }
    if (chain == kChainDab) { best.dabLoud.enabled = start.dabLoud.enabled; best.dabLoud.targetLufs = std::clamp(target, -30.0, -9.0); }
    if (chain == kChainFm) best.mpxPower.enabled = start.mpxPower.enabled;

    std::ofstream o(outPath, std::ios::binary);
    if (!o) { std::fprintf(stderr, "cannot write %s\n", outPath.c_str()); return 1; }
    o << "# made by airproc-tune for the " << chainName << " chain; listen before putting it on air\n" << dumpPreset(best);
    std::printf("wrote %s\n", outPath.c_str());
    return 0;
}
