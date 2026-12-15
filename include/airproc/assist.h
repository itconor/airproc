// Tuning assistant: the operator says what they hear, a language model reads
// the settings and the meters and proposes changes, and the operator accepts
// or refuses each one.  Nothing here changes a setting by itself.
//
// The model is whichever the station set up: Anthropic's Claude over its
// API, or a model on an Ollama server of the station's own.  Until one is
// set up nothing is sent anywhere.  No audio is ever sent: the model gets
// setting names and values, meter readings and the operator's words.
//
// This file builds the requests, reads the answers and checks every proposed
// change against the settings list.  Sending is done by the application.
#pragma once
#include "params.h"
#include "playout.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace airproc {
namespace assist {

struct Config {
    std::string provider;        // "" (off), "claude" or "ollama"
    std::string model;           // empty = the default for the provider
    std::string url;             // Ollama: where the server is, e.g. http://localhost:11434
};
inline const char* kClaudeModel = "claude-opus-5-5";
inline const char* kOllamaModel = "llama3.1";
inline std::string modelOf(const Config& c) { return !c.model.empty() ? c.model : c.provider == "ollama" ? kOllamaModel : kClaudeModel; }

struct Change {
    std::string key, label, group, unit, why;
    double from = 0, to = 0;
    bool isBool = false;
};
struct Answer {
    bool ok = false;
    std::string reply, error, model;
    std::vector<Change> changes;
    std::vector<std::string> dropped;      // proposals that were not allowed, with the reason
};

inline std::string q(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + "\"";
}
inline std::string numText(double v) {
    char b[40];
    std::snprintf(b, sizeof b, "%.4g", v);
    return b;
}

// Settings the assistant may not propose: what goes out on the multiplex
// (pilot, RDS and composite levels) and the multiplex power limit are set to
// a licence or a measurement, not to taste.
inline bool mayChange(const ParamDef& d) { return d.group != "Stereo & RDS" && d.group != "FM power"; }

// One line per setting: what it is called and what it may be.  The same on
// every question, so it can be cached.
inline std::string reference() {
    std::string o;
    for (const ParamDef& d : paramDefs()) {
        o += d.key + " | " + d.group + " | " + d.label + " | ";
        o += d.isBool ? "0 or 1" : numText(d.min) + " to " + numText(d.max) + (d.unit.empty() ? "" : " " + d.unit) + ", step " + numText(d.step);
        if (!mayChange(d)) o += " | LOCKED";
        o += "\n";
    }
    return o;
}
inline std::string values(const Params& p) {
    std::string o;
    for (const ParamDef& d : paramDefs()) o += d.key + "=" + numText(d.get(p)) + "\n";
    return o;
}

inline std::string instructions() {
    return
        "You are the tuning assistant built into AirProc, a broadcast audio processor for FM, DAB and streaming. "
        "The person asking runs a radio station. Many are not audio engineers: they know what they hear, not which control causes it. "
        "They describe what they hear or what they want, and you work out which settings to change.\n\n"
        "What you are given: the list of settings (key | group | label | allowed values), an explanation of each control written for the operator, "
        "the current value of every setting, a summary of the meters over the last minute or so, and the operator's message. "
        "You cannot hear the audio. Never write as if you had; reason from the settings and the meters, and say so when the meters cannot settle a question.\n\n"
        "How the processor is laid out: the input goes through a high-pass, phase rotator, optional expander and a slow gated AGC. "
        "It then feeds three chains with their own settings, FM (keys starting fm.), DAB (dab.) and streaming (stream.). "
        "Each chain has a five-band crossover, and per band a slow AGC, a compressor and a limiter; band 1 is the bass and band 5 the top. "
        "FM then has pre-emphasis and a final clipper, which is where harshness and distortion on FM usually come from: "
        "more drive into it is louder and dirtier. DAB and streaming end in a look-ahead limiter held to a loudness target.\n\n"
        "How to answer:\n"
        "- Write to the operator in plain words, short. Say what you think is happening and what your changes will do to the sound. No headings, no lists of settings in the reply: the changes are shown to them separately.\n"
        "- Propose the fewest changes that would do it, six at most, in small steps: they can ask again after listening. A change they did not ask for needs a reason they would care about.\n"
        "- Only use keys from the settings list, never one marked LOCKED, and keep each value inside its allowed range. A switch is 0 or 1.\n"
        "- Do not propose a value the setting already has.\n"
        "- Give each change a reason in one plain sentence.\n"
        "- If what they describe could have two different causes and the meters do not say which, ask them one question and propose nothing yet.\n"
        "- If the cause is outside the processor (a clipped or badly encoded source, the playout level, the transmitter, a receiver), say so and propose nothing that would only hide it.\n"
        "- If the message is not about the station's sound or these settings, say briefly that you can only help with the processing, and propose nothing.\n"
        "- Peak deviation, pilot, RDS and multiplex power are set to the station's licence. If they ask for something that needs those, tell them to set it against a modulation monitor.\n"
        "- Each output has its own settings. Change the output they are talking about; if they do not say, assume FM and say that you did.\n";
}

// The shape the model must answer in.
inline std::string schema() {
    return "{\"type\":\"object\",\"properties\":{"
           "\"reply\":{\"type\":\"string\"},"
           "\"changes\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{"
           "\"key\":{\"type\":\"string\"},\"value\":{\"type\":\"number\"},\"why\":{\"type\":\"string\"}},"
           "\"required\":[\"key\",\"value\",\"why\"],\"additionalProperties\":false}}},"
           "\"required\":[\"reply\",\"changes\"],\"additionalProperties\":false}";
}

// help: the page's explanations of the controls.  meters, question: from the page.
inline std::string systemText(const std::string& help) {
    return instructions() + "\nSettings (key | group | label | allowed values):\n" + reference() +
           (help.empty() ? "" : "\nWhat each control does, as the operator's page explains it:\n" + help);
}
inline std::string userText(const Params& p, const std::string& meters, const std::string& question) {
    return "Current settings:\n" + values(p) + "\nMeters:\n" + (meters.empty() ? "(none)\n" : meters) + "\nThe operator says:\n" + question + "\n";
}

// Declined requests are sent on to another model by the service itself, on
// the models that offer it.
inline bool hasFallback(const std::string& model) {
    return model.compare(0, 15, "claude-opus-5-5") == 0 || model.compare(0, 14, "claude-fable-5") == 0 || model.compare(0, 17, "claude-sonnet-5-5") == 0;
}
inline std::string claudeBody(const Config& c, const std::string& system, const std::string& user) {
    const std::string model = modelOf(c);
    return "{\"model\":" + q(model) + ",\"max_tokens\":16000," +
           (hasFallback(model) ? "\"fallbacks\":\"default\"," : "") +
           "\"output_config\":{\"effort\":\"medium\",\"format\":{\"type\":\"json_schema\",\"schema\":" + schema() + "}},"
           "\"system\":[{\"type\":\"text\",\"text\":" + q(system) + ",\"cache_control\":{\"type\":\"ephemeral\"}}],"
           "\"messages\":[{\"role\":\"user\",\"content\":" + q(user) + "}]}";
}
inline std::string ollamaBody(const Config& c, const std::string& system, const std::string& user) {
    return "{\"model\":" + q(modelOf(c)) + ",\"stream\":false,\"format\":" + schema() + ",\"options\":{\"temperature\":0.2},"
           "\"messages\":[{\"role\":\"system\",\"content\":" + q(system) + "},{\"role\":\"user\",\"content\":" + q(user) + "}]}";
}

// The model's own text out of the service's answer.  status: the HTTP status.
inline bool readClaude(const std::string& body, int status, std::string& text, std::string& model, std::string& err) {
    playout::Json j;
    if (!playout::parseJson(body, j)) { err = status ? "The service answered " + std::to_string(status) + " with something that could not be read." : "The service's answer could not be read."; return false; }
    if (j["type"].str() == "error" || status >= 400) {
        const std::string m = j["error"]["message"].str();
        if (status == 401) err = "The API key was not accepted.";
        else if (status == 429) err = "The service says this key has reached its limit for now. Try again in a minute.";
        else if (status == 529 || status >= 500) err = "The service is busy or has a fault. Try again in a minute.";
        else err = "The service refused the request" + (m.empty() ? std::string(".") : ": " + m);
        return false;
    }
    model = j["model"].str();
    const std::string stop = j["stop_reason"].str();
    if (stop == "refusal") { err = "The model declined to answer that."; return false; }
    if (stop == "max_tokens") { err = "The answer was cut short. Ask again, more simply."; return false; }
    for (const playout::Json& b : j["content"].items)
        if (b["type"].str() == "text") { text = b["text"].str(); return true; }
    err = "The model gave no answer.";
    return false;
}
inline bool readOllama(const std::string& body, int status, std::string& text, std::string& model, std::string& err) {
    playout::Json j;
    if (!playout::parseJson(body, j)) { err = "The answer could not be read. Is that the address of an Ollama server?"; return false; }
    if (!j["error"].str().empty() || status >= 400) { err = "The Ollama server says: " + (j["error"].str().empty() ? "error " + std::to_string(status) : j["error"].str()); return false; }
    model = j["model"].str();
    text = j["message"]["content"].str();
    if (text.empty()) { err = "The model gave no answer."; return false; }
    return true;
}

// Check what the model proposed against the settings as they are.  Anything
// unknown, locked or not a number is dropped; values are held to the
// setting's range and step; a proposal that changes nothing is dropped.
inline Answer vet(const Params& base, const std::string& text) {
    Answer a;
    playout::Json j;
    if (!playout::parseJson(text, j) || j.type != playout::Json::kObject) { a.error = "The model's answer was not in the form asked for. Ask again."; return a; }
    a.reply = j["reply"].str();
    for (const playout::Json& c : j["changes"].items) {
        const std::string key = c["key"].str();
        const ParamDef* def = nullptr;
        for (const ParamDef& d : paramDefs()) if (d.key == key) { def = &d; break; }
        if (!def) { a.dropped.push_back(key + ": not a setting"); continue; }
        if (!mayChange(*def)) { a.dropped.push_back(key + ": the assistant may not change this one"); continue; }
        if (c["value"].type != playout::Json::kNumber) { a.dropped.push_back(key + ": no value"); continue; }
        double v = std::atof(c["value"].s.c_str());
        if (!std::isfinite(v)) { a.dropped.push_back(key + ": no value"); continue; }
        if (def->isBool) v = v >= 0.5 ? 1 : 0;
        else {
            if (def->step > 0) v = def->min + std::round((v - def->min) / def->step) * def->step;
            v = std::max(def->min, std::min(def->max, v));
        }
        const double from = def->get(base);
        if (std::fabs(v - from) < (def->isBool ? 0.5 : std::max(def->step * 0.5, 1e-9))) { a.dropped.push_back(key + ": already at that value"); continue; }
        bool twice = false;
        for (const Change& e : a.changes) if (e.key == key) twice = true;
        if (twice) continue;
        if (a.changes.size() >= 8) { a.dropped.push_back(key + ": too many changes at once"); continue; }
        a.changes.push_back({key, def->label, def->group, def->unit, c["why"].str(), from, v, def->isBool});
    }
    if (a.reply.empty() && a.changes.empty()) { a.error = "The model gave no answer."; return a; }
    a.ok = true;
    return a;
}

inline std::string json(const Answer& a) {
    if (!a.ok) return "{\"ok\":false,\"error\":" + q(a.error) + "}";
    std::string o = "{\"ok\":true,\"reply\":" + q(a.reply) + ",\"model\":" + q(a.model) + ",\"changes\":[";
    for (size_t i = 0; i < a.changes.size(); ++i) {
        const Change& c = a.changes[i];
        o += std::string(i ? "," : "") + "{\"key\":" + q(c.key) + ",\"label\":" + q(c.label) + ",\"group\":" + q(c.group) + ",\"unit\":" + q(c.unit) +
             ",\"why\":" + q(c.why) + ",\"from\":" + numText(c.from) + ",\"to\":" + numText(c.to) + ",\"bool\":" + (c.isBool ? "true" : "false") + "}";
    }
    o += "],\"dropped\":[";
    for (size_t i = 0; i < a.dropped.size(); ++i) o += std::string(i ? "," : "") + q(a.dropped[i]);
    return o + "]}";
}

}  // namespace assist
}  // namespace airproc
