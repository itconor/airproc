// Minimal WAV reader / writer for the command-line tools.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct WavData {
    int rate = 0, channels = 0;
    std::vector<std::vector<float>> ch;   // one vector per channel
};

inline bool readWav(const std::string& path, WavData& w, std::string& err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { err = "cannot open " + path; return false; }
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    size_t got;
    while ((got = std::fread(buf, 1, sizeof buf, f)) > 0) d.insert(d.end(), buf, buf + got);
    std::fclose(f);
    if (d.size() < 12 || std::memcmp(&d[0], "RIFF", 4) || std::memcmp(&d[8], "WAVE", 4)) { err = "not a WAV file"; return false; }
    auto u16 = [&](size_t o) { return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8; };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    int fmt = 0, bits = 0;
    size_t dataOff = 0, dataLen = 0;
    for (size_t o = 12; o + 8 <= d.size();) {
        size_t len = u32(o + 4), body = o + 8;
        if (!std::memcmp(&d[o], "fmt ", 4) && body + 16 <= d.size()) {
            fmt = int(u16(body)); w.channels = int(u16(body + 2)); w.rate = int(u32(body + 4)); bits = int(u16(body + 14));
            if (fmt == 0xFFFE && body + 26 <= d.size()) fmt = int(u16(body + 24));
        } else if (!std::memcmp(&d[o], "data", 4)) {
            dataOff = body; dataLen = len;
            if (dataOff + dataLen > d.size()) dataLen = d.size() - dataOff;
            break;
        }
        o = body + len + (len & 1);
    }
    if (!dataOff || w.channels < 1 || !(fmt == 1 || fmt == 3)) { err = "unsupported WAV format"; return false; }
    int bytes = bits / 8;
    if (!((fmt == 1 && (bytes == 2 || bytes == 3 || bytes == 4)) || (fmt == 3 && bytes == 4))) { err = "unsupported sample size"; return false; }
    size_t frames = dataLen / (size_t(bytes) * w.channels);
    w.ch.assign(w.channels, std::vector<float>(frames));
    const uint8_t* p = &d[dataOff];
    for (size_t i = 0; i < frames; ++i)
        for (int c = 0; c < w.channels; ++c, p += bytes) {
            float v;
            if (fmt == 3) std::memcpy(&v, p, 4);
            else if (bytes == 2) v = float(int16_t(p[0] | p[1] << 8)) / 32768.0f;
            else if (bytes == 3) v = float(int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) >> 8) / 8388608.0f;
            else v = float(int32_t(uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24)) / 2147483648.0f;
            w.ch[c][i] = v;
        }
    return true;
}

// 32-bit float WAV.
inline bool writeWav(const std::string& path, int rate, const std::vector<const std::vector<float>*>& ch) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    uint32_t nch = uint32_t(ch.size()), frames = uint32_t(ch[0]->size()), dataLen = frames * nch * 4;
    auto put32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto put16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); put32(36 + dataLen); std::fwrite("WAVEfmt ", 1, 8, f);
    put32(16); put16(3); put16(uint16_t(nch)); put32(uint32_t(rate)); put32(uint32_t(rate) * nch * 4); put16(uint16_t(nch * 4)); put16(32);
    std::fwrite("data", 1, 4, f); put32(dataLen);
    std::vector<float> inter(size_t(frames) * nch);
    for (uint32_t i = 0; i < frames; ++i)
        for (uint32_t c = 0; c < nch; ++c) inter[size_t(i) * nch + c] = (*ch[c])[i];
    std::fwrite(inter.data(), 4, inter.size(), f);
    std::fclose(f);
    return true;
}
