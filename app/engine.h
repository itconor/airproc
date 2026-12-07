// Real-time wrapper around the processor: settings can be changed from
// another thread, meters can be read, and the last few seconds of each
// monitor point are kept for listening from the tuning interface.
#pragma once
#include "airproc/processor.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

class Engine {
public:
    enum Source { kInput = 0, kFm = 1, kStream = 2, kDab = 3, kSources = 4 };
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
        }
        const airproc::BlockMeters& last = hist_[(histPos_ + kHist - 1) % kHist];      // slow readings: the newest
        for (int k = 0; k < airproc::kChains; ++k) {
            for (int b = 0; b < airproc::kBands; ++b) m.mbGainDb[k][b] = last.mbGainDb[k][b];
            m.loudM[k] = last.loudM[k]; m.loudS[k] = last.loudS[k]; m.trimDb[k] = last.trimDb[k];
            m.speechProb[k] = last.speechProb[k]; m.speech[k] = last.speech[k];
        }
        m.mpxPowerDbr = last.mpxPowerDbr; m.mpxPowerRedDb = last.mpxPowerRedDb;
        m.agcGainDb = hist_[(histPos_ + kHist - 1) % kHist].agcGainDb;
        for (int k = 0; k < airproc::kChains; ++k) m.chainAgcDb[k] = hist_[(histPos_ + kHist - 1) % kHist].chainAgcDb[k];
        cpuPct = cpu_;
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
    // out is cleared and refilled: n frames of stream/monitor, 4n of MPX.
    void process(const float* l, const float* r, size_t n, airproc::Output& out) {
        const float* ls[airproc::kChains] = {l, l, l};
        const float* rs[airproc::kChains] = {r, r, r};
        process(ls, rs, n, out);
    }
    // One input per chain (FM, DAB, Streaming).  "Input" on Listen is the FM chain's.
    void process(const float* const* ls, const float* const* rs, size_t n, airproc::Output& out) {
        const float *l = ls[airproc::kChainFm], *r = rs[airproc::kChainFm];
        auto t0 = std::chrono::steady_clock::now();
        if (dirty_.exchange(false)) {
            airproc::Params p;
            { std::lock_guard<std::mutex> g(mu_); p = params_; }
            proc_.update(p);
        }
        out.clear();
        proc_.process(ls, rs, n, out);
        for (size_t i = 0; i < n; ++i) {
            push(kInput, l[i], r[i]);
            push(kFm, out.monL[i], out.monR[i]);
            push(kStream, out.streamL[i], out.streamR[i]);
            push(kDab, out.dabL[i], out.dabR[i]);
        }
        double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard<std::mutex> g(mu_);
        for (float v : out.mpx) { mpx_[mpxPos_] = v; mpxPos_ = mpxPos_ + 1 == mpx_.size() ? 0 : mpxPos_ + 1; }
        hist_[histPos_] = proc_.blockMeters();
        histPos_ = (histPos_ + 1) % kHist;
        cpu_ += 0.05 * (100.0 * took / (double(n) / 48000.0) - cpu_);
        if (partial_[0].size() >= size_t(kBlockFrames) * 2) {
            const size_t per = size_t(kBlockFrames) * 2;
            for (int s = 0; s < kSources; ++s) {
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
    int histPos_ = 0;
    double cpu_ = 0;
    std::vector<int16_t> ring_[kSources], partial_[kSources];
    long long blocks_ = 0;
    std::vector<float> mpx_ = std::vector<float>(16384, 0.0f);
    size_t mpxPos_ = 0;
};
