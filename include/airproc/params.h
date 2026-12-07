// Named access to every setting: one table drives the preset files, the
// control API and the tuning interface.
#pragma once
#include "processor.h"
#include <functional>
#include <string>
#include <vector>

namespace airproc {

struct ParamDef {
    std::string key, label, group, unit;
    double min, max, step;
    bool isBool;
    std::function<double(const Params&)> get;
    std::function<void(Params&, double)> set;
};

const std::vector<ParamDef>& paramDefs();

// Set one setting from text.  Numeric keys come from paramDefs(); the station
// keys are rds.pi (hex), rds.pty, rds.ps and rds.rt.  Values are clamped.
bool setParam(Params& p, const std::string& key, const std::string& value);

// "key=value" lines.  A preset holds the processing settings only; the
// station identity (RDS) is saved separately so loading a preset never
// changes who you are on air.
std::string dumpPreset(const Params& p);
std::string dumpStation(const Params& p);
int loadText(Params& p, const std::string& text);   // returns lines applied

} // namespace airproc
