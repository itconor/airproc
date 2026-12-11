#include "airproc/rdstext.h"
#include "airproc/fm.h"
#include <cstdlib>
#include <cctype>
#include <cstring>

namespace airproc {

// ---------------------------------------------------------------- RDS ------

// Impulse response of the RDS shaping filter H(f) = cos(pi f td / 4),
// |f| <= 2/td, with td = 1 bit.
static double rdsShape(double t) {
    const double a = kPi / 4, b = 2 * kPi * t;
    auto term = [](double x) { return std::fabs(x) < 1e-9 ? 2.0 : std::sin(2 * x) / x; };
    return term(a + b) + term(a - b);
}

RdsEncoder::RdsEncoder() {
    const int per = 3072, span = 9;
    pulse_.resize(size_t(per) * span);
    for (int k = 0; k < per * span; ++k) {
        double u = double(k) / per - 4.0;
        pulse_[k] = float(rdsShape(u) - rdsShape(u - 0.5));   // biphase symbol for a "1"
    }
    double worst = 0;                                           // peak bound over any data
    for (int f = 0; f < per; ++f) {
        double s = 0;
        for (int i = 0; i < span; ++i) s += std::fabs(pulse_[size_t(i) * per + f]);
        if (s > worst) worst = s;
    }
    norm_ = float(1.0 / worst);
    std::memset(rt_, ' ', sizeof rt_);
}

void RdsEncoder::setPs(const std::string& utf8) {
    const std::string ps = rdsText(utf8);
    for (int i = 0; i < 8; ++i) ps_[i] = i < int(ps.size()) ? ps[i] : ' ';
}

void RdsEncoder::setRt(const std::string& utf8) {
    const std::string rt = rdsText(utf8);
    char next[64];
    for (int i = 0; i < 64; ++i) next[i] = i < int(rt.size()) ? rt[i] : ' ';
    bool had = haveRt_;
    haveRt_ = !rt.empty();
    if (had && std::memcmp(next, rt_, 64) != 0) rtAb_ ^= 1;     // tell receivers the text changed
    if (std::memcmp(next, rt_, 64) != 0) rtpToggle_ ^= 1;
    std::memcpy(rt_, next, 64);
    rtSeg_ = 0;
    findTags();
}

// "Artist - Title": the artist is RT+ content type 4, the title type 1.
void RdsEncoder::findTags() {
    tag_[0][0] = tag_[1][0] = 0; tag_[0][1] = tag_[0][2] = tag_[1][1] = tag_[1][2] = 0;
    int end = 64;
    while (end > 0 && rt_[end - 1] == ' ') --end;
    for (int i = 1; i + 3 < end; ++i)
        if (rt_[i] == ' ' && rt_[i + 1] == '-' && rt_[i + 2] == ' ') {
            int tl = end - (i + 3);
            if (tl > 32) tl = 32;                                // the second tag's length field has five bits
            tag_[0][0] = 4; tag_[0][1] = 0; tag_[0][2] = i - 1;
            tag_[1][0] = 1; tag_[1][1] = i + 3; tag_[1][2] = tl - 1;
            return;
        }
}

void RdsEncoder::setAf(const std::string& list) {
    std::vector<uint8_t> codes;
    size_t i = 0;
    while (i < list.size() && codes.size() < 25) {
        while (i < list.size() && !(std::isdigit(static_cast<unsigned char>(list[i])))) ++i;
        if (i >= list.size()) break;
        char* e = nullptr;
        double f = std::strtod(list.c_str() + i, &e);
        i = size_t(e - list.c_str());
        int code = int(std::lround((f - 87.5) * 10));
        if (code >= 1 && code <= 204) codes.push_back(uint8_t(code));
    }
    if (codes != af_) { af_ = codes; afPos_ = 0; }
}

uint16_t RdsEncoder::checkword(uint16_t info) {
    // remainder of info * x^10 divided by x^10+x^8+x^7+x^5+x^4+x^3+1
    uint16_t reg = 0;
    for (int i = 15; i >= 0; --i) {
        int top = (reg >> 9) & 1, bit = (info >> i) & 1;
        reg = uint16_t((reg << 1) & 0x3FF);
        if (top ^ bit) reg ^= 0x1B9;
    }
    return reg;
}

void RdsEncoder::buildGroup() {
    uint16_t b[4];
    b[0] = pi_;
    uint16_t common = uint16_t((tp_ ? 1 : 0) << 10 | pty_ << 5);
    bool sendRt = haveRt_ && (groupCount_ & 1);
    const bool plus = rtPlus_ && haveRt_ && tag_[0][0] != 0;
    const unsigned slot = groupCount_ & 15;
    if (plus && slot == 6) {
        // 3A: says that group 11A carries RT+ (application 4BD7)
        b[1] = uint16_t(0x3000 | common | 0x16);
        b[2] = 0x0000;
        b[3] = 0x4BD7;
    } else if (plus && (slot == 2 || slot == 10)) {
        // 11A: item toggle, item running, then two tags of type, start, length - 1
        const int t1 = tag_[0][0], s1 = tag_[0][1], l1 = tag_[0][2], t2 = tag_[1][0], s2 = tag_[1][1], l2 = tag_[1][2];
        b[1] = uint16_t(0xB000 | common | rtpToggle_ << 4 | 1 << 3 | (t1 >> 3 & 7));
        b[2] = uint16_t((t1 & 7) << 13 | (s1 & 63) << 7 | (l1 & 63) << 1 | (t2 >> 5 & 1));
        b[3] = uint16_t((t2 & 31) << 11 | (s2 & 63) << 5 | (l2 & 31));
    } else if (sendRt) {
        b[1] = uint16_t(0x2000 | common | rtAb_ << 4 | rtSeg_);
        const unsigned char* c = reinterpret_cast<const unsigned char*>(rt_) + rtSeg_ * 4;
        b[2] = uint16_t(c[0] << 8 | c[1]);
        b[3] = uint16_t(c[2] << 8 | c[3]);
        rtSeg_ = (rtSeg_ + 1) & 15;
    } else {
        int di = psSeg_ == 3 ? 1 : 0;                           // d0 = stereo, sent with segment 3
        b[1] = uint16_t(0x0000 | common | (ta_ ? 1 : 0) << 4 | (ms_ ? 1 : 0) << 3 | di << 2 | psSeg_);
        if (af_.empty()) b[2] = 0xE0CD;                         // no alternative frequencies
        else {
            // Method A: the count with the first frequency, then two at a time, filled out with 205.
            const size_t n = af_.size();
            if (afPos_ == 0) { b[2] = uint16_t((224 + n) << 8 | af_[0]); afPos_ = 1; }
            else {
                uint8_t a = af_[afPos_], c2 = afPos_ + 1 < n ? af_[afPos_ + 1] : 205;
                b[2] = uint16_t(a << 8 | c2);
                afPos_ += 2;
            }
            if (afPos_ >= n) afPos_ = 0;
        }
        const unsigned char* c = reinterpret_cast<const unsigned char*>(ps_) + psSeg_ * 2;
        b[3] = uint16_t(c[0] << 8 | c[1]);
        psSeg_ = (psSeg_ + 1) & 3;
    }
    ++groupCount_;
    static const uint16_t off[4] = {kOffA, kOffB, kOffC, kOffD};
    for (int i = 0; i < 4; ++i) blocks_[i] = uint32_t(b[i]) << 10 | uint32_t(checkword(b[i]) ^ off[i]);
    bitPos_ = 0;
}

int RdsEncoder::nextSymbol() {
    if (bitPos_ >= 104) buildGroup();
    int bit = (blocks_[bitPos_ / 26] >> (25 - bitPos_ % 26)) & 1;
    ++bitPos_;
    prevDiff_ ^= bit;                                           // differential encoding
    return prevDiff_ ? 1 : -1;
}

float RdsEncoder::next() {
    float acc = 0;
    for (int i = 0; i < 9; ++i) acc += float(sym_[i]) * pulse_[size_t(8 - i) * 3072 + frac_];
    frac_ += 19;
    if (frac_ >= 3072) {
        frac_ -= 3072;
        for (int i = 0; i < 8; ++i) sym_[i] = sym_[i + 1];
        sym_[8] = nextSymbol();
    }
    return acc * norm_;
}

// ------------------------------------------------------- stereo encoder ----

void MpxEncoder::update(const MpxParams& p) {
    p_ = p;
    drive_ = float(dbToLin(p.compositeDriveDb));
    double used = (p.stereo ? p.pilotLevel : 0) + (p.rdsEnabled ? p.rdsLevel : 0);
    audioLevel_ = float(1.0 - used);
}

void MpxEncoder::setup(const MpxParams& p) {
    update(p);
    for (int k = 0; k < 192; ++k) sin_[k] = float(std::sin(2 * kPi * k / 192.0));
    notch_[0].setNotch(kMpxRate, 19000.0, 6.0);
    notch_[1].setNotch(kMpxRate, 19000.0, 6.0);
    lp_.setTaps(designLowpass(441, 53800.0 / kMpxRate, 60));
    dly_.set(lp_.delay());
    dmod_ = lp_.delay() % 192;
}

} // namespace airproc
