// Offline harness: WAV in, processed audio + MPX out, with a measurement report.
#include "airproc/processor.h"
#include "airproc/params.h"
#include <fstream>
#include <sstream>
#include "analysis.h"
#include "audible.h"
#include "wav.h"
#include <chrono>
#include <cstdlib>

using namespace airproc;

static void usage() {
    std::puts(
        "airproc <input.wav> [options]\n"
        "  --preset <file>     settings from a preset file (give it before other options)\n"
        "  --stream <file>     48 kHz stereo output for a streaming encoder\n"
        "  --dab <file>        48 kHz stereo output for a DAB encoder\n"
        "  --mpx <file>        192 kHz composite output for an FM exciter\n"
        "  --monitor <file>    48 kHz stereo, as an FM receiver would hear it\n"
        "  --preemph <us>      50 (default), 75 or 0\n"
        "  --drive <dB>        gain into the final FM clipper (default 3)\n"
        "  --stream-drive <dB> gain into the streaming limiter (default 0)\n"
        "  --lf-cancel <0..1>  low-frequency distortion cancelling (default 0.7)\n"
        "  --iterations <n>    overshoot passes in the final clipper (default 4)\n"
        "  --no-composite-clip turn the composite clipper off\n"
        "  --composite-drive <dB>\n"
        "  --mono              no pilot, no stereo subcarrier\n"
        "  --no-rds\n"
        "  --pi <hex> --ps <name> --rt <text> --pty <0..31>\n"
        "  --pilot <percent>   default 9      --rds-level <percent>  default 4\n"
        "  --set key=value     any setting by its preset name (repeatable)\n"
        "  --features          print the speech detector's readings twice a second");
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 2; }
    Params p;
    std::string in = argv[1], streamOut, dabOut, mpxOut, monOut;
    bool features = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string { if (i + 1 >= argc) { usage(); std::exit(2); } return argv[++i]; };
        if (a == "--stream") streamOut = val();
        else if (a == "--preset") {                              // a .preset file, as the tuning page saves them
            std::ifstream f(val(), std::ios::binary);
            if (!f) { std::fprintf(stderr, "cannot open the preset\n"); return 1; }
            std::stringstream ss;
            ss << f.rdbuf();
            loadText(p, ss.str());
        }
        else if (a == "--set") {
            std::string kv = val();
            size_t eq = kv.find('=');
            if (eq == std::string::npos || !setParam(p, kv.substr(0, eq), kv.substr(eq + 1))) { std::fprintf(stderr, "unknown setting %s\n", kv.c_str()); return 2; }
        }
        else if (a == "--features") features = true;
        else if (a == "--dab") dabOut = val();
        else if (a == "--mpx") mpxOut = val();
        else if (a == "--monitor") monOut = val();
        else if (a == "--preemph") p.preEmphasisUs = std::atof(val().c_str());
        else if (a == "--drive") p.fmDriveDb = std::atof(val().c_str());
        else if (a == "--stream-drive") p.streamDriveDb = std::atof(val().c_str());
        else if (a == "--lf-cancel") p.clip.lfCancel = std::atof(val().c_str());
        else if (a == "--iterations") p.clip.iterations = std::atoi(val().c_str());
        else if (a == "--no-composite-clip") p.mpx.compositeClip = false;
        else if (a == "--composite-drive") p.mpx.compositeDriveDb = std::atof(val().c_str());
        else if (a == "--mono") p.mpx.stereo = false;
        else if (a == "--no-rds") p.mpx.rdsEnabled = false;
        else if (a == "--pi") p.rdsPi = uint16_t(std::strtoul(val().c_str(), nullptr, 16));
        else if (a == "--ps") p.rdsPs = val();
        else if (a == "--rt") p.rdsRt = val();
        else if (a == "--pty") p.rdsPty = std::atoi(val().c_str());
        else if (a == "--pilot") p.mpx.pilotLevel = std::atof(val().c_str()) / 100.0;
        else if (a == "--rds-level") p.mpx.rdsLevel = std::atof(val().c_str()) / 100.0;
        else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); usage(); return 2; }
    }

    WavData w;
    std::string err;
    if (!readWav(in, w, err)) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    if (w.channels == 1) { w.ch.push_back(w.ch[0]); w.channels = 2; }
    if (w.rate != 48000) {                                       // bring the input to 48 kHz
        int g = w.rate, b = 48000;
        while (b) { int t = g % b; g = b; b = t; }
        int L = 48000 / g, M = w.rate / g;
        if (L > 640) { std::fprintf(stderr, "unsupported input rate %d\n", w.rate); return 1; }
        auto proto = designResamplerProto(L, M);
        for (int c = 0; c < 2; ++c) {
            Resampler rs(L, M, proto);
            std::vector<float> o;
            o.reserve(size_t(double(w.ch[c].size()) * L / M) + 16);
            for (float v : w.ch[c]) rs.push(v, o);
            w.ch[c].swap(o);
        }
        std::printf("input resampled %d Hz -> 48000 Hz\n", w.rate);
    }
    size_t n = std::min(w.ch[0].size(), w.ch[1].size());
    double secs = double(n) / 48000.0;

    Processor proc(p);
    Output out;
    out.mpx.reserve(n * 4);
    auto t0 = std::chrono::steady_clock::now();
    const size_t blk = 4800;
    for (size_t i = 0; i < n; i += blk) {
        proc.process(&w.ch[0][i], &w.ch[1][i], std::min(blk, n - i), out);
        if (features && (i / blk) % 5 == 4) {
            const SpeechFeatures& f = proc.speechDetector(kChainFm).features();
            std::printf("F %.1f %.3f %.3f %.3f %.1f %.3f %d\n", double(i + blk) / 48000.0, f.quiet, f.zcSpread, f.syll, f.level,
                        proc.speechDetector(kChainFm).probability(), int(proc.speechDetector(kChainFm).speech()));
        }
    }
    double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    if (!streamOut.empty()) writeWav(streamOut, 48000, {&out.streamL, &out.streamR});
    if (!dabOut.empty()) writeWav(dabOut, 48000, {&out.dabL, &out.dabR});
    if (!monOut.empty()) writeWav(monOut, 48000, {&out.monL, &out.monR});
    if (!mpxOut.empty()) writeWav(mpxOut, 192000, {&out.mpx});

    Meters m = proc.meters();
    std::printf("\n%.1f s of audio processed in %.2f s (%.1fx real time, one core)\n", secs, took, secs / took);
    std::printf("\nInput     peak %6.2f dBFS   RMS %6.2f dBFS\n", linToDb(std::max(analysis::peak(w.ch[0]), analysis::peak(w.ch[1]))), analysis::rmsDb(w.ch[0]));
    std::printf("AGC       final gain %+.1f dB\n", m.agcGainDb);
    std::printf("Bands     compressor max GR  %4.1f %4.1f %4.1f %4.1f %4.1f dB\n", m.compMaxDb[0], m.compMaxDb[1], m.compMaxDb[2], m.compMaxDb[3], m.compMaxDb[4]);
    std::printf("          limiter max GR     %4.1f %4.1f %4.1f %4.1f %4.1f dB\n", m.limitMaxDb[0], m.limitMaxDb[1], m.limitMaxDb[2], m.limitMaxDb[3], m.limitMaxDb[4]);
    std::printf("Stream    peak %6.2f dBFS   RMS %6.2f dBFS\n", linToDb(std::max(analysis::peak(out.streamL), analysis::peak(out.streamR))), analysis::rmsDb(out.streamL));
    std::printf("Monitor   peak %6.2f dBFS   RMS %6.2f dBFS\n", linToDb(std::max(analysis::peak(out.monL), analysis::peak(out.monR))), analysis::rmsDb(out.monL));
    std::printf("Band AGC  average gain       %+4.1f %+4.1f %+4.1f %+4.1f %+4.1f dB\n", m.mbAvgDb[0], m.mbAvgDb[1], m.mbAvgDb[2], m.mbAvgDb[3], m.mbAvgDb[4]);
    std::printf("Loudness  programme (gated)  FM monitor %6.1f   DAB %6.1f   Stream %6.1f LUFS\n", m.loudness[kChainFm], m.loudness[kChainDab], m.loudness[kChainStream]);
    std::printf("          true peak          DAB %6.2f   Stream %6.2f dBTP     trim now  DAB %+.1f  Stream %+.1f dB\n", m.truePeakDb[kChainDab], m.truePeakDb[kChainStream], m.trimDb[kChainDab], m.trimDb[kChainStream]);
    std::printf("Speech    detector said speech %.0f %% of the time\n", 100 * m.speechShare);
    std::printf("MPX power (BS.412) highest 60 s %+.2f dBr, last 60 s %+.2f dBr, reduction now %.1f dB\n", m.mpxPowerMaxDbr, m.mpxPowerDbr, m.mpxPowerReductionDb);
    std::printf("Clipper   final clipper touched %.2f %% of samples, composite clipper %.3f %%\n", 100 * m.clipFraction, 100 * m.compositeClipFraction);
    if (m.hfLimitMaxDb > 0.05 || m.bassClipFraction > 0 || m.expanderMaxDb > 0.05)
        std::printf("Stages    HF limiter took off up to %.1f dB at 10 kHz, bass clipper touched %.2f %% of samples, expander up to %.1f dB\n", m.hfLimitMaxDb, 100 * m.bassClipFraction, m.expanderMaxDb);
    std::printf("Clipper   its own distortion audible in %.1f %% of judged frames", m.fmAudiblePct);
    if (p.clipAdapt.enabled) std::printf("; adaptive drive %+.1f dB now, %+.1f to %+.1f dB over the run", m.fmAdaptDb, m.fmAdaptMinDb, m.fmAdaptMaxDb);
    std::printf("\n");
    {   // how much of the distortion a listener could hear (audible.h)
        const size_t settle = std::min(n / 4, size_t(48000 * 8));
        auto line = [&](const char* name, const std::vector<float>& l, const std::vector<float>& r, double fmax) {
            if (l.size() < settle + 48000 * 5) return;
            std::vector<float> xl(w.ch[0]), xr(w.ch[1]);
            audible::reference(p, fmax < 15500.0, xl, xr);
            audible::Result a = audible::Judge(48000.0, fmax).judgeStereo(xl, xr, l, r, settle);
            std::printf("          %-7s audible in %5.1f %% of frames, residue-to-mask %+6.1f dB%s",
                        name, a.audiblePct, a.nmrDb, a.worstHz > 0 ? ", mostly near " : "");
            if (a.worstHz > 0) std::printf("%.0f Hz", a.worstHz);
            std::printf("\n");
        };
        std::printf("Audible   distortion (the output against the input, under the masking of the programme; phase rotation not counted):\n");
        line("FM", out.monL, out.monR, 15000.0);
        line("DAB", out.dabL, out.dabR, 16000.0);
        line("Stream", out.streamL, out.streamR, 16000.0);
    }

    size_t skip = 192000 / 2;                                    // ignore start-up
    if (out.mpx.size() > skip * 2) {
        double pk = analysis::peak(out.mpx, skip);
        size_t over = 0;
        for (size_t i = skip; i < out.mpx.size(); ++i) if (std::fabs(out.mpx[i]) > 1.0f) ++over;
        analysis::Spectrum sp = analysis::welch(out.mpx, kMpxRate);
        std::printf("\nMPX       peak %.2f %% of full modulation (%+.2f dB), %.4f %% of samples over 100 %%\n",
                    100 * pk, linToDb(pk), 100.0 * double(over) / double(out.mpx.size() - skip));
        std::printf("          pilot %.2f %%\n", 100 * std::abs(analysis::tone(out.mpx, kMpxRate, 19000.0, skip)));
        std::printf("          power, dB relative to a 100 %% sine:\n");
        std::printf("            0-15 kHz (L+R)          %7.1f\n", sp.bandDb(0, 15000));
        std::printf("            18.0-18.9 kHz (guard)   %7.1f\n", sp.bandDb(18000, 18900));
        std::printf("            19.1-20.0 kHz (guard)   %7.1f\n", sp.bandDb(19100, 20000));
        std::printf("            23-53 kHz (L-R)         %7.1f\n", sp.bandDb(23000, 53000));
        std::printf("            55-59 kHz (RDS)         %7.1f\n", sp.bandDb(55000, 59000));
        std::printf("            60-96 kHz (should be empty) %7.1f\n", sp.bandDb(60000, 96000));
        if (p.mpx.rdsEnabled) {
            analysis::RdsResult r = analysis::rdsDecode(out.mpx);
            std::printf("RDS       decoded back from the MPX: %d groups, %d blocks good, %d bad\n", r.groups, r.blocksOk, r.blocksBad);
            std::printf("          PI %04X   PS \"%s\"\n          RT \"%s\"\n", r.pi, r.ps.c_str(), r.rt.c_str());
        }
    }
    return 0;
}
