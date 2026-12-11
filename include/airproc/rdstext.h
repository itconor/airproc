// Text for RDS, from the UTF-8 the page and playout systems send.
//
// RDS has its own one-byte character table, and receivers differ in how much
// of it beyond plain ASCII they show correctly.  Sending UTF-8 as it is puts
// two or three wrong characters on the display for every accented letter.  So
// letters are sent without their accents ("Beyoncé" as "Beyonce", "Köln" as
// "Koln"), typographic quotes and dashes as the plain ones, and anything with
// no plain form as "?".  That reads correctly on every receiver.
#pragma once
#include <string>

namespace airproc {

inline std::string rdsText(const std::string& in) {
    // U+00C0..U+00FF and U+0100..U+017F by base letter ('*' = handled below).
    static const char lat1[] = "AAAAAA*CEEEEIIIIDNOOOOOxOUUUUY**aaaaaa*ceeeeiiiidnooooo/ouuuuy*y";
    static const char latA[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIi**JjKkkLlLlLlLlLlNnNnNnnNnOoOoOo**RrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    static_assert(sizeof lat1 == 65 && sizeof latA == 129, "one entry per character");
    std::string o;
    size_t i = 0;
    while (i < in.size()) {
        unsigned char b = static_cast<unsigned char>(in[i]);
        unsigned c = b;
        int more = 0;
        if (b >= 0xF0 && b < 0xF8) { c = b & 0x07u; more = 3; }
        else if (b >= 0xE0) { c = b & 0x0Fu; more = 2; }
        else if (b >= 0xC0) { c = b & 0x1Fu; more = 1; }
        else if (b >= 0x80) { ++i; continue; }                    // a stray continuation byte (text cut in mid-character)
        if (i + size_t(more) >= in.size() + (more ? 0 : 1)) break;     // the last character is cut short
        bool good = true;
        for (int k = 1; k <= more; ++k) {
            unsigned char n = static_cast<unsigned char>(in[i + size_t(k)]);
            if ((n & 0xC0u) != 0x80u) { good = false; break; }
            c = (c << 6) | (n & 0x3Fu);
        }
        if (!good) { ++i; continue; }
        i += size_t(more) + 1;
        if (c < 0x20 || c == 0x7F) continue;
        if (c < 0x80) { o += char(c); continue; }
        switch (c) {
            case 0xA0: o += ' '; break;
            case 0xC6: o += "AE"; break;
            case 0xE6: o += "ae"; break;
            case 0xDE: o += "Th"; break;
            case 0xFE: o += "th"; break;
            case 0xDF: o += "ss"; break;
            case 0x132: o += "IJ"; break;
            case 0x133: o += "ij"; break;
            case 0x152: o += "OE"; break;
            case 0x153: o += "oe"; break;
            case 0x2018: case 0x2019: case 0x201A: case 0x2032: case 0xB4: o += '\''; break;
            case 0x201C: case 0x201D: case 0x201E: case 0x2033: case 0xAB: case 0xBB: o += '"'; break;
            case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x2015: case 0x2212: o += '-'; break;
            case 0x2026: o += "..."; break;
            case 0x2022: case 0xB7: o += '*'; break;
            case 0x20AC: o += "EUR"; break;
            case 0xA3: o += "GBP"; break;
            case 0xA9: o += "(c)"; break;
            case 0xAE: o += "(R)"; break;
            case 0x2122: o += "TM"; break;
            case 0xB0: o += "deg"; break;
            case 0xBD: o += "1/2"; break;
            default:
                if (c >= 0xC0 && c <= 0xFF) o += lat1[c - 0xC0];
                else if (c >= 0x100 && c <= 0x17F) o += latA[c - 0x100];
                else if (c >= 0x300 && c <= 0x36F) {}                // a combining accent on its own: the letter before it stays
                else if (c >= 0x2000 && c <= 0x200A) o += ' ';
                else if (c == 0x200B || c == 0xFEFF || (c >= 0xFE00 && c <= 0xFE0F)) {}
                else o += '?';
        }
    }
    return o;
}

} // namespace airproc
