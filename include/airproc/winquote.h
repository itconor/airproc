// One argument of a Windows command line, quoted the way Windows programs take
// a command line apart: inside quote marks, a backslash before each quote
// mark, and the backslashes that come just before a quote mark (or the end)
// doubled.  Without the doubling, an argument ending in a backslash such as
// C:\AirProc\ swallows its closing quote mark and runs into the next one.
#pragma once
#include <string>

namespace airproc {

inline std::string winQuote(const std::string& a) {
    std::string o = "\"";
    size_t slashes = 0;
    for (char ch : a) {
        if (ch == '\\') { ++slashes; continue; }
        if (ch == '"') { o.append(slashes * 2 + 1, '\\'); o += '"'; }
        else { o.append(slashes, '\\'); o += ch; }
        slashes = 0;
    }
    o.append(slashes * 2, '\\');
    o += '"';
    return o;
}

} // namespace airproc
