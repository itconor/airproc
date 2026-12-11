// Lock-free ring shared by the sound-card and network audio code.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

// Single-producer single-consumer ring of interleaved float samples.
class SampleRing {
public:
    explicit SampleRing(size_t samples) : buf_(samples), cap_(samples) {}
    size_t avail() const { return size_t(w_.load(std::memory_order_acquire) - r_.load(std::memory_order_acquire)); }
    bool write(const float* p, size_t n) {
        uint64_t w = w_.load(std::memory_order_relaxed);
        if (cap_ - size_t(w - r_.load(std::memory_order_acquire)) < n) return false;
        for (size_t i = 0; i < n; ++i) buf_[(w + i) % cap_] = p[i];
        w_.store(w + n, std::memory_order_release);
        return true;
    }
    bool read(float* p, size_t n) {
        uint64_t r = r_.load(std::memory_order_relaxed);
        if (w_.load(std::memory_order_acquire) - r < n) return false;
        for (size_t i = 0; i < n; ++i) p[i] = buf_[(r + i) % cap_];
        r_.store(r + n, std::memory_order_release);
        return true;
    }
    void drop(size_t n) { r_.store(r_.load(std::memory_order_relaxed) + n, std::memory_order_release); }

private:
    std::vector<float> buf_;
    size_t cap_;
    // 64 bits also where size_t is 32 (a Pi with a 32-bit system): the count never wraps, and the
    // capacity is not a power of two, so a wrap would make the position jump.
    std::atomic<uint64_t> w_{0}, r_{0};
};
