// Real-time wrapper around the processor: settings can be changed from
// another thread, meters can be read, and the last few seconds of each
// monitor point are kept for listening from the tuning interface.
#pragma once
#include "airproc/finite.h"
#include <new>
#include "airproc/processor.h"
#include "airproc/mic.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

class Engine {
public:
    enum Source { kInput = 0, kFm = 1, kStream = 2, kDab = 3, kMicIn1 = 4, kMic1 = 8, kMicMix = 12, kInDab = 13, kInStream = 14, kSources = 15 };   // 4..7 microphones before processing, 8..11 after; kInput is the FM chain's input, 13 and 14 the DAB and Streaming chains'
    static constexpr int kBlockFrames = 4800;      // 0.1 s monitor blocks
    static constexpr int kKeepBlocks = 40;         // 4 s kept

    explicit Engine(const airproc::Params& p) : params_(p), proc_(p) {
        for (auto& r : ring_) r.assign(size_t(kKeepBlocks) * kBlockFrames * 2, 0);
        for (auto& b : partial_) b.reserve(size_t(kBlockFrames) * 2);
    }

    // ---- control side ----
    void setParams(const airproc::Params& p) {
        std::lock_guard<std::mutex> g(mu_);
        params_ = p;
        dirty_ = true;
    }
    airproc::BlockMeters meters(double& cpuPct) {
        std::lock_guard<std::mutex> g(mu_);
        airproc::BlockMeters m = hist_[0];
        for (int i = 1; i < kHist; ++i) {                // worst case over the last ~100 ms
            const airproc::BlockMeters& h = hist_[i];
            for (int c = 0; c < 2; ++c) m.inPeak[c] = std::max(m.inPeak[c], h.inPeak[c]);
            for (int k = 0; k < airproc::kChains; ++k)
                for (int b = 0; b < airproc::kBands; ++b) {
                    m.compGr[k][b] = std::max(m.compGr[k][b], h.compGr[k][b]);
                    m.limitGr[k][b] = std::max(m.limitGr[k][b], h.limitGr[k][b]);
                }
            for (int k = 0; k < airproc::kChains; ++k) m.chainInPeak[k] = std::max(m.chainInPeak[k], h.chainInPeak[k]);
            m.streamPeak = std::max(m.streamPeak, h.streamPeak);
            m.dabPeak = std::max(m.dabPeak, h.dabPeak);
            m.monPeak = std::max(m.monPeak, h.monPeak);
            m.mpxPeak = std::max(m.mpxPeak, h.mpxPeak);
            m.clipFraction = std::max(m.clipFraction, h.clipFraction);
            m.compositeClipFraction = std::max(m.compositeClipFraction, h.compositeClipFraction);
            for (int k = 0; k < airproc::kChains; ++k) m.truePeak[k] = std::max(m.truePeak[k], h.truePeak[k]);
            for (int k = 0; k < airproc::kChains; ++k) m.expanderDb[k] = std::max(m.expanderDb[k], h.expanderDb[k]);
            m.hfLimitDb = std::max(m.hfLimitDb, h.hfLimitDb);
            m.bassClipFraction = std::max(m.bassClipFraction, h.bassClipFraction);
        }
        const airproc::BlockMeters& last = hist_[(histPos_ + kHist - 1) % kHist];      // slow readings: the newest
        for (int k = 0; k < airproc::kChains; ++k) {
            for (int b = 0; b < airproc::kBands; ++b) m.mbGainDb[k][b] = last.mbGainDb[k][b];
            m.loudM[k] = last.loudM[k]; m.loudS[k] = last.loudS[k]; m.trimDb[k] = last.trimDb[k];
            m.speechProb[k] = last.speechProb[k]; m.speech[k] = last.speech[k];
        }
        m.mpxPowerDbr = last.mpxPowerDbr; m.mpxPowerRedDb = last.mpxPowerRedDb;
        m.fmAudibleShare = last.fmAudibleShare; m.fmAdaptDb = last.fmAdaptDb;
        for (int k = 0; k < airproc::kChains; ++k) { m.corr[k] = last.corr[k]; m.sideDb[k] = last.sideDb[k]; }
        m.agcGainDb = hist_[(histPos_ + kHist - 1) % kHist].agcGainDb;
        for (int k = 0; k < airproc::kChains; ++k) m.chainAgcDb[k] = hist_[(histPos_ + kHist - 1) % kHist].chainAgcDb[k];
        cpuPct = cpu_;
        return m;
    }
    void setMicParams(const airproc::MicBankParams& p) {
        std::lock_guard<std::mutex> g(mu_);
        micParams_ = p;
        micDirty_ = true;
    }
    airproc::MicBankMeters micMeters() {
        std::lock_guard<std::mutex> g(mu_);
        airproc::MicBankMeters m = micHist_[(histPos_ + kHist - 1) % kHist];        // slow readings: the newest
        for (int i = 0; i < kHist; ++i) {
            const airproc::MicBankMeters& h = micHist_[i];
            for (int k = 0; k < airproc::kMics; ++k) {
                airproc::MicMeters& a = m.mic[k];
                const airproc::MicMeters& b = h.mic[k];
                a.inPeak = std::max(a.inPeak, b.inPeak); a.outPeak = std::max(a.outPeak, b.outPeak);
                a.deessGr = std::max(a.deessGr, b.deessGr); a.limGr = std::max(a.limGr, b.limGr);
                for (int j = 0; j < airproc::kMicBands; ++j) { a.gateGr[j] = std::max(a.gateGr[j], b.gateGr[j]); a.compGr[j] = std::max(a.compGr[j], b.compGr[j]); }
            }
            m.mixPeak = std::max(m.mixPeak, h.mixPeak); m.mixLimGr = std::max(m.mixLimGr, h.mixLimGr);
        }
        return m;
    }
    // Copies monitor blocks [from, newest) for one source; returns the next
    // block index to ask for.  A stale or negative index starts near "now".
    long long readMonitor(int src, long long from, int maxBlocks, std::vector<int16_t>& out) {
        std::lock_guard<std::mutex> g(mu_);
        long long have = blocks_;
        if (from < 0 || from > have || have - from > kKeepBlocks - 2) from = std::max<long long>(0, have - 3);
        long long to = std::min<long long>(have, from + maxBlocks);
        const size_t per = size_t(kBlockFrames) * 2;
        for (long long b = from; b < to; ++b) {
            const int16_t* p = &ring_[src][size_t(b % kKeepBlocks) * per];
            out.insert(out.end(), p, p + per);
        }
        return to;
    }

    // The newest audio of one monitor point, for the spectrum display.
    std::vector<int16_t> recent(int src, int blocks) {
        std::vector<int16_t> out;
        std::lock_guard<std::mutex> g(mu_);
        const size_t per = size_t(kBlockFrames) * 2;
        for (long long b = std::max<long long>(0, blocks_ - blocks); b < blocks_; ++b) {
            const int16_t* p = &ring_[src][size_t(b % kKeepBlocks) * per];
            out.insert(out.end(), p, p + per);
        }
        return out;
    }
    std::vector<float> recentMpx() {
        std::lock_guard<std::mutex> g(mu_);
        std::vector<float> out(mpx_.size());
        for (size_t i = 0; i < mpx_.size(); ++i) out[i] = mpx_[(mpxPos_ + i) % mpx_.size()];
        return out;
    }

    // ---- audio side ----
    // The four microphones: in[i] = n samples or null.  Call before process()
    // for the same block; fills out.mic[] and out.micMix.
    void processMics(const float* const* in, size_t n, airproc::Output& out) {
        if (micDirty_.exchange(false)) {
            airproc::MicBankParams p;
            { std::lock_guard<std::mutex> g(mu_); p = micParams_; }
            mics_.update(p);
            micLat_ = mics_.latency(); micMixLat_ = mics_.mixLatency();
        }
        mics_.process(in, n, out.mic, out.micMix);
        for (int k = 0; k < airproc::kMics; ++k)
            for (size_t i = 0; i < n; ++i) {
                float v = in[k] ? in[k][i] : 0.0f;
                push(kMicIn1 + k, v, v);
                push(kMic1 + k, out.mic[k][i], out.mic[k][i]);
            }
        for (size_t i = 0; i < n; ++i) push(kMicMix, out.micMix[i], out.micMix[i]);
        micNow_ = mics_.meters();
    }
    // The same in two halves, for the low-delay path (mic_fast.h): micsRun in
    // the sound card's thread, micsShow later in the processing loop with
    // what it produced.  Only one of the two ways runs at a time.
    void micsRun(const float* const* in, size_t n, std::vector<float>* out, std::vector<float>& mix, airproc::MicBankMeters& m) {
        if (micDirty_.exchange(false)) {
            airproc::MicBankParams p;
            { std::lock_guard<std::mutex> g(mu_); p = micParams_; }
            mics_.update(p);
            micLat_ = mics_.latency(); micMixLat_ = mics_.mixLatency();
        }
        mics_.process(in, n, out, mix);
        m = mics_.meters();
    }
    void micsShow(const std::vector<float>* in, size_t n, const airproc::Output& out, const airproc::MicBankMeters& m) {
        for (int k = 0; k < airproc::kMics; ++k)
            for (size_t i = 0; i < n; ++i) {
                push(kMicIn1 + k, in[k][i], in[k][i]);
                push(kMic1 + k, out.mic[k][i], out.mic[k][i]);
            }
        for (size_t i = 0; i < n; ++i) push(kMicMix, out.micMix[i], out.micMix[i]);
        micNow_ = m;
    }
    // Samples of delay through one microphone and through the mix, as now set.
    int micLatency() const { return micLat_.load(); }
    int micMixLatency() const { return micMixLat_.load(); }
    // out is cleared and refilled: n frames of stream/monitor, 4n of MPX.
    void process(const float* l, const float* r, size_t n, airproc::Output& out) {
        const float* ls[airproc::kChains] = {l, l, l};
        const float* rs[airproc::kChains] = {r, r, r};
        process(ls, rs, n, out);
    }
    // A chain that is switched off is not processed and gives silence.
    void setChainOff(int k, bool off) { chainOff_[k] = off; }
    int resets() const { return resets_.load(); }        // times the processor was started afresh after a bad value
    std::atomic<int> resets_{0};
    std::atomic<bool> chainOff_[3] = {{false}, {false}, {false}};
    // One input per chain (FM, DAB, Streaming).  "Input" on Listen is the FM chain's.
    void process(const float* const* ls, const float* const* rs, size_t n, airproc::Output& out) {
        const float *l = ls[airproc::kChainFm], *r = rs[airproc::kChainFm];
        auto t0 = std::chrono::steady_clock::now();
        if (dirty_.exchange(false)) {
            airproc::Params p;
            { std::lock_guard<std::mutex> g(mu_); p = params_; }
            proc_.update(p);
        }
        proc_.setActive(!chainOff_[0].load(), !chainOff_[1].load(), !chainOff_[2].load());
        out.clear();
        proc_.process(ls, rs, n, out);
        // Last line of defence: if anything that is not a number reaches an
        // output, the block is silenced and the processor started afresh, so
        // the fault lasts a tenth of a second and not until someone restarts.
        {
            bool bad = false;
            for (const std::vector<float>* b : {&out.streamL, &out.streamR, &out.dabL, &out.dabR, &out.mpx, &out.monL, &out.monR, &out.cueL, &out.cueR})
                if (!airproc::allFinite(b->data(), b->size())) bad = true;
            if (bad) {
                for (std::vector<float>* b : {&out.streamL, &out.streamR, &out.dabL, &out.dabR, &out.mpx, &out.monL, &out.monR, &out.cueL, &out.cueR}) std::fill(b->begin(), b->end(), 0.0f);
                airproc::Params p;
                { std::lock_guard<std::mutex> g(mu_); p = params_; }
                proc_.~Processor();
                new (&proc_) airproc::Processor(p);
                ++resets_;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            push(kInput, l[i], r[i]);
            push(kInDab, ls[airproc::kChainDab][i], rs[airproc::kChainDab][i]);
            push(kInStream, ls[airproc::kChainStream][i], rs[airproc::kChainStream][i]);
            push(kFm, out.monL[i], out.monR[i]);
            push(kStream, out.streamL[i], out.streamR[i]);
            push(kDab, out.dabL[i], out.dabR[i]);
        }
        double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard<std::mutex> g(mu_);
        for (float v : out.mpx) { mpx_[mpxPos_] = v; mpxPos_ = mpxPos_ + 1 == mpx_.size() ? 0 : mpxPos_ + 1; }
        hist_[histPos_] = proc_.blockMeters();
        micHist_[histPos_] = micNow_;
        histPos_ = (histPos_ + 1) % kHist;
        cpu_ += 0.05 * (100.0 * took / (double(n) / 48000.0) - cpu_);
        if (partial_[0].size() >= size_t(kBlockFrames) * 2) {
            const size_t per = size_t(kBlockFrames) * 2;
            for (int s = 0; s < kSources; ++s) {
                if (partial_[s].size() < per) partial_[s].resize(per, 0);     // a source nothing was put in this block
                std::copy(partial_[s].begin(), partial_[s].begin() + long(per), ring_[s].begin() + long(size_t(blocks_ % kKeepBlocks) * per));
                partial_[s].erase(partial_[s].begin(), partial_[s].begin() + long(per));
            }
            ++blocks_;
        }
    }

private:
    static int16_t q(float v) {
        float s = v * 32767.0f;
        return int16_t(s > 32767.0f ? 32767.0f : (s < -32768.0f ? -32768.0f : s));
    }
    void push(int s, float l, float r) { partial_[s].push_back(q(l)); partial_[s].push_back(q(r)); }

    static constexpr int kHist = 10;
    std::mutex mu_;
    std::atomic<bool> dirty_{false};
    airproc::Params params_;
    airproc::Processor proc_;
    airproc::BlockMeters hist_[kHist];
    std::atomic<bool> micDirty_{false};
    std::atomic<int> micLat_{airproc::MicProcessor::kLatency}, micMixLat_{airproc::MicProcessor::kLatency + 71};
    airproc::MicBankParams micParams_;
    airproc::MicBank mics_;
    airproc::MicBankMeters micHist_[kHist], micNow_;
    int histPos_ = 0;
    double cpu_ = 0;
    std::vector<int16_t> ring_[kSources], partial_[kSources];
    long long blocks_ = 0;
    std::vector<float> mpx_ = std::vector<float>(16384, 0.0f);
    size_t mpxPos_ = 0;
};
