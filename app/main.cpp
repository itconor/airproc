// AirProc: real-time engine with a built-in web tuning interface.
#include "airproc/params.h"
#include "airproc/sts_import.h"
#include "http.h"          // first: on Windows the socket headers must come before anything that pulls in windows.h
#include "audio_io.h"
#include "engine.h"
#include "icecast.h"
#include "net_audio.h"
#include "webstream.h"
#include "router.h"
#include "secrets.h"
#include "auth.h"
#include "insight.h"
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <sstream>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

using namespace airproc;

#ifndef AIRPROC_WEB_DIR
#define AIRPROC_WEB_DIR "web"
#endif

// ------------------------------------------------------------- helpers -----

static std::string jsonStr(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
        else if (c < 0x20 || c >= 0x80) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += char(c);
    }
    return o + "\"";
}
static std::string num(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.6g", v);
    return b;
}
static bool readFile(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}
static bool writeFileAtomic(const std::string& path, const std::string& data) {
    std::string tmp = path + ".tmp";
    { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); if (!f) return false; f << data; if (!f) return false; }
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(tmp), std::filesystem::path(path), ec);   // replaces an existing file on every platform
    return !ec;
}
static std::string cleanName(const std::string& s) {
    std::string o;
    for (char c : s)
        if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '_' || c == '-') o += c;
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o.substr(0, 40);
}
static const std::chrono::steady_clock::time_point kStarted = std::chrono::steady_clock::now();
static double toDb(float lin) { return lin < 1e-6f ? -120.0 : 20.0 * std::log10(lin); }

// --------------------------------------------------------------- state -----

// Which inputs and outputs to open.  Each entry is written the way it is on
// the command line; the page builds the same text.
struct IoConfig {
    std::vector<std::string> inputs, outputs;
    std::string backupDir, netIface;
    std::string route[3];        // per processing chain (FM, DAB, Streaming): the input entry it takes, empty = the on-air programme
    int netTtl = 16, ptpDomain = 0;
    bool ptp = false;

    std::string dump() const {
        std::string o;
        for (const std::string& i : inputs) o += "input=" + i + "\n";
        for (const std::string& x : outputs) o += "output=" + x + "\n";
        o += "routeFm=" + route[0] + "\nrouteDab=" + route[1] + "\nrouteStream=" + route[2] + "\n";
        o += "backup=" + backupDir + "\nnetInterface=" + netIface + "\nnetTtl=" + std::to_string(netTtl) + "\nptp=" + (ptp ? "1" : "0") + "\nptpDomain=" + std::to_string(ptpDomain) + "\n";
        return o;
    }
    void load(const std::string& text) {
        *this = IoConfig();
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "input" && !v.empty()) inputs.push_back(v);
            else if (k == "output" && !v.empty()) outputs.push_back(v);
            else if (k == "backup") backupDir = v;
            else if (k == "routeFm") route[0] = v;
            else if (k == "routeDab") route[1] = v;
            else if (k == "routeStream") route[2] = v;
            else if (k == "netInterface") netIface = v;
            else if (k == "netTtl") netTtl = std::max(1, std::min(255, std::atoi(v.c_str())));
            else if (k == "ptp") ptp = v == "1";
            else if (k == "ptpDomain") ptpDomain = std::max(0, std::min(127, std::atoi(v.c_str())));
        }
    }
};

static std::string fileName(const std::string& path) {
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}
// Checks one input entry and says what to call it.
static bool checkInput(const std::string& spec, std::string& label, std::string& err) {
    if (spec.compare(0, 7, "device:") == 0) {
        if (spec.size() == 7) { err = "no sound card named"; return false; }
        label = "Sound card: " + spec.substr(7);
        return true;
    }
    if (NetSpec::isNet(spec)) { NetSpec n; if (!NetSpec::parse(spec, n, err)) return false; label = n.label; return true; }
    if (WebStreamIn::isWeb(spec)) { if (!WebStreamIn::valid(spec, err)) return false; label = WebStreamIn::labelOf(spec); return true; }
    std::string path = spec.compare(0, 5, "file:") == 0 ? spec.substr(5) : spec;
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(std::filesystem::path(path), ec)) { err = "no such audio file: " + path; return false; }
    label = "File loop: " + fileName(path);
    return true;
}
// Checks one output entry.  safe = the entry with any password hidden.
static bool checkOutput(const std::string& spec, std::string& label, std::string& safe, std::string& err) {
    size_t c = spec.find(':');
    int source = 0;
    if (c == std::string::npos || !AudioIo::parseSource(spec.substr(0, c), source) || c + 1 >= spec.size()) { err = "an output is <fm|dab|stream|mpx>:<where>, got " + spec; return false; }
    std::string where = spec.substr(c + 1), sig = spec.substr(0, c);
    safe = spec;
    if (IcecastSpec::isIcecast(where)) {
        IcecastSpec ic;
        if (source == AudioIo::kMpx) { err = "the composite (MPX) signal cannot go to Icecast; use FM, DAB or Streaming"; return false; }
        if (!IcecastSpec::parse(where, ic, err)) return false;
        label = ic.label() + ", " + ic.detail();
        safe = sig + ":" + ic.spec(true);
    } else if (NetSpec::isNet(where)) {
        NetSpec n;
        if (!NetSpec::parse(where, n, err)) return false;
        label = n.label;
    } else label = "Sound card: " + where;
    return true;
}

// An Icecast output entry taken apart; false for any other kind of entry.
static bool icecastOf(const std::string& spec, std::string& sig, IcecastSpec& ic) {
    size_t c = spec.find(':');
    std::string err;
    if (c == std::string::npos || !IcecastSpec::isIcecast(spec.substr(c + 1))) return false;
    sig = spec.substr(0, c);
    return IcecastSpec::parse(spec.substr(c + 1), ic, err);
}
static std::string secretName(const IcecastSpec& ic) { return ic.user + "@" + ic.host + ":" + std::to_string(ic.port) + ic.mount; }

struct LoopFile {
    std::vector<float> l, r;
    size_t pos = 0;
};

// Everything that is opened from an IoConfig.  Built, used by the audio
// loop, and thrown away as a whole when the configuration changes.
struct Session {
    IoConfig cfg;
    AudioIo io;
    Router router;
    std::list<LoopFile> loops;
    std::unique_ptr<BackupPlayer> backup;
    std::unique_ptr<PtpClock> ptp;                       // before the senders: they use it until they stop
    std::vector<std::unique_ptr<RtpReceiver>> netIns;
    std::vector<std::unique_ptr<WebStreamIn>> webIns;
    std::vector<std::unique_ptr<RtpSender>> netOuts;
    std::vector<std::unique_ptr<IcecastOut>> iceOuts;
    std::vector<std::string> problems;
    std::vector<std::string> inSpecs;                    // the entry behind each router input, in router order
    long long netXruns() const { long long n = 0; for (auto& o : netOuts) n += o->xruns(); return n; }
};

struct App {
    std::mutex sessMu;           // guards sess; take it before mu, never after
    Session* sess = nullptr;     // null while inputs and outputs are being restarted
    std::atomic<bool> reload{false};

    std::mutex mu;
    Params base;                 // what the engineer has set
    std::string nowPlaying;      // overrides the radiotext while non-empty
    std::string dataDir, webDir, backend, ffmpeg;
    bool ffmpegOk = false;
    Secrets secrets;             // where Icecast passwords are kept
    auth::Access access;         // the page's password and who is logged in
    int port = 8740;
    bool fixedBind = false;      // --bind was given: the page does not move the listener
    std::atomic<bool> rebind{false};
    std::string secretProblem;   // set when a password could not be put there
    IoConfig io;                 // what is, or is about to be, open
    Router::Settings routing;
    Engine* engine = nullptr;
    insight::History history;    // one reading a second for the graphs
    insight::EventLog events;    // what happened, and where alerts go
    std::string presetName;      // the preset last loaded or saved; empty when none has been
    std::string presetRef;       // the settings as that preset left them, to tell when they have been changed

    // call with mu held
    void markPreset(const std::string& name) {
        presetName = name;
        presetRef = dumpPreset(base);
        writeFileAtomic(dataDir + "/current-preset.txt", name + "\n" + presetRef);
    }
    void loadPresetMark() {
        std::string text;
        if (!readFile(dataDir + "/current-preset.txt", text)) return;
        size_t nl = text.find('\n');
        if (nl == std::string::npos) return;
        presetName = text.substr(0, nl);
        Params was = base;                                         // through the parser, so a file from an older version compares fairly
        loadText(was, text.substr(nl + 1));
        presetRef = dumpPreset(was);
    }

    void saveRouting() const {
        char b[160];
        std::snprintf(b, sizeof b, "silenceDb=%g\nsilenceSecs=%g\nreturnSecs=%g\n", routing.silenceDb, routing.silenceSecs, routing.returnSecs);
        writeFileAtomic(dataDir + "/routing.txt", b);
    }

    std::string presetDir() const { return dataDir + "/presets"; }
    // Passwords go to the system's password store and the set-up file gets
    // **** in their place.
    void saveIo() {
        IoConfig disk = io;
        secretProblem.clear();
        for (std::string& spec : disk.outputs) {
            std::string sig;
            IcecastSpec ic;
            if (!icecastOf(spec, sig, ic)) continue;
            if (ic.password != "****" && !secrets.put(secretName(ic), ic.password)) {
                // Never lose it: it stays in the file, as it used to be, and the page says so.
                secretProblem = "The password for " + ic.label() + " could not be put in this computer's password store, so it is kept in the settings file (io.txt) unprotected.";
                continue;
            }
            spec = sig + ":" + ic.spec(true);
        }
        writeFileAtomic(dataDir + "/io.txt", disk.dump());
    }
    // After reading the set-up file: passwords come back from the store.  A
    // file from an older version still has them in it; they are moved out.
    void loadIoSecrets() {
        bool old = false;
        for (std::string& spec : io.outputs) {
            std::string sig, pw;
            IcecastSpec ic;
            if (!icecastOf(spec, sig, ic)) continue;
            if (ic.password != "****") { old = true; continue; }
            if (secrets.get(secretName(ic), pw)) { ic.password = pw; spec = sig + ":" + ic.spec(false); }
        }
        if (old) {
            saveIo();
            if (secretProblem.empty()) std::puts("Passwords have been moved out of the settings file into this computer's password store.");
            else std::fprintf(stderr, "PROBLEM: %s\n", secretProblem.c_str());
        }
    }

    // call with sessMu and mu held
    void pushAndSave() {
        Params eff = base;
        if (!nowPlaying.empty()) eff.rdsRt = nowPlaying.substr(0, 64);
        engine->setParams(eff);
        if (sess) for (auto& ice : sess->iceOuts) ice->setSong(nowPlaying.empty() ? base.rdsRt : nowPlaying);
        writeFileAtomic(dataDir + "/state.txt", dumpPreset(base) + dumpStation(base));
    }
    std::vector<std::string> presets() const {
        std::vector<std::string> v;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(std::filesystem::path(presetDir()), ec), end; !ec && it != end; it.increment(ec)) {
            std::string n = it->path().filename().string();
            if (n.size() > 7 && n.compare(n.size() - 7, 7, ".preset") == 0) v.push_back(n.substr(0, n.size() - 7));
        }
        std::sort(v.begin(), v.end());
        return v;
    }
};

// ---------------------------------------------------------------- routes ---

static void serveStatic(const App& app, const std::string& path, HttpResponse& res) {
    std::string rel = path == "/" ? "/index.html" : path;
    if (rel.find("..") != std::string::npos || rel.find('\\') != std::string::npos) { res.status = 403; res.body = "{}"; return; }
    static const std::pair<const char*, const char*> types[] = {
        {".html", "text/html; charset=utf-8"}, {".css", "text/css"}, {".js", "application/javascript"},
        {".png", "image/png"}, {".svg", "image/svg+xml"}, {".woff2", "font/woff2"}, {".ico", "image/x-icon"}, {".txt", "text/plain"}};
    const char* type = nullptr;
    for (auto& t : types) {
        size_t n = std::strlen(t.first);
        if (rel.size() > n && rel.compare(rel.size() - n, n, t.first) == 0) type = t.second;
    }
    if (!type || !readFile(app.webDir + rel, res.body)) { res.status = 404; res.type = "text/plain"; res.body = "not found"; return; }
    res.type = type;
    res.headers.push_back({"Cache-Control", rel == "/index.html" ? "no-cache" : "max-age=3600"});
}

static std::string base64Decode(const std::string& in) {
    std::string o;
    unsigned v = 0;
    int bits = 0;
    for (unsigned char c : in) {
        int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (d < 0) continue;
        v = (v << 6) | unsigned(d);
        bits += 6;
        if (bits >= 8) { bits -= 8; o += char((v >> bits) & 0xFF); }
    }
    return o;
}
// The address other computers reach this one at: the one the system would
// use to go out.  Nothing is sent to find it.
static std::string primaryAddress() {
    std::string out;
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s == kBadSock) return out;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    ::inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
    sockaddr_in me{};
    socklen_t ml = sizeof me;
    if (::connect(s, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 && ::getsockname(s, reinterpret_cast<sockaddr*>(&me), &ml) == 0) {
        char name[INET_ADDRSTRLEN] = "";
        ::inet_ntop(AF_INET, &me.sin_addr, name, sizeof name);
        out = name;
    }
    closeSock(s);
    return out;
}
static const char* kSessionCookie = "airproc_session";
// Behind an https proxy the cookie is marked Secure, so the browser never sends it over plain http.
static void setSessionCookie(const HttpRequest& req, HttpResponse& res, const std::string& token) {
    res.headers.push_back({"Set-Cookie", std::string(kSessionCookie) + "=" + token + "; Path=/; HttpOnly; SameSite=Strict; Max-Age=" + (token.empty() ? "0" : "604800") +
                                         (req.header("x-forwarded-proto") == "https" ? "; Secure" : "")});
}
// The page was asked for by this computer's own name.  A request that came
// through a proxy, or from a web site that points its name at 127.0.0.1,
// carries another name and is not treated as local.
static bool localHostName(const std::string& host) {
    std::string h = host.substr(0, host.rfind(':') == std::string::npos || host.back() == ']' ? std::string::npos : host.rfind(':'));
    return h.empty() || h == "localhost" || h == "[::1]" || h.compare(0, 4, "127.") == 0;
}

// Who may use the page: a browser on this computer always; anything else
// only when logged in.  A request passed on by a proxy on this computer is
// somebody else's, so it counts as from elsewhere.  True = the request has
// been answered here.
// What somebody with the view-only password may ask for.  Nothing here changes
// anything, and nothing here shows a set-up line (those can hold addresses
// with passwords in them).
static bool viewerMay(const std::string& p, bool isPost) {
    if (isPost) return false;
    static const char* ok[] = {"/api/schema", "/api/state", "/api/meters", "/api/audio", "/api/inputs", "/api/history", "/api/spectrum", "/api/events", "/api/access"};
    for (const char* o : ok) if (p == o) return true;
    return false;
}
// Audio files sent from the page are kept in the data folder.
static const size_t kUploadMax = size_t(256) << 20;
static std::string audioExt(const std::string& name) {
    size_t dot = name.rfind('.');
    std::string e = dot == std::string::npos ? std::string() : name.substr(dot + 1);
    for (char& c : e) c = char(std::tolower(static_cast<unsigned char>(c)));
    return e == "wav" || e == "mp3" || e == "flac" ? e : std::string();
}
// A large body is read only for an audio upload from somebody who may change
// things; everybody else stays within the usual limit, so a stranger cannot
// fill the memory before the password is looked at.
static size_t uploadLimit(App& app, const HttpRequest& req) {
    if (req.path != "/api/inputs/upload" || req.method != "POST" || !req.headers.count("x-airproc")) return 0;
    bool local = req.local && !req.headers.count("x-forwarded-for") && !req.headers.count("forwarded") && !req.headers.count("x-real-ip") && localHostName(req.header("host"));
    if (local || app.access.sessionRole(req.cookie(kSessionCookie)) >= auth::Access::kEngineer) return kUploadMax;
    std::string h = req.header("authorization");
    if (h.compare(0, 6, "Basic ") == 0 && app.access.lockedFor(req.peer) == 0) {
        std::string up = base64Decode(h.substr(6));
        size_t colon = up.find(':');
        if (colon != std::string::npos && app.access.basicOk(h, up.substr(colon + 1))) return kUploadMax;
    }
    return 0;
}
static bool handleAccess(App& app, const HttpRequest& req, HttpResponse& res, bool& local) {
    const std::string& p = req.path;
    bool isPost = req.method == "POST", trusted = req.headers.count("x-airproc") > 0;
    local = req.local && !req.headers.count("x-forwarded-for") && !req.headers.count("forwarded") && !req.headers.count("x-real-ip") && localHostName(req.header("host"));
    std::string token = req.cookie(kSessionCookie);
    int role = local ? auth::Access::kEngineer : app.access.sessionRole(token);
    bool authed = role > 0;
    if (!authed) {                                                 // a program giving the password with each request
        std::string h = req.header("authorization");
        if (h.compare(0, 6, "Basic ") == 0 && app.access.lockedFor(req.peer) == 0) {
            std::string up = base64Decode(h.substr(6));
            size_t colon = up.find(':');
            if (colon != std::string::npos && app.access.basicOk(h, up.substr(colon + 1))) { authed = true; role = auth::Access::kEngineer; }
            else app.access.failed(req.peer);
        }
    }
    bool api = p.compare(0, 5, "/api/") == 0;
    if (api) res.headers.push_back({"Cache-Control", "no-store"});

    if (p == "/api/login") {
        if (!isPost || !trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        int wait = app.access.lockedFor(req.peer);
        if (wait > 0) { res.status = 429; res.body = "{\"ok\":false,\"error\":" + jsonStr("Too many wrong passwords. Try again in " + std::to_string(wait) + " seconds.") + "}"; return true; }
        int who = app.access.role(req.body);
        if (!who) {
            app.access.failed(req.peer);
            std::fprintf(stderr, "Login refused for %s\n", req.peer.c_str());
            res.body = std::string("{\"ok\":false,\"error\":") + (app.access.passwordSet() ? "\"Wrong password.\"" : "\"No password has been set yet.\"") + "}";
            return true;
        }
        app.access.succeeded(req.peer);
        setSessionCookie(req, res, app.access.newSession(who));
        std::printf("Login from %s%s\n", req.peer.c_str(), who == auth::Access::kViewer ? " (view only)" : "");
        std::fflush(stdout);
        res.body = "{\"ok\":true}";
        return true;
    }
    if (p == "/api/logout") {
        if (!isPost || !trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        app.access.dropSession(token);
        setSessionCookie(req, res, "");
        res.body = "{\"ok\":true}";
        return true;
    }
    if (p == "/api/access" && !isPost) {
        // The login page asks this before anyone is logged in, so it says little until they are.
        std::string o = std::string("{\"authed\":") + (authed ? "true" : "false") + ",\"passwordSet\":" + (app.access.passwordSet() ? "true" : "false");
        if (authed) {
            std::string ip = primaryAddress();
            o += std::string(",\"role\":") + (role == auth::Access::kViewer ? "\"viewer\"" : "\"engineer\"") + ",\"viewerSet\":" + (app.access.viewerSet() ? "true" : "false");
            o += std::string(",\"local\":") + (local ? "true" : "false") + ",\"network\":" + (app.access.network() ? "true" : "false") +
                 ",\"fixedBind\":" + (app.fixedBind ? "true" : "false") + ",\"minLength\":" + std::to_string(auth::Access::kMinLength) +
                 ",\"address\":" + jsonStr(ip.empty() ? "" : "http://" + ip + ":" + std::to_string(app.port) + "/");
        }
        res.body = o + "}";
        return true;
    }
    if (!authed) {
        if (api) { res.status = 401; res.body = "{\"error\":\"login\"}"; return true; }
        if (p.compare(0, 8, "/assets/") == 0) { serveStatic(app, p, res); return true; }
        serveStatic(app, "/login.html", res);                      // whatever was asked for
        for (auto& h : res.headers) if (h.first == "Cache-Control") h.second = "no-store";
        return true;
    }
    if (role == auth::Access::kViewer && api && p != "/api/logout" && !viewerMay(p, isPost)) {
        res.status = 403;
        res.body = "{\"error\":\"view only\"}";
        return true;
    }
    if (p == "/api/access") {
        // Body: lines of network=0|1, password=<new>, current=<the one in use>,
        // viewer=<a view-only password; empty takes it away>.
        if (!trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        std::map<std::string, std::string> f;
        std::istringstream in(req.body);
        std::string line, err;
        while (std::getline(in, line)) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            size_t eq = line.find('=');
            if (eq != std::string::npos) f[line.substr(0, eq)] = line.substr(eq + 1);
        }
        bool changedPw = false;
        if (f.count("password") && !f["password"].empty()) {
            const std::string& pw = f["password"];
            // At the computer itself no old password is asked for: whoever sits there owns it anyway.
            if (!local && app.access.passwordSet()) {
                if (app.access.lockedFor(req.peer) > 0) err = "Too many wrong passwords. Wait a minute.";
                else if (!app.access.check(f["current"])) { app.access.failed(req.peer); err = "The current password is wrong."; }
            }
            if (err.empty() && (int(pw.size()) < auth::Access::kMinLength || pw.size() > 256)) err = "The password needs at least " + std::to_string(auth::Access::kMinLength) + " characters.";
            if (err.empty() && !app.access.setPassword(pw)) err = "The password could not be saved.";
            if (err.empty()) { changedPw = true; std::puts("The page password was changed. Everyone logged in has to log in again."); }
        }
        if (err.empty() && f.count("viewer")) {
            const std::string& vp = f["viewer"];
            if (!vp.empty() && !app.access.passwordSet()) err = "Set the main password first.";
            else if (!vp.empty() && (int(vp.size()) < auth::Access::kMinLength || vp.size() > 256)) err = "The password needs at least " + std::to_string(auth::Access::kMinLength) + " characters.";
            else if (!vp.empty() && app.access.check(vp)) err = "The view-only password must differ from the main one.";
            else if (!app.access.setViewerPassword(vp)) err = "The password could not be saved.";
            else std::puts(vp.empty() ? "The view-only password was removed." : "The view-only password was set.");
        }
        if (err.empty() && f.count("network")) {
            bool on = f["network"] == "1";
            if (on && !app.access.passwordSet()) err = "Set a password first.";
            else if (on != app.access.network()) {
                app.access.setNetwork(on);
                app.rebind = true;
                std::printf("Access from the network switched %s.\n", on ? "on" : "off");
            }
        }
        std::fflush(stdout);
        if (!err.empty()) { res.body = "{\"ok\":false,\"error\":" + jsonStr(err) + "}"; return true; }
        if (changedPw && !local) setSessionCookie(req, res, app.access.newSession());   // the one who changed it stays in
        res.body = "{\"ok\":true}";
        return true;
    }
    return false;
}

static void handle(App& app, const HttpRequest& req, HttpResponse& res) {
    const std::string& p = req.path;
    bool local = false;
    if (handleAccess(app, req, res, local)) return;
    if (p.compare(0, 5, "/api/") != 0) { serveStatic(app, p, res); return; }

    // Anything that changes settings must carry this header.  A page on
    // another site cannot add it without a cross-origin check we never grant.
    // The session lock is held for the whole request, except the audio
    // long-poll, which only needs the engine.
    std::unique_lock<std::mutex> sessLock(app.sessMu, std::defer_lock);
    if (p != "/api/audio") sessLock.lock();
    Session* S = app.sess;
    bool isPost = req.method == "POST";
    bool trusted = req.headers.count("x-airproc") > 0;

    if (p == "/api/schema") {
        std::string o = "[";
        static const Params fresh;
        for (const ParamDef& d : paramDefs()) {
            if (o.size() > 1) o += ",";
            o += "{\"key\":" + jsonStr(d.key) + ",\"label\":" + jsonStr(d.label) + ",\"group\":" + jsonStr(d.group) +
                 ",\"unit\":" + jsonStr(d.unit) + ",\"min\":" + num(d.min) + ",\"max\":" + num(d.max) + ",\"step\":" + num(d.step) + ",\"def\":" + num(d.get(fresh)) +
                 ",\"bool\":" + (d.isBool ? "true" : "false") + "}";
        }
        res.body = o + "]";
    } else if (p == "/api/state") {
        std::lock_guard<std::mutex> g(app.mu);
        std::string o = "{\"params\":{";
        bool first = true;
        for (const ParamDef& d : paramDefs()) { o += (first ? "" : ",") + jsonStr(d.key) + ":" + num(d.get(app.base)); first = false; }
        char pi[8];
        std::snprintf(pi, sizeof pi, "%04X", app.base.rdsPi);
        o += "},\"rds\":{\"pi\":" + jsonStr(pi) + ",\"pty\":" + std::to_string(app.base.rdsPty) + ",\"ps\":" + jsonStr(app.base.rdsPs) +
             ",\"rt\":" + jsonStr(app.base.rdsRt) + ",\"nowPlaying\":" + jsonStr(app.nowPlaying) + "},\"input\":" + jsonStr(S ? S->router.status().onAir : std::string()) +
             ",\"preset\":{\"name\":" + jsonStr(app.presetName) + ",\"modified\":" + (!app.presetName.empty() && app.presetRef != dumpPreset(app.base) ? "true" : "false") + "},\"presets\":[";
        first = true;
        for (const std::string& n : app.presets()) { o += (first ? "" : ",") + jsonStr(n); first = false; }
        res.body = o + "]}";
    } else if (p == "/api/meters") {
        double cpu = 0;
        BlockMeters m = app.engine->meters(cpu);
        std::string o = "{\"in\":[" + num(toDb(m.inPeak[0])) + "," + num(toDb(m.inPeak[1])) + "],\"agc\":" + num(m.agcGainDb) +
                        ",\"chainIn\":[" + num(toDb(m.chainInPeak[0])) + "," + num(toDb(m.chainInPeak[1])) + "," + num(toDb(m.chainInPeak[2])) + "],\"chainAgc\":[" + num(m.chainAgcDb[0]) + "," + num(m.chainAgcDb[1]) + "," + num(m.chainAgcDb[2]) + "],\"chains\":{";
        static const char* cn[kChains] = {"fm", "dab", "stream"};
        for (int k = 0; k < kChains; ++k) {                     // gain reduction per band for each output's own multiband
            o += std::string(k ? "," : "") + "\"" + cn[k] + "\":{\"comp\":[";
            for (int b = 0; b < kBands; ++b) o += (b ? "," : "") + num(m.compGr[k][b]);
            o += "],\"limit\":[";
            for (int b = 0; b < kBands; ++b) o += (b ? "," : "") + num(m.limitGr[k][b]);
            o += "],\"mb\":[";
            for (int b = 0; b < kBands; ++b) o += (b ? "," : "") + num(m.mbGainDb[k][b]);
            o += "],\"loudM\":" + num(m.loudM[k]) + ",\"loudS\":" + num(m.loudS[k]) + ",\"tp\":" + num(toDb(m.truePeak[k])) + ",\"trim\":" + num(m.trimDb[k]) +
                 ",\"speech\":" + (m.speech[k] ? "true" : "false") + ",\"speechProb\":" + num(m.speechProb[k]) + "}";
        }
        o += "},\"clip\":" + num(100 * m.clipFraction) + ",\"cclip\":" + num(100 * m.compositeClipFraction) +
             ",\"stream\":" + num(toDb(m.streamPeak)) + ",\"dab\":" + num(toDb(m.dabPeak)) + ",\"mon\":" + num(toDb(m.monPeak)) + ",\"mpx\":" + num(100 * m.mpxPeak) + ",\"mpxPower\":" + num(m.mpxPowerDbr) + ",\"mpxPowerRed\":" + num(m.mpxPowerRedDb) + ",\"cpu\":" + num(cpu) +
             ",\"xruns\":" + std::to_string(S ? S->io.xruns() + S->netXruns() : 0) + ",\"io\":" + jsonStr(S ? S->io.stats() : "") + "}";
        res.body = o;
    } else if (p == "/api/audio") {
        std::string s = req.param("src");
        int src = s == "in" ? Engine::kInput : s == "stream" ? Engine::kStream : s == "dab" ? Engine::kDab : Engine::kFm;
        long long from = std::atoll(req.param("from").c_str());
        if (req.param("from").empty()) from = -1;
        std::vector<int16_t> pcm;
        long long next = from;
        for (int tries = 0; tries < 30; ++tries) {             // wait up to ~0.3 s for a block
            next = app.engine->readMonitor(src, from, 8, pcm);
            if (!pcm.empty()) break;
            from = next;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        res.type = "application/octet-stream";
        res.body.assign(reinterpret_cast<const char*>(pcm.data()), pcm.size() * 2);
        res.headers.push_back({"X-Next", std::to_string(next)});
    } else if (p == "/api/inputs") {
        if (!S) { res.body = "{\"busy\":true}"; return; }
        Router::Status st = S->router.status();
        std::string o = "{\"onAir\":" + jsonStr(st.onAir) + ",\"inputs\":[";
        for (size_t i = 0; i < st.rows.size(); ++i) {
            const Router::Row& r = st.rows[i];
            o += std::string(i ? "," : "") + "{\"name\":" + jsonStr(r.name) + ",\"kind\":" + jsonStr(r.kind) + ",\"level\":" + num(r.levelDb) +
                 ",\"silentFor\":" + num(r.silentFor) + ",\"failed\":" + (r.failed ? "true" : "false") + ",\"onAir\":" + (r.onAir ? "true" : "false") + "}";
        }
        o += "],\"backup\":{\"files\":" + std::to_string(st.backupFiles) + ",\"track\":" + jsonStr(st.backupTrack) + "},\"outputs\":[";
        {
            std::vector<AudioIo::OutInfo> outs = S->io.outputs();
            for (size_t i = 0; i < outs.size(); ++i)
                o += std::string(i ? "," : "") + "{\"device\":" + jsonStr(outs[i].device) + ",\"source\":" + jsonStr(outs[i].source) + ",\"peak\":" + num(toDb(float(outs[i].peak))) +
                     ",\"xruns\":" + std::to_string(outs[i].xruns) + ",\"rate\":" + std::to_string(outs[i].nativeRate) + ",\"open\":" + (outs[i].open ? "true" : "false") + "}";
        }
        for (auto& n : S->netOuts) {
            RtpSender::Info i = n->info();
            o += std::string(o.back() == '[' ? "" : ",") + "{\"device\":" + jsonStr(i.device) + ",\"source\":" + jsonStr(i.source) + ",\"peak\":" + num(toDb(float(i.peak))) +
                 ",\"xruns\":" + std::to_string(i.xruns) + ",\"rate\":" + std::to_string(i.rate) + ",\"net\":true,\"ptp\":" + (i.ptp ? "true" : "false") + ",\"ppm\":" + num(i.ppm) + "}";
        }
        for (auto& ice : S->iceOuts) {
            IcecastOut::Info i = ice->info();
            o += std::string(o.back() == '[' ? "" : ",") + "{\"device\":" + jsonStr(i.device) + ",\"source\":" + jsonStr(i.source) + ",\"peak\":" + num(toDb(float(i.peak))) +
                 ",\"xruns\":" + std::to_string(i.restarts) + ",\"rate\":0,\"ice\":true,\"sending\":" + (i.sending ? "true" : "false") + ",\"state\":" + jsonStr(i.state) +
                 ",\"detail\":" + jsonStr(i.detail) + ",\"dropped\":" + std::to_string(i.dropped) + "}";
        }
        o += "],\"ptp\":[";
        if (S->ptp) {
            PtpClock::Status t = S->ptp->status();
            o += std::string("{\"locked\":") + (t.locked ? "true" : "false") + ",\"held\":" + (t.valid && !t.locked ? "true" : "false") + ",\"grandmaster\":" + jsonStr(t.grandmaster) +
                 ",\"domain\":" + std::to_string(t.domain) + ",\"ppm\":" + num(t.ratePpm) + ",\"jitterUs\":" + num(t.jitterUs) + ",\"delayUs\":" + num(t.delayUs) + "}";
        }
        o += "],\"net\":[";
        for (auto& w : S->webIns) {
            WebStreamIn::Info n = w->info();
            o += std::string(o.back() == '[' ? "" : ",") + "{\"name\":" + jsonStr(n.name) + ",\"format\":" + jsonStr(n.state) + ",\"packets\":0,\"lost\":0,\"slips\":0,\"web\":true,\"restarts\":" +
                 std::to_string(n.restarts) + ",\"receiving\":" + (n.receiving ? "true" : "false") + "}";
        }
        for (size_t i = 0; i < S->netIns.size(); ++i) {
            RtpReceiver::Info n = S->netIns[i]->info();
            o += std::string(o.back() == '[' ? "" : ",") + "{\"name\":" + jsonStr(n.name) + ",\"format\":" + jsonStr(n.format) + ",\"packets\":" + std::to_string(n.packets) +
                 ",\"lost\":" + std::to_string(n.lost) + ",\"slips\":" + std::to_string(n.slips) + ",\"receiving\":" + (n.receiving ? "true" : "false") + "}";
        }
        o += "],\"settings\":{\"silenceDb\":" + num(st.settings.silenceDb) + ",\"silenceSecs\":" + num(st.settings.silenceSecs) +
             ",\"returnSecs\":" + num(st.settings.returnSecs) + ",\"force\":" + std::to_string(st.settings.force) + "},\"routes\":[";
        {
            double cpu = 0;
            BlockMeters bm = app.engine->meters(cpu);
            static const char* ids[3] = {"fm", "dab", "stream"};
            for (int k = 0; k < 3; ++k)
                o += std::string(k ? "," : "") + "{\"chain\":\"" + ids[k] + "\",\"set\":" + std::to_string(st.settings.chainSrc[k]) + ",\"now\":" + std::to_string(st.chainNow[k]) +
                     ",\"level\":" + num(toDb(bm.chainInPeak[k])) + ",\"agc\":" + num(bm.chainAgcDb[k]) + "}";
        }
        o += "],\"events\":[";
        for (size_t i = 0; i < st.events.size(); ++i) o += (i ? "," : "") + jsonStr(st.events[i]);
        res.body = o + "],\"uptime\":" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - kStarted).count()) + "}";
    } else if (p == "/api/history") {
        std::string c = req.param("chain");
        res.body = app.history.json(c == "dab" ? 1 : c == "stream" ? 2 : 0, std::atoll(req.param("since").c_str()));
    } else if (p == "/api/spectrum") {
        // src=mpx: the FM multiplex up to 80 kHz.  Otherwise the input beside one output (fm, dab, stream).
        std::string s = req.param("src");
        if (s == "mpx") res.body = insight::mpxSpectrumJson(app.engine->recentMpx());
        else {
            int src = s == "stream" ? Engine::kStream : s == "dab" ? Engine::kDab : Engine::kFm;
            res.body = "{\"in\":" + insight::audioSpectrumJson(app.engine->recent(Engine::kInput, 2)) + ",\"out\":" + insight::audioSpectrumJson(app.engine->recent(src, 2)) + "}";
        }
    } else if (p == "/api/events") {
        res.body = "{\"now\":" + std::to_string(static_cast<long long>(std::time(nullptr))) + ",\"events\":" + app.events.json() + "}";
    } else if (p == "/api/alerts" && !isPost) {
        insight::AlertConfig c = app.events.config();
        res.body = "{\"url\":" + jsonStr(c.url) + ",\"level\":" + std::to_string(c.minLevel) + "}";
    } else if (p == "/api/nowplaying") {
        // For playout systems: /api/nowplaying?artist=..&title=..  or  ?text=..
        // Empty values put the station's own radiotext back.
        std::string text = req.field("text"), artist = req.field("artist"), title = req.field("title");
        if (text.empty()) text = artist.empty() ? title : (title.empty() ? artist : artist + " - " + title);
        std::lock_guard<std::mutex> g(app.mu);
        app.nowPlaying = text.substr(0, 64);
        app.pushAndSave();
        res.body = "{\"ok\":true,\"radiotext\":" + jsonStr(app.nowPlaying.empty() ? app.base.rdsRt : app.nowPlaying) + "}";
    } else if (p == "/api/io" && !isPost) {
        // What is set up, with labels for the page and with passwords hidden.
        std::lock_guard<std::mutex> g(app.mu);
        std::string o = "{\"inputs\":[", label, safe, err;
        for (size_t i = 0; i < app.io.inputs.size(); ++i) {
            if (!checkInput(app.io.inputs[i], label, err)) label = app.io.inputs[i];
            o += std::string(i ? "," : "") + "{\"spec\":" + jsonStr(app.io.inputs[i]) + ",\"label\":" + jsonStr(label) + "}";
        }
        o += "],\"outputs\":[";
        for (size_t i = 0; i < app.io.outputs.size(); ++i) {
            safe = app.io.outputs[i];
            if (!checkOutput(app.io.outputs[i], label, safe, err)) label = "(not understood)";
            o += std::string(i ? "," : "") + "{\"spec\":" + jsonStr(safe) + ",\"label\":" + jsonStr(label) + "}";
        }
        o += "],\"route\":{\"fm\":" + jsonStr(app.io.route[0]) + ",\"dab\":" + jsonStr(app.io.route[1]) + ",\"stream\":" + jsonStr(app.io.route[2]) + "}";
        o += ",\"backup\":" + jsonStr(app.io.backupDir) + ",\"netInterface\":" + jsonStr(app.io.netIface) + ",\"netTtl\":" + std::to_string(app.io.netTtl) +
             ",\"ptp\":" + (app.io.ptp ? "true" : "false") + ",\"ptpDomain\":" + std::to_string(app.io.ptpDomain) + ",\"ffmpeg\":" + (app.ffmpegOk ? "true" : "false") +
             ",\"busy\":" + (S ? "false" : "true") + ",\"devices\":{\"in\":[";
        if (S) for (size_t i = 0; i < S->io.inputNames().size(); ++i) o += (i ? "," : "") + jsonStr(S->io.inputNames()[i]);
        o += "],\"out\":[";
        if (S) for (size_t i = 0; i < S->io.outputNames().size(); ++i) o += (i ? "," : "") + jsonStr(S->io.outputNames()[i]);
        o += "]},\"problems\":[";
        bool any = false;
        if (S) for (size_t i = 0; i < S->problems.size(); ++i) { o += (any ? "," : "") + jsonStr(S->problems[i]); any = true; }
        if (!app.secretProblem.empty()) o += (any ? "," : "") + jsonStr(app.secretProblem);
        res.body = o + "]}";
    } else if (p == "/api/sdp") {
        // Session description of network output n, for receivers that want one pasted in.
        size_t n = size_t(std::atoi(req.param("n").c_str()));
        if (!S || n >= S->netOuts.size()) { res.status = 404; res.body = "{\"error\":\"no such output\"}"; return; }
        res.type = "application/sdp";
        res.body = S->netOuts[n]->sdp();
    } else if (p == "/api/preset/export") {
        // Download a saved preset, or the settings in use when no name is given.
        std::string name = cleanName(req.param("name")), text;
        std::lock_guard<std::mutex> g(app.mu);
        if (name.empty()) { name = "current"; text = dumpPreset(app.base); }
        else if (!readFile(app.presetDir() + "/" + name + ".preset", text)) { res.status = 404; res.body = "{\"error\":\"no such preset\"}"; return; }
        std::string file;
        for (char ch : name) file += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_') ? ch : '_';
        res.type = "text/plain; charset=utf-8";
        res.headers.push_back({"Content-Disposition", "attachment; filename=\"" + file + ".preset\""});
        res.body = "# AirProc preset: " + name + "\n" + text;
    } else if (!isPost || !trusted) {
        res.status = 403;
        res.body = "{\"error\":\"not allowed\"}";
    } else if (p == "/api/io") {
        // Body: the whole set-up as input= / output= / backup= ... lines.  It is
        // checked, saved, and the inputs and outputs are restarted with it.
        std::lock_guard<std::mutex> g(app.mu);
        IoConfig next;
        next.load(req.body);
        std::string label, safe, err;
        if (next.inputs.size() > 16 || next.outputs.size() > 16) err = "16 inputs and 16 outputs at most";
        for (size_t i = 0; err.empty() && i < next.inputs.size(); ++i) checkInput(next.inputs[i], label, err);
        for (size_t i = 0; err.empty() && i < next.outputs.size(); ++i) {
            std::string& spec = next.outputs[i];
            if (!checkOutput(spec, label, safe, err)) break;
            size_t c = spec.find(':');
            IcecastSpec ic;
            std::string e2;
            if (IcecastSpec::isIcecast(spec.substr(c + 1)) && IcecastSpec::parse(spec.substr(c + 1), ic, e2) && ic.password == "****") {
                bool found = false;                             // the page never sees passwords: keep the one already stored
                for (const std::string& old : app.io.outputs) {
                    size_t oc = old.find(':');
                    IcecastSpec was;
                    if (oc != std::string::npos && IcecastSpec::isIcecast(old.substr(oc + 1)) && IcecastSpec::parse(old.substr(oc + 1), was, e2) && was.sameMount(ic) && was.password != "****") {
                        ic.password = was.password;
                        found = true;
                        break;
                    }
                }
                if (!found) { err = "enter the password for " + ic.label(); break; }
                spec = spec.substr(0, c) + ":" + ic.spec(false);
            }
        }
        in_addr ifa;
        if (err.empty() && !next.netIface.empty() && ::inet_pton(AF_INET, next.netIface.c_str(), &ifa) != 1) err = "the network interface must be an address like 10.0.0.20, or empty";
        if (err.empty() && !next.backupDir.empty()) {
            std::error_code ec;
            if (!std::filesystem::is_directory(std::filesystem::path(next.backupDir), ec)) err = "no such folder: " + next.backupDir;
        }
        if (!err.empty()) { res.body = "{\"ok\":false,\"error\":" + jsonStr(err) + "}"; return; }
        for (std::string& rt : next.route)                         // a route to an input that is no longer there goes back to automatic
            if (std::find(next.inputs.begin(), next.inputs.end(), rt) == next.inputs.end()) rt.clear();
        for (const std::string& old : app.io.outputs) {              // an output that has gone takes its stored password with it
            std::string sig;
            IcecastSpec was, now;
            if (!icecastOf(old, sig, was)) continue;
            bool kept = false;
            for (const std::string& n : next.outputs) if (icecastOf(n, sig, now) && secretName(now) == secretName(was)) kept = true;
            if (!kept) app.secrets.erase(secretName(was));
        }
        app.io = next;
        app.saveIo();
        app.reload = true;
        res.body = "{\"ok\":true}";
    } else if (p == "/api/alerts") {
        // Body: lines of url=<where alerts are sent; empty for nowhere> and level=1|2.
        insight::AlertConfig c = app.events.config();
        std::istringstream in(req.body);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.compare(0, 4, "url=") == 0) c.url = line.substr(4);
            else if (line.compare(0, 6, "level=") == 0) c.minLevel = std::atoi(line.substr(6).c_str()) >= 2 ? 2 : 1;
        }
        std::string err;
        if (c.url.size() > 1000) err = "That address is too long.";
        else if (!c.url.empty() && c.url.compare(0, 7, "http://") != 0 && c.url.compare(0, 8, "https://") != 0) err = "The address must start with http:// or https://";
        else if (!app.events.setConfig(c)) err = "The setting could not be saved.";
        res.body = err.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":" + jsonStr(err) + "}";
    } else if (p == "/api/alerts/test") {
        insight::AlertConfig c = app.events.config();
        if (c.url.empty()) { res.body = "{\"ok\":false,\"error\":\"Save an address first.\"}"; return; }
        std::string station;
        { std::lock_guard<std::mutex> g(app.mu); station = app.base.rdsPs; }
        app.events.add(0, "Test alert sent from the page", station, 2);
        res.body = "{\"ok\":true}";
    } else if (p == "/api/route") {
        // ?chain=fm|dab|stream&input=<n>   n = place in the inputs list, -1 = the on-air programme.  Takes effect at once.
        std::lock_guard<std::mutex> g(app.mu);
        std::string c = req.param("chain");
        int k = c == "fm" ? 0 : c == "dab" ? 1 : c == "stream" ? 2 : -1, idx = std::atoi(req.param("input").c_str());
        if (!S || k < 0 || idx < -1 || idx >= int(S->inSpecs.size())) { res.body = "{\"ok\":false}"; return; }
        Router::Settings live = S->router.settings();
        live.chainSrc[k] = idx;
        S->router.set(live);
        app.io.route[k] = idx < 0 ? std::string() : S->inSpecs[size_t(idx)];
        app.saveIo();
        res.body = "{\"ok\":true}";
    } else if (p == "/api/inputs/upload") {
        // Body is a WAV, MP3 or FLAC file.  It is kept in the data folder under
        // its own name and the answer gives the path to use as a looped input.
        std::string given = fileName(req.param("name")), ext = audioExt(given);
        std::string stem = cleanName(given.substr(0, given.rfind('.')));
        std::string err;
        if (!isPost) err = "not allowed";
        else if (ext.empty()) err = "Only WAV, MP3 and FLAC files can be used.";
        else if (stem.empty()) err = "That file name has no letters or numbers in it.";
        else if (req.body.empty()) err = "The file is empty.";
        std::string dir = app.dataDir + "/audio", path = dir + "/" + stem + "." + ext;
        if (err.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(dir), ec);
            std::string trial = path + ".new." + ext;              // checked before it replaces a file that may be on air
            { std::ofstream f(trial, std::ios::binary | std::ios::trunc); f.write(req.body.data(), std::streamsize(req.body.size())); if (!f) err = "Could not save the file on the processor."; }
            if (err.empty()) {
                std::vector<float> l, r; std::string why;
                if (!decodeFile(trial, l, r, why, 48000)) err = "That file could not be read as audio.";
                else { std::filesystem::rename(std::filesystem::path(trial), std::filesystem::path(path), ec); if (ec) err = "Could not save the file on the processor."; }
            }
            if (!err.empty()) std::filesystem::remove(std::filesystem::path(trial), ec);
        }
        if (err.empty()) app.events.add(0, "Audio file uploaded: " + stem + "." + ext);
        res.body = err.empty() ? "{\"ok\":true,\"path\":" + jsonStr(path) + ",\"name\":" + jsonStr(stem + "." + ext) + "}" : "{\"ok\":false,\"error\":" + jsonStr(err) + "}";
    } else if (p == "/api/inputs/set") {
        // silenceDb, silenceSecs, returnSecs; force = input number to hold on air, -1 = automatic
        std::lock_guard<std::mutex> g(app.mu);
        Router::Settings s = app.routing;
        if (S) { Router::Settings live = S->router.settings(); s.force = live.force; for (int k = 0; k < 3; ++k) s.chainSrc[k] = live.chainSrc[k]; }
        auto clampd = [](double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); };
        if (!req.param("silenceDb").empty()) s.silenceDb = clampd(std::atof(req.param("silenceDb").c_str()), -80, -20);
        if (!req.param("silenceSecs").empty()) s.silenceSecs = clampd(std::atof(req.param("silenceSecs").c_str()), 2, 120);
        if (!req.param("returnSecs").empty()) s.returnSecs = clampd(std::atof(req.param("returnSecs").c_str()), 1, 120);
        if (!req.param("force").empty()) s.force = std::atoi(req.param("force").c_str());
        if (S) S->router.set(s);
        app.routing = s;
        app.routing.force = -1;                                // a hold does not outlive a restart
        app.saveRouting();
        res.body = "{\"ok\":true}";
    } else if (p == "/api/set") {
        std::lock_guard<std::mutex> g(app.mu);
        int n = loadText(app.base, req.body);
        app.pushAndSave();
        res.body = "{\"ok\":true,\"applied\":" + std::to_string(n) + "}";
    } else if (p == "/api/preset/save") {
        std::string name = cleanName(req.param("name"));
        std::lock_guard<std::mutex> g(app.mu);
        bool ok = !name.empty() && name != "Factory default" && writeFileAtomic(app.presetDir() + "/" + name + ".preset", dumpPreset(app.base));
        if (ok) app.markPreset(name);
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"name\":" + jsonStr(name) + "}";
    } else if (p == "/api/preset/load") {
        std::string name = cleanName(req.param("name")), text;
        std::lock_guard<std::mutex> g(app.mu);
        bool ok = true;
        if (name == "Factory default") {
            Params fresh;                                          // keep the station identity
            fresh.rdsPi = app.base.rdsPi; fresh.rdsPty = app.base.rdsPty; fresh.rdsPs = app.base.rdsPs; fresh.rdsRt = app.base.rdsRt;
            app.base = fresh;
        } else if (!name.empty() && readFile(app.presetDir() + "/" + name + ".preset", text)) {
            loadText(app.base, text);
        } else ok = false;
        if (ok) { app.pushAndSave(); app.markPreset(name); app.events.add(0, "Preset loaded: " + name); }
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
    } else if (p == "/api/preset/import") {
        // Body is one of our own preset files.  It is saved under the given
        // name and, with apply=1, put on air.  Station identity lines are ignored.
        std::string name = cleanName(req.param("name"));
        bool apply = req.param("apply") == "1";
        std::string kept;
        int n = 0;
        size_t pos = 0;
        while (pos < req.body.size()) {
            size_t e = req.body.find('\n', pos);
            if (e == std::string::npos) e = req.body.size();
            std::string line = req.body.substr(pos, e - pos);
            pos = e + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string key = line.substr(0, eq);
            for (const ParamDef& d : paramDefs()) if (d.key == key) { kept += line + "\n"; ++n; break; }
        }
        std::lock_guard<std::mutex> g(app.mu);
        Params whole;                         // a partial file is completed from the defaults
        bool ok = n > 0 && !name.empty() && name != "Factory default";
        if (ok) {
            loadText(whole, kept);
            ok = writeFileAtomic(app.presetDir() + "/" + name + ".preset", dumpPreset(whole));
        }
        if (ok && apply) { loadText(app.base, dumpPreset(whole)); app.pushAndSave(); app.markPreset(name); app.events.add(0, "Preset loaded: " + name); }
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"name\":" + jsonStr(name) + ",\"settings\":" + std::to_string(n) + "}";
    } else if (p == "/api/import/sts") {
        // Body is the .sts text.  Without apply=1 this only reports what would change.
        bool apply = req.param("apply") == "1", station = req.param("station") == "1";
        std::lock_guard<std::mutex> g(app.mu);
        Params trial = app.base;
        StsReport rep = importSts(req.body, trial, station);
        if (rep.ok && apply) { app.base = trial; app.pushAndSave(); }
        std::string o = std::string("{\"ok\":") + (rep.ok ? "true" : "false") + ",\"applied_now\":" + (rep.ok && apply ? "true" : "false") +
                        ",\"error\":" + jsonStr(rep.error) + ",\"version\":" + jsonStr(rep.version) + ",\"changes\":[";
        for (size_t i = 0; i < rep.applied.size(); ++i) {
            const StsReport::Item& it = rep.applied[i];
            o += std::string(i ? "," : "") + "{\"key\":" + jsonStr(it.key) + ",\"label\":" + jsonStr(it.label) + ",\"value\":" + jsonStr(it.value) +
                 ",\"from\":" + jsonStr(it.from) + ",\"note\":" + jsonStr(it.note) + "}";
        }
        o += "],\"notes\":[";
        for (size_t i = 0; i < rep.notes.size(); ++i) o += (i ? "," : "") + jsonStr(rep.notes[i]);
        o += "],\"unsupported\":[";
        for (size_t i = 0; i < rep.unsupported.size(); ++i) o += (i ? "," : "") + jsonStr(rep.unsupported[i]);
        res.body = o + "]}";
    } else {
        res.status = 404;
        res.body = "{\"error\":\"unknown\"}";
    }
}

// ------------------------------------------------------------------ main ---

// When the program was started by a double-click its window closes the moment
// it exits, taking any message with it.  In that case wait for Enter first.
static bool g_holdWindow = false;
static void holdWindowAtExit() {
    if (!g_holdWindow) return;
    std::fflush(stdout);
    std::fprintf(stderr, "\nPress Enter to close this window.\n");
    std::string line;
    std::getline(std::cin, line);
}
static void openBrowser(const std::string& url) {
#if defined(_WIN32)
    std::system(("start \"\" \"" + url + "\"").c_str());
#elif defined(__APPLE__)
    std::system(("open \"" + url + "\"").c_str());
#else
    (void)url;
#endif
}

// Opens everything in the configuration.  Nothing here is fatal: what cannot
// be opened is listed in problems and the rest runs.
static std::unique_ptr<Session> buildSession(const IoConfig& cfg, App& app) {
    std::unique_ptr<Session> s(new Session);
    s->cfg = cfg;
    std::string err, label, safe;
    AudioIo::Config ioCfg;
    ioCfg.backend = app.backend;

    struct Planned { int kind; std::string name; LoopFile* loop; size_t idx; std::string spec; };       // kind: 0 file, 1 device, 2 network, 3 web
    std::vector<Planned> plan;
    for (const std::string& spec : cfg.inputs) {
        if (!checkInput(spec, label, err)) { s->problems.push_back(err); continue; }
        if (spec.compare(0, 7, "device:") == 0) {
            plan.push_back({1, "", nullptr, ioCfg.inDevices.size(), spec});
            ioCfg.inDevices.push_back(spec.substr(7));
        } else if (NetSpec::isNet(spec)) {
            NetSpec ns;
            NetSpec::parse(spec, ns, err);
            std::unique_ptr<RtpReceiver> rx(new RtpReceiver(ns, cfg.netIface));
            if (!rx->start(err)) { s->problems.push_back(err); continue; }
            plan.push_back({2, "", nullptr, s->netIns.size(), spec});
            s->netIns.push_back(std::move(rx));
        } else if (WebStreamIn::isWeb(spec)) {
            if (!app.ffmpegOk) s->problems.push_back(label + " needs ffmpeg, which was not found");
            plan.push_back({3, "", nullptr, s->webIns.size(), spec});
            s->webIns.emplace_back(new WebStreamIn(spec, app.ffmpeg));
        } else {
            std::string path = spec.compare(0, 5, "file:") == 0 ? spec.substr(5) : spec;
            s->loops.emplace_back();
            if (!decodeFile(path, s->loops.back().l, s->loops.back().r, err, size_t(48000) * 60 * 20)) { s->problems.push_back(err); s->loops.pop_back(); continue; }
            if (!err.empty()) s->problems.push_back(err + " (20 minutes at most; use the backup folder for long audio)");
            plan.push_back({0, label, &s->loops.back(), 0, spec});
        }
    }

    if (cfg.ptp) {
        s->ptp.reset(new PtpClock(cfg.netIface, cfg.ptpDomain));
        if (!s->ptp->start(err)) { s->problems.push_back(err); s->ptp.reset(); }
        else std::printf("PTP: listening for a grandmaster in domain %d\n", cfg.ptpDomain);
    }
    for (const std::string& spec : cfg.outputs) {
        if (!checkOutput(spec, label, safe, err)) { s->problems.push_back(err); continue; }
        size_t c = spec.find(':');
        int source = 0;
        AudioIo::parseSource(spec.substr(0, c), source);
        std::string where = spec.substr(c + 1);
        if (IcecastSpec::isIcecast(where)) {
            IcecastSpec ic;
            IcecastSpec::parse(where, ic, err);
            if (ic.password == "****") { s->problems.push_back("The password for " + ic.label() + " is not in this computer's password store. Enter it again under Change set-up."); continue; }
            if (!app.ffmpegOk) s->problems.push_back(ic.label() + " needs ffmpeg, which was not found");
            s->iceOuts.emplace_back(new IcecastOut(ic, source, AudioIo::sourceName(source), app.ffmpeg));
        } else if (NetSpec::isNet(where)) {
            NetSpec ns;
            NetSpec::parse(where, ns, err);
            bool mpx = source == AudioIo::kMpx;
            std::unique_ptr<RtpSender> tx(new RtpSender(ns, cfg.netIface, source, AudioIo::sourceName(source), mpx ? 192000 : 48000, mpx ? 1 : 2, cfg.netTtl, s->ptp.get()));
            if (!tx->start(err)) { s->problems.push_back(err); continue; }
            s->netOuts.push_back(std::move(tx));
        } else {
            AudioIo::OutSpec o;
            o.device = where;
            o.source = source;
            ioCfg.outs.push_back(o);
        }
        std::printf("%s output -> %s\n", AudioIo::sourceName(source), label.c_str());
    }

    s->io.start(ioCfg);
    for (const std::string& pr : s->io.problems()) s->problems.push_back(pr);

    for (const Planned& pl : plan) {
        Session* S = s.get();
        s->inSpecs.push_back(pl.spec);
        size_t idx = pl.idx;
        if (pl.kind == 3) {
            WebStreamIn* w = S->webIns[idx].get();
            w->start();
            s->router.add(w->label(), "net", [w](float* l, float* r, size_t n) { return w->pull(l, r, n); });
        } else if (pl.kind == 2) {
            RtpReceiver* rx = S->netIns[idx].get();
            s->router.add(rx->spec().label, "net", [rx](float* l, float* r, size_t n) { return rx->pull(l, r, n); });
        } else if (pl.kind == 1) {
            s->router.add(S->io.captureName(idx), "device", [S, idx](float* l, float* r, size_t n) { return S->io.readCapture(idx, l, r, n); });
        } else {
            LoopFile* f = pl.loop;
            s->router.add(pl.name, "file", [f](float* l, float* r, size_t n) {
                for (size_t i = 0; i < n; ++i) {
                    l[i] = f->l[f->pos]; r[i] = f->r[f->pos];
                    if (++f->pos >= f->l.size()) f->pos = 0;
                }
                return true;
            });
        }
    }
    if (!cfg.backupDir.empty()) {
        if (BackupPlayer::list(cfg.backupDir).empty()) s->problems.push_back("no MP3, WAV or FLAC files in " + cfg.backupDir + " yet");
        s->backup.reset(new BackupPlayer(cfg.backupDir));
        s->router.setBackup(s->backup.get());
    }
    for (const std::string& pr : s->problems) std::fprintf(stderr, "PROBLEM: %s\n", pr.c_str());
    std::fflush(stdout);
    return s;
}

int main(int argc, char** argv) {
    std::string bind = "127.0.0.1", nowFile;
    int port = 8740;
    bool listOnly = false, cliIo = false;
    double optSilenceDb = 1, optSilenceSecs = -1, optReturnSecs = -1;
    IoConfig cli;
    App app;
    app.webDir = AIRPROC_WEB_DIR;
    std::filesystem::path exeDir;
    {   // a "web" folder beside the program wins, so a copied folder runs anywhere
        std::error_code ec;
        std::string self = argv[0];                                // argv[0] is only a name when started through the PATH
#if defined(_WIN32)
        char buf[MAX_PATH];
        DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) self.assign(buf, n);
#elif defined(__APPLE__)
        char buf[4096];
        uint32_t n = sizeof buf;
        if (_NSGetExecutablePath(buf, &n) == 0) self = buf;
#else
        std::filesystem::path link = std::filesystem::read_symlink("/proc/self/exe", ec);
        if (!ec) self = link.string();
        ec.clear();
#endif
        exeDir = std::filesystem::weakly_canonical(std::filesystem::absolute(std::filesystem::path(self), ec), ec).parent_path();
        if (!ec && std::filesystem::exists(exeDir / "web" / "index.html", ec)) app.webDir = (exeDir / "web").string();
    }
#ifdef _WIN32
    const char* home = std::getenv("APPDATA");
    app.dataDir = std::string(home ? home : ".") + "/AirProc";
#else
    const char* home = std::getenv("HOME");
    app.dataDir = std::string(home ? home : ".") + "/.airproc";
#endif
    std::string defaultDataDir = app.dataDir;
    std::string legacyOut, legacySource = "fm";
    bool openPage = argc == 1;                                     // a bare double-click: show the page
    std::atexit(holdWindowAtExit);
#ifdef _WIN32
    {   // alone in our console = started by a double-click, not from a command prompt
        DWORD ids[2];
        if (GetConsoleProcessList(ids, 2) <= 1) g_holdWindow = true;
    }
#endif
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); } return argv[++i]; };
        if (a == "--input") { cli.inputs.push_back(val()); cliIo = true; }
        else if (a == "--in-device") { cli.inputs.push_back("device:" + val()); cliIo = true; }
        else if (a == "--backup-dir") { cli.backupDir = val(); cliIo = true; }
        else if (a == "--output") { cli.outputs.push_back(val()); cliIo = true; }
        else if (a == "--out-device") { legacyOut = val(); cliIo = true; }
        else if (a == "--out-source") legacySource = val();
        else if (a == "--mpx-device") { cli.outputs.push_back("mpx:" + val()); cliIo = true; }
        else if (a == "--silence-db") optSilenceDb = std::atof(val().c_str());
        else if (a == "--silence-secs") optSilenceSecs = std::atof(val().c_str());
        else if (a == "--return-secs") optReturnSecs = std::atof(val().c_str());
        else if (a == "--net-interface") { cli.netIface = val(); cliIo = true; }
        else if (a == "--net-ttl") { cli.netTtl = std::max(1, std::min(255, std::atoi(val().c_str()))); cliIo = true; }
        else if (a == "--ptp") { cli.ptp = true; cliIo = true; }
        else if (a == "--ptp-domain") { cli.ptp = true; cli.ptpDomain = std::max(0, std::min(127, std::atoi(val().c_str()))); cliIo = true; }
        else if (a == "--ffmpeg") app.ffmpeg = val();
        else if (a == "--audio-backend") app.backend = val();
        else if (a == "--list-devices") listOnly = true;
        else if (a == "--open") openPage = true;
        else if (a == "--port") port = std::atoi(val().c_str());
        else if (a == "--bind") { bind = val(); app.fixedBind = true; }
        else if (a == "--web") app.webDir = val();
        else if (a == "--data") app.dataDir = val();
        else if (a == "--nowplaying-file") nowFile = val();
        else {
            std::puts("airproc [options]\n"
                      "\n"
                      "Started with no input or output options it uses what was last set up on the\n"
                      "tuning page (Inputs & outputs tab), where everything below can also be done.\n"
                      "Options given here are used for this run and shown on the page.\n"
                      "\n"
                      "  --list-devices              show sound-card inputs and outputs, then exit\n"
                      "\n"
                      "Inputs, highest priority first.  The first one that has audio is on air.\n"
                      "  --input device:<name|n>     a sound-card input (\"device:default\" for the system default)\n"
                      "  --input aes67:<ip>[:port]   an AES67 stream from the network (port 5004 unless given)\n"
                      "  --input livewire:<channel>  a Livewire channel from the network\n"
                      "  --input http(s)://...       a web stream (needs ffmpeg)\n"
                      "  --input <file>              a WAV, MP3 or FLAC file played in a loop\n"
                      "  --backup-dir <folder>       audio files played in name order when every input is silent\n"
                      "  --silence-db -50  --silence-secs 10  --return-secs 5\n"
                      "\n"
                      "Outputs, any number.  Each carries one of the processed signals.\n"
                      "  --output fm:<name|n>        48 kHz audio as an FM receiver hears it\n"
                      "  --output dab:<name|n>       48 kHz audio for a DAB encoder\n"
                      "  --output stream:<name|n>    48 kHz audio for a streaming encoder\n"
                      "  --output mpx:<name|n>       192 kHz composite for an FM exciter\n"
                      "\n"
                      "In place of a sound card an output can go to the network as 24-bit RTP:\n"
                      "  --output dab:aes67:239.69.83.2:5004      (1 ms packets, announced by SAP)\n"
                      "  --output fm:livewire:1234                (5 ms packets on that Livewire channel)\n"
                      "  --net-interface <ip>        this computer's address on the audio network\n"
                      "  --net-ttl 16                how many routers a multicast output may cross\n"
                      "  --ptp                       follow the PTP grandmaster on the network and lock network\n"
                      "                              outputs to it, as AES67 equipment expects (--ptp-domain 0)\n"
                      "\n"
                      "Or to a streaming server (needs ffmpeg beside the program, installed, or --ffmpeg <path>):\n"
                      "  --output stream:icecast://source:password@host:8000/live\n"
                      "  --output stream:icecasts://source:password@host/live     (secure, port 443)\n"
                      "      add ?codec=mp3|aac|opus&bitrate=128&rate=44100&name=My%20Station&genre=Pop as wanted\n"
                      "\n"
                      "  --open                      open the tuning page in the browser once running\n"
                      "  --port 8740  --bind 127.0.0.1  --data <dir>  --web <dir>  --nowplaying-file <path>");
            return 2;
        }
    }
    if (listOnly) return AudioIo::listDevices(app.backend);
    if (!legacyOut.empty()) cli.outputs.insert(cli.outputs.begin(), legacySource + ":" + legacyOut);

    {
        std::error_code ec;
        namespace fs = std::filesystem;
        std::filesystem::create_directories(std::filesystem::path(app.presetDir()), ec);
    }
    app.secrets.open(app.dataDir, app.dataDir == defaultDataDir ? std::string() : app.dataDir);
    std::string saved;
    if (readFile(app.dataDir + "/state.txt", saved)) loadText(app.base, saved);
    app.loadPresetMark();
    {
        std::string text;
        if (readFile(app.dataDir + "/routing.txt", text)) {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                double v = std::atof(line.c_str() + eq + 1);
                std::string k = line.substr(0, eq);
                if (k == "silenceDb") app.routing.silenceDb = v; else if (k == "silenceSecs") app.routing.silenceSecs = v; else if (k == "returnSecs") app.routing.returnSecs = v;
            }
        }
        if (optSilenceDb <= 0) app.routing.silenceDb = optSilenceDb;
        if (optSilenceSecs > 0) app.routing.silenceSecs = optSilenceSecs;
        if (optReturnSecs > 0) app.routing.returnSecs = optReturnSecs;
    }

    // Inputs and outputs: from the command line when given there, else what
    // the page last saved, else just the default sound output.
    if (cliIo) app.io = cli;
    else if (readFile(app.dataDir + "/io.txt", saved)) { app.io.load(saved); app.loadIoSecrets(); }
    else app.io.outputs.push_back("fm:default");

    if (app.ffmpeg.empty()) {                                      // a copy beside the program wins
        std::error_code ec;
#ifdef _WIN32
        std::filesystem::path beside = exeDir / "ffmpeg.exe";
#else
        std::filesystem::path beside = exeDir / "ffmpeg";
#endif
        app.ffmpeg = std::filesystem::exists(beside, ec) ? beside.string() : "ffmpeg";
    }
    {
        netInit();
        PipedChild probe;
        app.ffmpegOk = probe.start({app.ffmpeg, "-version"}, PipedChild::kNeither) && probe.wait(5000) == 0;
    }

    Engine engine(app.base);
    app.engine = &engine;

    app.port = port;
    app.access.open(app.dataDir);
    if (!app.fixedBind && app.access.network()) bind = "0.0.0.0";
    HttpServer http;
    http.bodyLimit = [&app](const HttpRequest& rq) { return uploadLimit(app, rq); };
    auto onRequest = [&app](const HttpRequest& rq, HttpResponse& rs) { handle(app, rq, rs); };
    if (!http.start(bind, port, onRequest)) {
        if (openPage) {                                            // opened a second time: show the page of the one that is running
            std::printf("AirProc is already running. Opening its page.\n");
            g_holdWindow = false;
            openBrowser("http://" + std::string(bind == "0.0.0.0" ? "127.0.0.1" : bind) + ":" + std::to_string(port) + "/");
            return 0;
        }
        std::fprintf(stderr, "cannot listen on %s:%d. Is another copy already running?\n", bind.c_str(), port);
        return 1;
    }
    if (!app.fixedBind)                                            // the page switches network access on and off
        std::thread([&app, &http, onRequest, port, bind]() mutable {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                if (!app.rebind.exchange(false)) continue;
                std::string want = app.access.network() ? "0.0.0.0" : "127.0.0.1";
                if (want == bind) continue;
                std::this_thread::sleep_for(std::chrono::milliseconds(300));   // let the answer to the request that asked go out
                http.stop();
                bool ok = false;
                for (int i = 0; i < 25 && !ok; ++i) { ok = http.start(want, port, onRequest); if (!ok) std::this_thread::sleep_for(std::chrono::milliseconds(200)); }
                if (ok) bind = want;
                else { std::fprintf(stderr, "PROBLEM: could not listen on %s:%d; staying on %s.\n", want.c_str(), port, bind.c_str()); http.start(bind, port, onRequest); }
                std::printf("The page now answers %s.\n", bind == "0.0.0.0" ? "on the network, with a login" : "on this computer only");
                std::fflush(stdout);
            }
        }).detach();
    std::printf("AirProc running.  Tuning interface: http://%s:%d/\nsettings in %s\n", bind == "0.0.0.0" ? "127.0.0.1" : bind.c_str(), port, app.dataDir.c_str());
    if (bind != "127.0.0.1") {
        std::string ip = primaryAddress();
        if (app.access.passwordSet()) std::printf("From other computers: http://%s:%d/ (asks for the password)\n", ip.empty() ? bind.c_str() : ip.c_str(), port);
        else std::printf("Other computers cannot use the page until a password is set on it from this computer (Access page).\n");
    }
    if (!app.ffmpegOk) std::printf("ffmpeg was not found: web-stream inputs and Icecast outputs will not work until it is installed or placed beside this program.\n");
    std::fflush(stdout);
    if (openPage) {                                                // on its own thread: it must never hold up the audio
        std::string url = "http://" + std::string(bind == "0.0.0.0" ? "127.0.0.1" : bind) + ":" + std::to_string(port) + "/";
        std::thread([url] { openBrowser(url); }).detach();
    }
    if (g_holdWindow || openPage) std::puts("Leave this window open while it runs. Close it to stop the processor.\nInputs and outputs are set up on the page, under Change set-up.");
    std::fflush(stdout);

    // Once a second: a reading for the graphs, and a look at whether anything
    // is wrong.  A fault has to last three seconds before it is logged, and
    // be gone for five (an input: thirty) before it is logged as over.
    app.events.open(app.dataDir);
    app.events.add(0, "AirProc started");
    std::thread([&app] {
        struct Fault { int level = 1, seen = 0, gone = 0; std::string text; bool told = false; };
        std::map<std::string, Fault> faults;
        std::string lastOnAir;
        bool haveOnAir = false;
        long long xrunsAtNote = -1;
        const void* lastSess = nullptr;                                 // outputs take a few seconds to connect after a start
        auto sessSince = std::chrono::steady_clock::now();
        auto lastNote = std::chrono::steady_clock::now() - std::chrono::minutes(5);
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            double cpu = 0;
            BlockMeters m = app.engine->meters(cpu);
            insight::Point pt;
            pt.t = int64_t(std::time(nullptr));
            pt.in = float(toDb(std::max(m.inPeak[0], m.inPeak[1])));
            for (int k = 0; k < kChains; ++k) {
                pt.loud[k] = m.loudS[k];
                pt.agc[k] = m.chainAgcDb[k];
                float gr = 0;
                for (int b = 0; b < kBands; ++b) gr = std::max(gr, m.compGr[k][b] + m.limitGr[k][b]);
                pt.gr[k] = gr;
            }
            app.history.push(pt);

            std::map<std::string, std::pair<int, std::string>> now;       // what is wrong this second
            std::string onAir, station;
            long long xruns = -1;
            bool have = false;
            {
                std::lock_guard<std::mutex> sg(app.sessMu);
                if (Session* S = app.sess) {
                    have = true;
                    if (S != lastSess) { lastSess = S; sessSince = std::chrono::steady_clock::now(); xrunsAtNote = -1; }
                    Router::Status st = S->router.status();
                    onAir = st.onAir;
                    if (!st.rows.empty() && onAir.empty()) now["air"] = {2, "Nothing is on air: every input is silent or has failed"};
                    else if (onAir == "Backup folder") now["air"] = {1, "The backup folder is on air: the inputs are silent or have failed"};
                    for (const Router::Row& r : st.rows) if (r.failed && r.name != "Backup folder") now["in:" + r.name] = {1, "Input failed: " + r.name};
                    for (const std::string& n : S->io.closedOutputs()) now["out:" + n] = {2, "Output not open: " + n};
                    for (auto& ice : S->iceOuts) if (!ice->sending()) now["ice:" + ice->label()] = {2, "Not sending to " + ice->label()};
                    if (S->ptp && !S->ptp->status().locked) now["ptp"] = {1, "The network clock (PTP) is not locked"};
                    xruns = S->io.xruns() + S->netXruns();
                }
                std::lock_guard<std::mutex> g(app.mu);
                station = app.base.rdsPs;
            }
            if (!have || std::chrono::steady_clock::now() - sessSince < std::chrono::seconds(20)) continue;   // being restarted, or only just started
            for (auto& n : now) {
                Fault& f = faults[n.first];
                f.level = n.second.first; f.text = n.second.second; f.gone = 0;
                if (++f.seen >= 3 && !f.told) { f.told = true; app.events.add(f.level, f.text, station); }
            }
            for (auto it = faults.begin(); it != faults.end();) {
                Fault& f = it->second;
                if (now.count(it->first)) { ++it; continue; }
                // An input that comes and goes (quiet passages, a poor link) is one fault, not one per gap.
                if (!f.told || ++f.gone >= (it->first.compare(0, 3, "in:") == 0 ? 30 : 5)) {
                    if (f.told) app.events.add(0, "Back to normal: " + f.text, station, f.level);
                    it = faults.erase(it);
                } else ++it;
            }
            if (haveOnAir && onAir != lastOnAir && !onAir.empty()) app.events.add(0, "On air: " + onAir, station);
            if (!onAir.empty() || !haveOnAir) { lastOnAir = onAir; haveOnAir = true; }
            if (xrunsAtNote < 0 || xruns < xrunsAtNote) xrunsAtNote = xruns;   // first look, or the set-up was restarted
            if (xruns > xrunsAtNote && std::chrono::steady_clock::now() - lastNote > std::chrono::minutes(1)) {
                app.events.add(1, "Audio dropouts: " + std::to_string(xruns - xrunsAtNote) + " since the last note", station);
                xrunsAtNote = xruns;
                lastNote = std::chrono::steady_clock::now();
            }
        }
    }).detach();

    if (!nowFile.empty())                                          // first line of a text file = now playing
        std::thread([&app, nowFile] {
            std::string last;
            for (;;) {
                std::string text;
                if (readFile(nowFile, text)) {
                    text = text.substr(0, text.find_first_of("\r\n"));
                    if (text != last) {
                        last = text;
                        std::lock_guard<std::mutex> sg(app.sessMu);
                        std::lock_guard<std::mutex> g(app.mu);
                        app.nowPlaying = text.substr(0, 64);
                        app.pushAndSave();
                    }
                }
                std::this_thread::sleep_for(std::chrono::seconds(2));
            }
        }).detach();

    // Real-time loop in 10 ms blocks.  The first output device sets the
    // pace (about 100 ms kept queued); with no output device the system
    // clock does.  Inputs are read through rings and slip if their clock differs.
    // When the set-up is changed from the page everything is closed and
    // opened again with the new one; the processor itself carries on.
    const size_t blk = 480;
    std::vector<float> l(blk), r(blk), net;
    Output out;
    for (;;) {
        IoConfig cfg;
        Router::Settings routing;
        { std::lock_guard<std::mutex> g(app.mu); cfg = app.io; routing = app.routing; app.reload = false; }
        std::unique_ptr<Session> sess = buildSession(cfg, app);
        Session& S = *sess;
        routing.force = -1;
        for (int k = 0; k < 3; ++k) {
            routing.chainSrc[k] = -1;
            for (size_t i = 0; i < S.inSpecs.size(); ++i) if (!cfg.route[k].empty() && S.inSpecs[i] == cfg.route[k]) routing.chainSrc[k] = int(i);
        }
        S.router.set(routing);
        {
            std::lock_guard<std::mutex> sg(app.sessMu);
            std::lock_guard<std::mutex> g(app.mu);
            for (auto& ice : S.iceOuts) { ice->setSong(app.nowPlaying.empty() ? app.base.rdsRt : app.nowPlaying); ice->start(); }
            app.sess = sess.get();
        }
        auto oneBlock = [&] {
            S.router.process(l.data(), r.data(), blk);
            const float *cl[3], *cr[3];
            for (int k = 0; k < 3; ++k) S.router.chainFeed(k, l.data(), r.data(), blk, cl[k], cr[k]);
            engine.process(cl, cr, blk, out);
            S.io.write(out);
            auto stereo = [&](int source) {
                const std::vector<float>& L = source == AudioIo::kStream ? out.streamL : source == AudioIo::kDab ? out.dabL : out.monL;
                const std::vector<float>& R = source == AudioIo::kStream ? out.streamR : source == AudioIo::kDab ? out.dabR : out.monR;
                net.resize(L.size() * 2);
                for (size_t i = 0; i < L.size(); ++i) { net[2 * i] = L[i]; net[2 * i + 1] = R[i]; }
            };
            for (auto& o : S.netOuts) {
                if (o->source() == AudioIo::kMpx) { o->write(out.mpx.data(), out.mpx.size()); continue; }
                stereo(o->source());
                o->write(net.data(), net.size());
            }
            for (auto& o : S.iceOuts) { stereo(o->source()); o->write(net.data(), net.size()); }
        };
        auto next = std::chrono::steady_clock::now();
        while (!app.reload) {
            if (S.io.hasOutput()) {
                while (S.io.queuedFrames() < 4800) oneBlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                next = std::chrono::steady_clock::now();
            } else {
                oneBlock();
                next += std::chrono::milliseconds(10);
                auto now = std::chrono::steady_clock::now();
                if (next < now - std::chrono::seconds(1)) next = now;  // fell far behind: do not race to catch up
                std::this_thread::sleep_until(next);
            }
        }
        std::puts("Inputs and outputs are being restarted with the new set-up.");
        { std::lock_guard<std::mutex> sg(app.sessMu); app.sess = nullptr; }
        sess.reset();
    }
}
