// Best-effort import of a Stereo Tool settings file (.sts).
//
// The file is plain text: [Section] headers with key=value lines.  This reads
// the settings whose meaning is clear from their names and units and maps
// them onto our chain.  It is an approximation: the two processors use
// different algorithms, so an imported preset is a starting point, not a
// copy of the sound.  Nothing here was derived from Stereo Tool's code; the
// mapping comes from reading settings files only.
#pragma once
#include "params.h"
#include <string>
#include <vector>

namespace airproc {

struct StsReport {
    struct Item { std::string key, label, value, from, note; };
    bool ok = false;
    std::string error;
    std::string version;                     // Stereo Tool version that wrote the file, if stated
    std::vector<Item> applied;               // settings we changed
    std::vector<std::string> notes;          // how things were approximated
    std::vector<std::string> unsupported;    // sections that are switched on but have no equivalent here
};

// Applies what it can to p.  Station identity (PI, PS, PTY, radiotext) is
// only touched when includeStation is true.
StsReport importSts(const std::string& text, Params& p, bool includeStation);

} // namespace airproc
