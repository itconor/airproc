// UECP (the RDS Forum's Universal Encoder Communication Protocol, SPB 490):
// reads the frames a playout system or an RDS management system sends to an
// RDS encoder, and takes from them what this encoder sends: PI, PS,
// radiotext, PTY, TP/TA and the music/speech flag.  Other messages are
// passed over.
//
// A frame is  FE  address(2) sequence(1) length(1) message(length) crc(2)  FF
// with FD, FE and FF inside it sent as FD 00, FD 01, FD 02.  The CRC is the
// CCITT one (x^16+x^12+x^5+1, start FFFF, inverted) over address to message.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace airproc {

struct UecpUpdate {
    int pi = -1, pty = -1, tp = -1, ta = -1, ms = -1;   // -1 = not in this frame
    bool hasPs = false, hasRt = false;
    std::string ps, rt;
    int messages = 0;
};

inline uint16_t uecpCrc(const uint8_t* d, size_t n) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        crc = uint16_t((crc >> 8) | (crc << 8));
        crc ^= d[i];
        crc ^= uint16_t((crc & 0xFF) >> 4);
        crc ^= uint16_t(crc << 12);
        crc ^= uint16_t((crc & 0xFF) << 5);
    }
    return uint16_t(crc ^ 0xFFFF);
}

// One frame, from its FE to its FF.  False if it is not a whole, sound frame.
inline bool uecpFrame(const uint8_t* d, size_t n, UecpUpdate& u) {
    if (n < 8 || d[0] != 0xFE || d[n - 1] != 0xFF) return false;
    std::vector<uint8_t> f;
    for (size_t i = 1; i + 1 < n; ++i) {
        if (d[i] == 0xFD) { if (i + 2 >= n || d[i + 1] > 2) return false; f.push_back(uint8_t(0xFD + d[++i])); }
        else f.push_back(d[i]);
    }
    if (f.size() < 6) return false;
    size_t len = f[3];
    if (f.size() != 4 + len + 2) return false;
    if (uecpCrc(f.data(), 4 + len) != uint16_t(f[4 + len] << 8 | f[5 + len])) return false;
    const uint8_t* m = f.data() + 4;
    size_t i = 0;
    auto text = [](const uint8_t* p, size_t k) { std::string s; for (size_t j = 0; j < k; ++j) s += (p[j] >= 0x20 && p[j] < 0x7F) ? char(p[j]) : ' '; return s; };
    while (i < len) {
        uint8_t mec = m[i];
        if (mec == 0x01 && i + 5 <= len) { u.pi = m[i + 3] << 8 | m[i + 4]; i += 5; }
        else if (mec == 0x02 && i + 11 <= len) { u.hasPs = true; u.ps = text(m + i + 3, 8); i += 11; }
        else if (mec == 0x03 && i + 4 <= len) { u.tp = (m[i + 3] >> 1) & 1; u.ta = m[i + 3] & 1; i += 4; }
        else if (mec == 0x04 && i + 4 <= len) { i += 4; }                       // decoder information: not used
        else if (mec == 0x05 && i + 4 <= len) { u.ms = m[i + 3] & 1; i += 4; }
        else if (mec == 0x07 && i + 4 <= len) { u.pty = m[i + 3] & 31; i += 4; }
        else if (mec == 0x0A && i + 4 <= len && i + 4 + m[i + 3] <= len) {
            size_t mel = m[i + 3];                                              // first byte: buffer and toggle bits, then the text
            u.hasRt = true;
            u.rt = mel > 1 ? text(m + i + 5, mel - 1) : std::string();
            while (!u.rt.empty() && (u.rt.back() == ' ' || u.rt.back() == '\r')) u.rt.pop_back();
            i += 4 + mel;
        }
        else break;                                                             // a message this encoder does not know: its length is not known either
        ++u.messages;
    }
    return u.messages > 0;
}

// Every whole frame in a run of bytes (a datagram, or what a stream has given so far).
inline bool uecpParse(const uint8_t* d, size_t n, UecpUpdate& u) {
    bool any = false;
    for (size_t i = 0; i < n; ++i) {
        if (d[i] != 0xFE) continue;
        size_t e = i + 1;
        while (e < n && d[e] != 0xFF && d[e] != 0xFE) ++e;
        if (e < n && d[e] == 0xFF) { any = uecpFrame(d + i, e - i + 1, u) || any; i = e; }
    }
    return any;
}

} // namespace airproc
