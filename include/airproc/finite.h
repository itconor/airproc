// Tests for "not a number" and infinity.
//
// The release build uses -ffast-math, which lets the compiler assume that no
// value is ever NaN or infinite.  It then removes every test for them: v == v,
// std::isfinite, and even a look at the bits when it can see through it.  So
// these are ordinary functions in a file of their own (src/finite.cpp) that is
// built WITHOUT fast maths; do not make them inline.  One NaN in a filter's
// memory stays there for ever, so settings and audio are checked on the way in.
#pragma once
#include <cstddef>
#include <string>

namespace airproc {

bool finiteBits(double v);
bool finiteBits(float v);
// The sample, or 0 when it is NaN or infinite.
float finiteOrZero(float v);
// True when every one of the n samples is a number.
bool allFinite(const float* p, size_t n);
// A number from text.  False for text that is not a number, and for nan and inf in any spelling.
bool parseFinite(const std::string& text, double& v);

} // namespace airproc
