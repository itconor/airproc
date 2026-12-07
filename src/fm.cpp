#include "airproc/fm.h"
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

void RdsEncoder::setPs(const std::string& ps) {
    for (int i = 0; i < 8; ++i) ps_[i] = i < int(ps.size()) ? ps[i] : ' ';
}

void RdsEncoder::setRt(const std::string& rt) {
    char next[64];
    for (int i = 0; i < 64; ++i) next[i] = i < int(rt.size()) ? rt[i] : ' ';
    bool had = haveRt_;
    haveRt_ = !rt.empty();
    if (had && std::memcmp(next, rt_, 64) != 0) rtAb_ ^= 1;     // tell receivers the text changed
    std::memcpy(rt_, next, 64);
    rtSeg_ = 0;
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
    if (sendRt) {
        b[1] = uint16_t(0x2000 | common | rtAb_ << 4 | rtSeg_);
        const unsigned char* c = reinterpret_cast<const unsigned char*>(rt_) + rtSeg_ * 4;
        b[2] = uint16_t(c[0] << 8 | c[1]);
        b[3] = uint16_t(c[2] << 8 | c[3]);
        rtSeg_ = (rtSeg_ + 1) & 15;
    } else {
        int di = psSeg_ == 3 ? 1 : 0;                           // d0 = stereo, sent with segment 3
        b[1] = uint16_t(0x0000 | common | (ta_ ? 1 : 0) << 4 | (ms_ ? 1 : 0) << 3 | di << 2 | psSeg_);
        b[2] = 0xE0CD;                                          // no alternative frequencies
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
