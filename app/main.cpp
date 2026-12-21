// AirProc: real-time engine with a built-in web tuning interface.
#include "airproc/params.h"
#include "airproc/sts_import.h"
#include "http.h"          // first: on Windows the socket headers must come before anything that pulls in windows.h
#include "audio_io.h"
#include "airproc/mic.h"
#include "engine.h"
#include "mic_fast.h"
#include "icecast.h"
#include "net_audio.h"
#include "webstream.h"
#include "router.h"
#include "airproc/uecp.h"
#include "airproc/playout.h"
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <map>
#include "secrets.h"
#include "auth.h"
#include "cluster.h"
#include "insight.h"
#include "airproc/assist.h"
#include "version.h"
#include <chrono>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <set>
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
// The presets that come with AirProc (the presets/ folder, built in by CMake).
static const std::pair<const char*, const char*> kShippedPresets[] = {
#include "shipped_presets.inc"
    {nullptr, nullptr}};

// Puts each preset that comes with AirProc into the preset list once.  The names
// already put there are kept in ".shipped", so one the user deleted stays deleted,
// and a preset of their own with the same name is never written over.
static void installShippedPresets(const std::string& dir) {
    std::string done, add;
    readFile(dir + "/.shipped", done);
    std::set<std::string> had;
    { std::istringstream in(done); std::string line; while (std::getline(in, line)) if (!line.empty()) had.insert(line); }
    for (const auto* p = kShippedPresets; p->first; ++p) {
        if (had.count(p->first)) continue;
        std::string path = dir + "/" + p->first + ".preset", existing;
        if (!readFile(path, existing) && !writeFileAtomic(path, p->second)) continue;   // try again next start
        add += std::string(p->first) + "\n";
    }
    if (!add.empty()) writeFileAtomic(dir + "/.shipped", done + (done.empty() || done.back() == '\n' ? "" : "\n") + add);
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
    bool micGiven[4] = {false, false, false, false};   // set by load(): the text had a line for that microphone
    std::string mic[4];          // microphones 1 to 4: "<L|R|LR>;<input entry>", empty = not connected
    std::string route[3];        // per processing chain (FM, DAB, Streaming): the input entry it takes, empty = the on-air programme
    int netTtl = 16, ptpDomain = 0, netBufferMs = 150;
    int micFast = 0;                           // low delay for the microphones: the sound card buffer in frames, 0 = off
    bool micFastGiven = false;
    int uecpPort = 0;                          // UDP port for UECP from a playout or RDS system; 0 = not listening
    bool uecpGiven = false;
    std::string uecpFrom;                      // the one address UECP is taken from; empty = this computer only
    bool uecpFromGiven = false;
    bool ptp = false;
    std::map<std::string, Router::Fix> fix;   // by input entry: trim, balance, channels, polarity

    std::string dump() const {
        std::string o;
        for (const std::string& i : inputs) o += "input=" + i + "\n";
        for (const std::string& x : outputs) o += "output=" + x + "\n";
        for (int i = 0; i < 4; ++i) if (!mic[i].empty()) o += "mic" + std::to_string(i + 1) + "=" + mic[i] + "\n";
        o += "micFast=" + std::to_string(micFast) + "\n";
        for (const auto& f : fix) {
            if (f.second.plain() || std::find(inputs.begin(), inputs.end(), f.first) == inputs.end()) continue;
            char b[96];
            std::snprintf(b, sizeof b, "inputFix=%g;%g;%d;%d;%d;", f.second.trimDb, f.second.balanceDb, f.second.channels, int(f.second.invL), int(f.second.invR));
            o += b + f.first + "\n";
        }
        o += "routeFm=" + route[0] + "\nrouteDab=" + route[1] + "\nrouteStream=" + route[2] + "\n";
        o += "backup=" + backupDir + "\nnetInterface=" + netIface + "\nnetTtl=" + std::to_string(netTtl) + "\nnetBuffer=" + std::to_string(netBufferMs) + "\nuecpPort=" + std::to_string(uecpPort) + "\nuecpFrom=" + uecpFrom + "\nptp=" + (ptp ? "1" : "0") + "\nptpDomain=" + std::to_string(ptpDomain) + "\n";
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
            else if (k.size() == 4 && k.compare(0, 3, "mic") == 0 && k[3] >= '1' && k[3] <= '4') { mic[k[3] - '1'] = v; micGiven[k[3] - '1'] = true; }
            else if (k == "inputFix") {
                Router::Fix f; int a = 0, b = 0, used = 0;
                if (std::sscanf(v.c_str(), "%lf;%lf;%d;%d;%d;%n", &f.trimDb, &f.balanceDb, &f.channels, &a, &b, &used) >= 5 && used > 0) {
                    f.trimDb = std::max(-24.0, std::min(24.0, f.trimDb)); f.balanceDb = std::max(-12.0, std::min(12.0, f.balanceDb));
                    f.channels = std::max(0, std::min(4, f.channels)); f.invL = a != 0; f.invR = b != 0;
                    fix[v.substr(size_t(used))] = f;
                }
            }
            else if (k == "micFast") { int n = std::atoi(v.c_str()); micFast = n <= 0 ? 0 : std::max(16, std::min(1024, n)); micFastGiven = true; }
            else if (k == "backup") backupDir = v;
            else if (k == "routeFm") route[0] = v;
            else if (k == "routeDab") route[1] = v;
            else if (k == "routeStream") route[2] = v;
            else if (k == "netInterface") netIface = v;
            else if (k == "netTtl") netTtl = std::max(1, std::min(255, std::atoi(v.c_str())));
            else if (k == "netBuffer") netBufferMs = std::max(20, std::min(1000, std::atoi(v.c_str())));
            else if (k == "ptp") ptp = v == "1";
            else if (k == "uecpFrom") { in_addr t{}; uecpFrom = (v == "any" || ::inet_pton(AF_INET, v.c_str(), &t) == 1) ? v : std::string(); uecpFromGiven = true; }
            else if (k == "uecpPort") { int n = std::atoi(v.c_str()); uecpPort = n >= 1 && n <= 65535 ? n : 0; uecpGiven = true; }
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
// A microphone entry taken apart: which channel of the input it is (0 left,
// 1 right, 2 both added), and the input entry itself.
static bool micEntry(const std::string& v, int& pick, std::string& spec) {
    size_t sc = v.find(';');
    if (sc == std::string::npos) { pick = 0; spec = v; return !v.empty(); }
    std::string c = v.substr(0, sc);
    pick = c == "R" ? 1 : c == "LR" ? 2 : 0;
    spec = v.substr(sc + 1);
    return !spec.empty();
}
// Checks one output entry.  safe = the entry with any password hidden.
static bool checkOutput(const std::string& spec, std::string& label, std::string& safe, std::string& err) {
    size_t c = spec.find(':');
    int source = 0;
    if (c == std::string::npos || !AudioIo::parseSource(spec.substr(0, c), source) || c + 1 >= spec.size()) { err = "an output is <fm|dab|stream|mpx|cue|mic1..mic4|micmix>:<where>, got " + spec; return false; }
    std::string where = spec.substr(c + 1), sig = spec.substr(0, c);
    safe = spec;
    if (IcecastSpec::isIcecast(where)) {
        IcecastSpec ic;
        if (source == AudioIo::kMpx) { err = "the composite (MPX) signal cannot go to Icecast; use FM, DAB, Streaming or a microphone"; return false; }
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
    // The microphones' low-delay path (mic_fast.h).
    std::unique_ptr<MicFast> fast;
    bool fastOn = false;                                 // it is running; the processing loop does not process the microphones
    int fastSrc = -1;                                    // the microphone input that is on its sound card
    std::vector<float> fastIn[4];
    std::string fastWhy;                                 // why it is not running, when it was asked for
    ~Session() { io.stop(); }                            // the sound card threads use fast: stop them before anything goes
    std::unique_ptr<BackupPlayer> backup;
    std::unique_ptr<PtpClock> ptp;                       // before the senders: they use it until they stop
    std::vector<std::unique_ptr<RtpReceiver>> netIns;
    std::vector<std::unique_ptr<WebStreamIn>> webIns;
    std::vector<std::unique_ptr<RtpSender>> netOuts;
    std::vector<std::unique_ptr<IcecastOut>> iceOuts;
    std::vector<std::string> problems;
    std::vector<std::string> inSpecs;                    // the entry behind each router input, in router order
    // Microphone inputs.  Two microphones on the two channels of one input share it.
    struct MicSrc {
        std::string spec, label;
        std::function<bool(float*, float*, size_t)> pull;
        std::vector<float> l, r;
        bool ok = false;
    };
    std::vector<MicSrc> micSrcs;
    int micSrc[4] = {-1, -1, -1, -1}, micPick[4] = {0, 0, 0, 0};
    std::vector<float> micBuf[4];
    long long netXruns() const { long long n = 0; for (auto& o : netOuts) n += o->xruns(); return n; }
};

// With --behind-proxy nothing counts as "this computer": every visitor logs in.
static bool g_behindProxy = false;
struct App {
    std::mutex sessMu;           // guards sess; take it before mu, never after
    Session* sess = nullptr;     // null while inputs and outputs are being restarted
    std::atomic<bool> reload{false};

    std::mutex mu;
    Params base;                 // what the engineer has set
    std::string nowPlaying;      // overrides the radiotext while non-empty
    // Where now playing is read from, when the playout system is asked for it (playout.txt).
    struct PlayoutSource {
        std::string kind = "off", url, station;
        std::string dump() const { return "kind=" + kind + "\nurl=" + url + "\nstation=" + station + "\n"; }
        void load(const std::string& text) {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                while (!v.empty() && v.back() == ' ') v.pop_back();
                while (!v.empty() && v.front() == ' ') v.erase(0, 1);
                if (k == "kind") kind = v; else if (k == "url") url = v; else if (k == "station") station = v;
            }
        }
    };
    PlayoutSource playout;
    std::string playoutText, playoutErr;     // the last answer, for the page
    std::time_t playoutAt = 0;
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

    // ---- more stations: each one is another copy of this program with a settings folder of its own ----
    // A copy that keeps stopping is started again after 3 s, then 6, 12 ... up to once a minute, with one event for the whole episode.
    struct Retry {
        std::chrono::steady_clock::time_point next{}, started{};
        int wait = 3;
        bool told = false, toldSlow = false;
        // 0 = leave it, 1 = start it, 2 = start it and say so, 3 = start it and say it keeps stopping
        int due(bool alive, std::chrono::steady_clock::time_point now) {
            if (alive) { if (told && now - started > std::chrono::seconds(90)) { told = toldSlow = false; wait = 3; } return 0; }
            if (now < next) return 0;
            int say = !told ? 2 : (wait >= 60 && !toldSlow ? 3 : 1);
            if (say == 3) toldSlow = true;
            told = true;
            started = now;
            next = now + std::chrono::seconds(wait);
            wait = wait * 2 > 60 ? 60 : wait * 2;
            return say;
        }
    };
    struct Station { int id = 0; std::string name; std::unique_ptr<PipedChild> proc; int starts = 0; Retry retry; };
    std::mutex stMu;
    std::vector<Station> stations;       // station 1 is this program and is not in the list
    std::string firstName = "Station 1", selfPath;
    bool child = false;                  // this copy is one of those stations
    int stationPort(int id) const { return port + id - 1; }
    std::string stationDir(int id) const { return dataDir + "/station-" + std::to_string(id); }
    void saveStations() {
        std::string o = "1|" + firstName + "\n";
        for (const Station& st : stations) o += std::to_string(st.id) + "|" + st.name + "\n";
        writeFileAtomic(dataDir + "/stations.txt", o);
    }
    void loadStations() {
        std::string text;
        if (!readFile(dataDir + "/stations.txt", text)) return;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            size_t bar = line.find('|');
            if (bar == std::string::npos) continue;
            int id = std::atoi(line.substr(0, bar).c_str());
            std::string name = stationName(line.substr(bar + 1));
            if (id == 1) { if (!name.empty()) firstName = name; continue; }
            if (id < 2 || id > 16 || name.empty()) continue;
            Station st; st.id = id; st.name = name;
            stations.push_back(std::move(st));
        }
    }
    static std::string stationName(const std::string& s) {
        std::string o;
        for (char c : s) if (static_cast<unsigned char>(c) >= 32 && c != '|' && c != '"' && c != '\\' && c != '<' && c != '>') o += c;
        while (!o.empty() && o.back() == ' ') o.pop_back();
        while (!o.empty() && o[0] == ' ') o.erase(0, 1);
        return o.substr(0, 40);
    }
    // Starts the copy for a station.  The caller holds stMu.
    bool startCopy(std::unique_ptr<PipedChild>& proc, int onPort, const std::string& dir) {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dir), ec);
        std::vector<std::string> a = {selfPath, "--child", "--port", std::to_string(onPort), "--bind", "127.0.0.1", "--data", dir, "--web", webDir};
        if (!backend.empty()) { a.push_back("--audio-backend"); a.push_back(backend); }
        if (!ffmpeg.empty()) { a.push_back("--ffmpeg"); a.push_back(ffmpeg); }
        if (g_behindProxy) a.push_back("--behind-proxy");
        proc.reset(new PipedChild);
        if (!proc->start(a, PipedChild::kFeed)) return false;   // it stops when our end of this pipe closes, so it never outlives us
        std::string line = childToken + "\n";                   // what it will ask of every request from now on
        return proc->write(line.data(), line.size());
    }
    std::string childToken = auth::hex(auth::randomBytes(24));
    bool startStation(Station& st) { ++st.starts; return startCopy(st.proc, stationPort(st.id), stationDir(st.id)); }

    // ---- a group of servers ----
    // Each server runs its own stations.  The others' stations show on this
    // page too, and when a server stops answering the rest start its stations
    // from the copies of its settings they keep.
    struct RemoteStation { int id = 0; std::string name, from; bool running = false; };
    struct Peer {
        std::string addr, host, name, error;
        int port = 0, cores = 1;
        bool alive = false, toldDown = false;
        std::chrono::steady_clock::time_point lastOk = std::chrono::steady_clock::now(), aliveSince = lastOk, lastCopy{};
        std::vector<RemoteStation> stations;             // the last list it gave; kept while it is down, as that is what gets taken over
        std::map<int, std::string> copyHash;
        std::map<int, bool> toldNoCopy;
    };
    // A station of another server that is running here while that server is away.
    struct Guest { int slot = 0, homeId = 0, starts = 0; std::string homeAddr, homeName, name, dir; std::unique_ptr<PipedChild> proc; Retry retry; };
    std::mutex clMu;                                     // take it before stMu, never after
    std::mutex clMuTold;                                 // guards Peer::toldNoCopy, which is touched with stMu held
    std::string clName, clKey, clWitness, clProblem;
    std::vector<std::shared_ptr<Peer>> peers;
    bool clFailover = true;
    int clFailAfter = 10;
    cluster::Verifier clVerify;
    std::vector<Guest> guests;                           // guarded by stMu
    static constexpr int kGuestBase = 100, kGuestMax = 16;
    int guestPort(int slot) const { return port + 20 + slot; }
    static int cores() { unsigned n = std::thread::hardware_concurrency(); return n ? int(n) : 1; }
    static std::string addrDir(const std::string& addr) { std::string o; for (char c : addr) o += std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' ? c : '_'; return o; }
    std::string standbyDir(const Peer& p) const { return dataDir + "/standby/" + addrDir(p.addr); }

    // call with clMu held
    void saveCluster() {
        std::string o = "name=" + clName + "\nfailover=" + (clFailover ? "1" : "0") + "\nfailAfter=" + std::to_string(clFailAfter) + "\nwitness=" + clWitness + "\n";
        for (const auto& p : peers) o += "peer=" + p->addr + "\n";
        clProblem.clear();
        if (!clKey.empty() && !secrets.put("cluster-key", clKey)) {
            clProblem = "The group key could not be put in this computer's password store, so it is kept in the settings file (cluster.txt) unprotected.";
            o += "key=" + clKey + "\n";
        }
        writeFileAtomic(dataDir + "/cluster.txt", o);
    }
    std::shared_ptr<Peer> makePeer(const std::string& addr) {
        auto p = std::make_shared<Peer>();
        if (!cluster::splitAddr(addr, p->host, p->port)) return nullptr;
        p->addr = p->host + ":" + std::to_string(p->port);
        // what we knew of it before a restart: it may be down right now
        std::string text;
        if (readFile(standbyDir(*p) + "/stations.txt", text)) {
            std::istringstream in(text);
            std::string line;
            while (std::getline(in, line)) {
                size_t bar = line.find('|');
                if (bar == std::string::npos) continue;
                if (line.compare(0, bar, "name") == 0) { p->name = stationName(line.substr(bar + 1)); continue; }
                RemoteStation rs; rs.id = std::atoi(line.c_str()); rs.name = stationName(line.substr(bar + 1));
                if (rs.id >= 1 && rs.id < kGuestBase) p->stations.push_back(rs);
            }
        }
        return p;
    }
    void loadCluster() {
        char hn[128] = "";
        ::gethostname(hn, sizeof hn - 1);
        clName = stationName(hn);
        if (clName.empty()) clName = "Server";
        secrets.get("cluster-key", clKey);
        std::string text;
        if (!readFile(dataDir + "/cluster.txt", text)) return;
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "name" && !stationName(v).empty()) clName = stationName(v);
            else if (k == "failover") clFailover = v == "1";
            else if (k == "failAfter") clFailAfter = std::max(5, std::min(600, std::atoi(v.c_str())));
            else if (k == "witness") clWitness = v;
            else if (k == "key" && clKey.empty()) clKey = v;
            else if (k == "peer" && peers.size() < 15) { auto p = makePeer(v); if (p) peers.push_back(p); }
        }
    }
    // The settings of one of this server's stations, for the others to keep: small text files only.
    bool copyOf(int id, const std::string& server, cluster::Files& files) {
        std::string dir = id == 1 ? dataDir : stationDir(id), text;
        Secrets theirs;
        theirs.open(dir, dir);                           // a station's copy keeps its passwords under its own folder's name
        Secrets& sec = id == 1 ? secrets : theirs;
        for (const char* n : {"state.txt", "io.txt", "routing.txt", "mics.txt", "schedule.txt", "current-preset.txt"}) {
            if (!readFile(dir + "/" + n, text)) continue;
            if (std::string(n) == "io.txt") {            // with the passwords in: the other server has no other way to get them
                IoConfig c;
                c.load(text);
                for (std::string& spec : c.outputs) {
                    std::string sig, pw;
                    IcecastSpec ic;
                    if (icecastOf(spec, sig, ic) && ic.password == "****" && sec.get(secretName(ic), pw)) { ic.password = pw; spec = sig + ":" + ic.spec(false); }
                }
                text = c.dump();
            }
            files.push_back({n, text});
        }
        size_t total = 0;
        for (const char* sub : {"presets", "mic-presets", "mic-sessions"}) {
            std::error_code ec;
            for (std::filesystem::directory_iterator it(std::filesystem::path(dir + "/" + sub), ec), end; !ec && it != end; it.increment(ec)) {
                std::string n = std::string(sub) + "/" + it->path().filename().string();
                if (!it->is_regular_file(ec) || !cluster::safeName(n) || !readFile(dir + "/" + n, text) || text.size() > (256u << 10)) continue;
                if ((total += text.size()) > (8u << 20)) break;
                files.push_back({n, text});
            }
        }
        files.push_back({"copied.txt", "A copy of station " + std::to_string(id) + " of server " + server + ".\n"});   // a station still on its defaults has nothing else
        return true;
    }
    bool chainOff[3] = {false, false, false};   // processing chains the engineer has switched off
    Engine* engine = nullptr;
    insight::History history;    // one reading a second for the graphs
    insight::EventLog events;    // what happened, and where alerts go

    // Tuning assistant (assist.h).  One question at a time; the answer is
    // fetched by the page when it is ready.
    std::mutex assistMu;
    assist::Config assistCfg;
    int assistJob = 0;
    bool assistBusy = false;
    std::string assistResult;
    void assistLoad() {
        std::ifstream f(dataDir + "/assist.txt", std::ios::binary);
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.compare(0, 9, "provider=") == 0) assistCfg.provider = line.substr(9);
            else if (line.compare(0, 6, "model=") == 0) assistCfg.model = line.substr(6);
            else if (line.compare(0, 4, "url=") == 0) assistCfg.url = line.substr(4);
        }
        if (assistCfg.provider != "claude" && assistCfg.provider != "ollama") assistCfg.provider.clear();
    }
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
        char b[220];
        std::snprintf(b, sizeof b, "silenceDb=%g\nsilenceSecs=%g\nreturnSecs=%g\noff.fm=%d\noff.dab=%d\noff.stream=%d\n", routing.silenceDb, routing.silenceSecs, routing.returnSecs, int(chainOff[0]), int(chainOff[1]), int(chainOff[2]));
        writeFileAtomic(dataDir + "/routing.txt", b);
    }

    std::string presetDir() const { return dataDir + "/presets"; }

    // Puts a saved preset on air.  The caller holds mu.
    bool loadPresetNamed(const std::string& name, const std::string& why) {
        std::string text;
        if (name == "Factory default") {
            Params fresh;                                          // keep the station identity
            fresh.rdsPi = base.rdsPi; fresh.rdsPty = base.rdsPty; fresh.rdsPs = base.rdsPs; fresh.rdsRt = base.rdsRt; fresh.station = base.station;
            base = fresh;
        } else if (!name.empty() && readFile(presetDir() + "/" + name + ".preset", text)) {
            loadText(base, text);
        } else return false;
        pushAndSave(); markPreset(name); events.add(0, why + name);
        return true;
    }

    // ---- presets by time of day ----
    // One line each: "1111100 06:00 Breakfast" = Monday to Friday at 06:00 load "Breakfast".
    // The seven digits are Monday to Sunday.  A preset stays until the next entry, or until someone loads another.
    struct SchedEntry { int days = 0, minute = 0; std::string preset; };
    bool schedOn = false;
    std::vector<SchedEntry> sched;
    int schedLast = -1;                                            // minute of the week last looked at
    std::string schedText() const {
        std::string o = std::string("on=") + (schedOn ? "1" : "0") + "\n";
        for (const SchedEntry& e : sched) {
            char b[32];
            std::string d;
            for (int i = 0; i < 7; ++i) d += (e.days >> i) & 1 ? '1' : '0';
            std::snprintf(b, sizeof b, " %02d:%02d ", e.minute / 60, e.minute % 60);
            o += d + b + e.preset + "\n";
        }
        return o;
    }
    void schedLoad(const std::string& text) {
        sched.clear();
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.rfind("on=", 0) == 0) { schedOn = line == "on=1"; continue; }
            if (line.size() < 15 || line[7] != ' ' || line[10] != ':' || line[13] != ' ') continue;
            SchedEntry e;
            for (int i = 0; i < 7; ++i) if (line[size_t(i)] == '1') e.days |= 1 << i;
            int h = std::atoi(line.substr(8, 2).c_str()), m = std::atoi(line.substr(11, 2).c_str());
            e.preset = cleanName(line.substr(14));
            if (!e.days || h < 0 || h > 23 || m < 0 || m > 59 || e.preset.empty() || sched.size() >= 200) continue;
            e.minute = h * 60 + m;
            sched.push_back(e);
        }
    }
    static int minuteOfWeek(std::string* shown = nullptr) {
        std::time_t t = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        int day = (tm.tm_wday + 6) % 7;                            // Monday = 0
        if (shown) {
            static const char* dn[7] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
            char b[40];
            std::snprintf(b, sizeof b, "%s %02d:%02d", dn[day], tm.tm_hour, tm.tm_min);
            *shown = b;
        }
        return day * 1440 + tm.tm_hour * 60 + tm.tm_min;
    }
    std::string schedJson() const {
        std::string now, o = std::string("{\"ok\":true,\"on\":") + (schedOn ? "true" : "false") + ",\"entries\":[";
        minuteOfWeek(&now);
        for (size_t i = 0; i < sched.size(); ++i) {
            const SchedEntry& e = sched[i];
            std::string d;
            for (int k = 0; k < 7; ++k) d += (e.days >> k) & 1 ? '1' : '0';
            char t[16];
            std::snprintf(t, sizeof t, "%02d:%02d", e.minute / 60, e.minute % 60);
            o += std::string(i ? "," : "") + "{\"days\":\"" + d + "\",\"time\":\"" + t + "\",\"preset\":" + jsonStr(e.preset) + "}";
        }
        return o + "],\"now\":" + jsonStr(now) + "}";
    }
    // Once a second.  Loads the entry whose time has just come.  After a gap
    // (the clock was set, the computer slept) nothing is caught up on.
    void schedTick() {
        int now = minuteOfWeek();
        std::lock_guard<std::mutex> g(mu);
        int was = schedLast;
        schedLast = now;
        if (!schedOn || was < 0 || was == now) return;
        int gap = (now - was + 10080) % 10080;
        if (gap > 5) return;
        const SchedEntry* hit = nullptr;
        for (int k = 1; k <= gap; ++k) {
            int mw = (was + k) % 10080;
            for (const SchedEntry& e : sched)
                if (((e.days >> (mw / 1440)) & 1) && e.minute == mw % 1440) hit = &e;
        }
        if (!hit) return;
        if (hit->preset == presetName && dumpPreset(base) == presetRef) return;    // already on air, untouched
        if (!loadPresetNamed(hit->preset, "Schedule: preset loaded: ")) events.add(1, "Schedule: there is no preset called " + hit->preset);
    }

    // ---- microphones (guarded by mu) ----
    MicBankParams mics;
    std::string micPreset[kMics];                                  // the voice preset last loaded on each
    std::string micPresetDir() const { return dataDir + "/mic-presets"; }
    std::string micSessionDir() const { return dataDir + "/mic-sessions"; }
    std::string micText() const {
        std::string t = dumpMics(mics);
        for (int i = 0; i < kMics; ++i) t += "mic" + std::to_string(i + 1) + ".preset=" + micPreset[i] + "\n";
        return t;
    }
    int micLoad(const std::string& text) {
        std::istringstream in(text);
        std::string line;
        int n = 0;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            size_t eq = line.find('=');
            if (eq == std::string::npos || line[0] == '#') continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k.size() == 11 && k.compare(0, 3, "mic") == 0 && k.compare(4, 7, ".preset") == 0 && k[3] >= '1' && k[3] < '1' + kMics) { micPreset[k[3] - '1'] = v.substr(0, 60); ++n; }
            else if (setMicParam(mics, k, v)) {
                ++n;
                if (k.compare(0, 3, "mic") == 0 && k.size() > 5 && k[4] == '.')              // a sound setting changed by hand: no longer that preset as saved
                    for (const MicDef& d : micDefs()) if (d.inPreset && d.key == k.substr(5)) micTouched[k[3] - '1'] = true;
            }
        }
        return n;
    }
    bool micTouched[kMics] = {false, false, false, false};
    void pushMics() {
        engine->setMicParams(mics);
        std::string t = micText();
        for (int i = 0; i < kMics; ++i) t += "mic" + std::to_string(i + 1) + ".touched=" + (micTouched[i] ? "1" : "0") + "\n";
        writeFileAtomic(dataDir + "/mics.txt", t);
    }
    static std::vector<std::string> listFiles(const std::string& dir, const std::string& ext) {
        std::vector<std::string> v;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(std::filesystem::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            std::string n = it->path().filename().string();
            if (n.size() > ext.size() && n.compare(n.size() - ext.size(), ext.size(), ext) == 0) v.push_back(n.substr(0, n.size() - ext.size()));
        }
        std::sort(v.begin(), v.end());
        return v;
    }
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

    std::chrono::steady_clock::time_point toneUntil{};   // a test tone switches itself off then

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
// Exactly localhost, [::1] or a 127.x.x.x address.  A name that only begins
// with "127." (127.0.0.1.example.com) is somebody else's: a web page there
// could be pointed back at this computer and would otherwise count as local.
static bool localHostName(const std::string& host) {
    std::string h = host.substr(0, host.rfind(':') == std::string::npos || host.back() == ']' ? std::string::npos : host.rfind(':'));
    if (h == "localhost" || h == "[::1]") return true;
    int parts = 0, digits = 0, value = 0;
    for (size_t i = 0; i <= h.size(); ++i) {
        if (i < h.size() && h[i] >= '0' && h[i] <= '9') { value = value * 10 + (h[i] - '0'); if (++digits > 3 || value > 255) return false; continue; }
        if (!digits || (i < h.size() && h[i] != '.')) return false;
        if (parts == 0 && value != 127) return false;
        ++parts; digits = 0; value = 0;
    }
    return parts == 4;
}
// A request counts as from this computer only when it came over loopback,
// carries no sign of having been passed on by a proxy, and names this
// computer.  With --behind-proxy nothing counts: every visitor logs in.
// A station's copy is given this by the copy that started it (on its input,
// never on a command line) and from then on believes only requests that carry
// it: nothing else on this computer can talk to a station's own port as if it
// were the page.
static std::string g_parentToken;
// A browser says when a request was started by a page on another site, and
// (for anything but a plain link) which site.  Such a request never counts as
// "this computer": a web page opened in a browser here must not be able to
// act as the operator.  AirProc's own fetches (now playing, web streams) send
// the same mark, so a server that redirects them back here gains nothing.
static bool otherSite(const HttpRequest& req) {
    std::string s = req.header("sec-fetch-site");
    if (s == "cross-site" || s == "same-site") return true;
    auto o = req.headers.find("origin");
    if (o == req.headers.end()) return false;
    size_t at = o->second.find("://");
    return at == std::string::npos || o->second.substr(at + 3) != req.header("host");
}
static bool fromHere(const HttpRequest& req) {
    if (!req.local) return false;
    if (!g_parentToken.empty()) return auth::sameBytes(req.header("x-airproc-parent"), g_parentToken);
    if (req.path.find("/api/") != std::string::npos && otherSite(req)) return false;
    return !g_behindProxy && !req.headers.count("x-forwarded-for") && !req.headers.count("forwarded") && !req.headers.count("x-real-ip") && localHostName(req.header("host"));
}
// Whose wrong passwords are counted.  Behind a proxy on this computer every
// request arrives from 127.0.0.1, so the address the proxy reports is used
// (only a loopback proxy is believed).
static std::string guesser(const HttpRequest& req) {
    if (!req.local) return req.peer;
    std::string x = req.header("x-forwarded-for");
    if (!x.empty()) { size_t c = x.rfind(','); x = c == std::string::npos ? x : x.substr(c + 1); }
    else x = req.header("x-real-ip");
    while (!x.empty() && x.front() == ' ') x.erase(0, 1);
    while (!x.empty() && x.back() == ' ') x.pop_back();
    return x.empty() || x.size() > 64 ? req.peer : x;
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
    static const char* ok[] = {"/api/mic/schema", "/api/mic/state", "/api/mic/meters", "/api/schema", "/api/state", "/api/meters", "/api/audio", "/api/inputs", "/api/history", "/api/spectrum", "/api/events", "/api/about", "/api/access", "/api/stations", "/api/schedule", "/api/cluster"};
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
    if ((req.path != "/api/inputs/upload" && !((req.path.compare(0, 3, "/s/") == 0 || req.path.compare(0, 3, "/n/") == 0) && req.path.find("/api/inputs/upload") != std::string::npos)) || req.method != "POST" || !req.headers.count("x-airproc")) return 0;
    bool local = fromHere(req);
    if (local || app.access.sessionRole(req.cookie(kSessionCookie)) >= auth::Access::kEngineer) return kUploadMax;
    std::string h = req.header("authorization");
    if (h.compare(0, 6, "Basic ") == 0 && app.access.lockedFor(guesser(req)) == 0) {
        std::string up = base64Decode(h.substr(6));
        size_t colon = up.find(':');
        if (colon != std::string::npos && app.access.basicOk(h, up.substr(colon + 1))) return kUploadMax;
        app.access.failed(guesser(req));                               // counted here too, or this would be a way round the lock
    }
    return 0;
}
static bool handleAccess(App& app, const HttpRequest& req, HttpResponse& res, bool& local) {
    const std::string& p = req.path;
    bool isPost = req.method == "POST", trusted = req.headers.count("x-airproc") > 0;
    local = fromHere(req);
    std::string token = req.cookie(kSessionCookie);
    int role = local ? auth::Access::kEngineer : app.access.sessionRole(token);
    bool authed = role > 0;
    if (!authed) {                                                 // a program giving the password with each request
        std::string h = req.header("authorization");
        if (h.compare(0, 6, "Basic ") == 0 && app.access.lockedFor(guesser(req)) == 0) {
            std::string up = base64Decode(h.substr(6));
            size_t colon = up.find(':');
            if (colon != std::string::npos && app.access.basicOk(h, up.substr(colon + 1))) { authed = true; role = auth::Access::kEngineer; }
            else app.access.failed(guesser(req));
        }
    }
    bool api = p.compare(0, 5, "/api/") == 0;
    if (api) res.headers.push_back({"Cache-Control", "no-store"});

    if (p == "/api/login") {
        if (!isPost || !trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        int wait = app.access.lockedFor(guesser(req));
        if (wait > 0) { res.status = 429; res.body = "{\"ok\":false,\"error\":" + jsonStr("Too many wrong passwords. Try again in " + std::to_string(wait) + " seconds.") + "}"; return true; }
        int who = app.access.role(req.body);
        if (!who) {
            app.access.failed(guesser(req));
            std::fprintf(stderr, "Login refused for %s\n", req.peer.c_str());
            res.body = std::string("{\"ok\":false,\"error\":") + (app.access.passwordSet() ? "\"Wrong password.\"" : "\"No password has been set yet.\"") + "}";
            return true;
        }
        app.access.succeeded(guesser(req));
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
                if (app.access.lockedFor(guesser(req)) > 0) err = "Too many wrong passwords. Wait a minute.";
                else if (!app.access.check(f["current"])) { app.access.failed(guesser(req)); err = "The current password is wrong."; }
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

// Sends a request on to another copy of the program and hands back its
// answer: a station's copy on this computer, or (signed with the group key)
// another server.
static bool forwardTo(const std::string& host, int port, const HttpRequest& rq, const std::string& path, HttpResponse& rs, const std::string& key = std::string(), const std::string& toName = std::string(), const std::string& parentToken = std::string()) {
    // The path was decoded when it arrived and goes out as it is, so it must
    // not hold anything that would end the request line or start a query.
    for (unsigned char c : path) if (c <= 0x20 || c == 0x7F || c == '?' || c == '#' || c == '%') { rs.status = 404; rs.body = "{\"error\":\"not found\"}"; return true; }
    std::string target = path + (rq.query.empty() ? "" : "?" + rq.query);
    std::vector<std::pair<std::string, std::string>> h;
    if (rq.headers.count("x-airproc")) h.push_back({"X-AirProc", "1"});
    if (rq.headers.count("content-type")) h.push_back({"Content-Type", rq.header("content-type")});
    if (!parentToken.empty()) h.push_back({"X-AirProc-Parent", parentToken});
    std::string once;
    if (!key.empty()) once = cluster::signHeaders(key, rq.method, target, rq.body, h, toName, true);
    cluster::Reply r;
    if (!cluster::call(host, port, rq.method, target, h, rq.body, r, 40000)) return false;
    // Only a holder of the group key can sign the answer: anything else at that address is not believed.
    if (!key.empty() && !auth::sameBytes(r.proof, cluster::replyProof(key, once, r.body))) return false;
    rs.status = r.status;
    if (!r.type.empty()) rs.type = r.type;
    if (!r.disposition.empty()) rs.headers.push_back({"Content-Disposition", r.disposition});
    // Without this the page listening to a station, or to another server, lost its place after every
    // request and was sent the newest 0.3 s again each time: audio that repeats and skips.
    if (!r.next.empty()) rs.headers.push_back({"X-Next", r.next});
    rs.body = r.body;
    return true;
}
static std::string urlEncode(const std::string& s) {
    std::string o;
    char b[4];
    for (char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.') o += c;
        else { std::snprintf(b, sizeof b, "%%%02X", static_cast<unsigned char>(c)); o += b; }
    }
    return o;
}

// The list of stations, and adding, naming and removing them.  True when the request was one of these.
static bool handleStations(App& app, const HttpRequest& req, HttpResponse& res) {
    const std::string& p = req.path;
    if (p.compare(0, 13, "/api/stations") != 0) return false;
    bool isPost = req.method == "POST", trusted = req.headers.count("x-airproc") > 0;
    // "where=auto": the server in the group with the fewest stations for its size gets it.
    if (p == "/api/stations/add" && isPost && trusted && !app.child && req.param("where") == "auto") {
        std::shared_ptr<App::Peer> best;
        std::string key;
        int bestIdx = -1;
        {
            std::lock_guard<std::mutex> g(app.clMu);
            size_t mine = 1;
            { std::lock_guard<std::mutex> g2(app.stMu); mine += app.stations.size() + app.guests.size(); }
            double load = double(mine) / App::cores();
            key = app.clKey;
            for (size_t i = 0; i < app.peers.size(); ++i) {
                const auto& pr = app.peers[i];
                double l = double(pr->stations.size()) / std::max(1, pr->cores);
                if (pr->alive && l < load - 1e-9) { load = l; best = pr; bestIdx = int(i); }
            }
        }
        if (best) {
            HttpRequest fwd = req;
            fwd.query = "name=" + urlEncode(req.param("name"));
            if (!forwardTo(best->host, best->port, fwd, "/c/api/stations/add", res, key, best->name)) { res.status = 200; res.body = "{\"ok\":false,\"error\":" + jsonStr("The server \"" + best->name + "\" did not answer.") + "}"; }
            else if (res.body.size() > 1 && res.body.back() == '}') res.body = res.body.substr(0, res.body.size() - 1) + ",\"server\":" + std::to_string(bestIdx) + "}";
            return true;
        }
    }
    std::lock_guard<std::mutex> g(app.stMu);
    std::string err;
    if (p != "/api/stations") {
        if (app.child) err = "Stations are added on the first station's page.";
        else if (!isPost || !trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        else if (p == "/api/stations/add") {
            std::string name = App::stationName(req.param("name"));
            int id = 2;
            for (bool taken = true; taken && id <= 16; ) { taken = false; for (const App::Station& st : app.stations) if (st.id == id) { taken = true; ++id; break; } }
            std::error_code ec;
            while (id <= 16 && std::filesystem::exists(std::filesystem::path(app.stationDir(id)), ec)) ++id;      // never pick up a removed station's settings
            if (name.empty()) err = "Give the station a name.";
            else if (id > 16) err = "That is as many stations as one computer can run here.";
            else {
                App::Station st; st.id = id; st.name = name;
                app.stations.push_back(std::move(st));
                app.startStation(app.stations.back());
                app.saveStations();
                app.events.add(0, "Station added: " + name);
                res.body = "{\"ok\":true,\"id\":" + std::to_string(id) + "}";
                return true;
            }
        } else if (p == "/api/stations/rename") {
            int id = std::atoi(req.param("id").c_str());
            std::string name = App::stationName(req.param("name"));
            if (name.empty()) err = "Give the station a name.";
            else if (id >= App::kGuestBase) err = "That station belongs to another server. Name it there.";
            else if (id == 1) app.firstName = name;
            else { bool hit = false; for (App::Station& st : app.stations) if (st.id == id) { st.name = name; hit = true; } if (!hit) err = "No such station."; }
            if (err.empty()) app.saveStations();
        } else if (p == "/api/stations/remove") {
            int id = std::atoi(req.param("id").c_str());
            bool hit = false;
            for (size_t i = 0; i < app.stations.size(); ++i)
                if (app.stations[i].id == id) {
                    app.events.add(0, "Station removed: " + app.stations[i].name);
                    app.stations.erase(app.stations.begin() + long(i));          // stops its copy; its settings folder is left where it is
                    hit = true;
                    break;
                }
            if (id >= App::kGuestBase) err = "That station belongs to another server and is only here while that server is away.";
            else if (!hit) err = "No such station."; else app.saveStations();
        } else err = "not found";
        if (!err.empty()) { res.body = "{\"ok\":false,\"error\":" + jsonStr(err) + "}"; return true; }
    }
    std::string o = "{\"ok\":true,\"child\":" + std::string(app.child ? "true" : "false") + ",\"stations\":[{\"id\":1,\"name\":" + jsonStr(app.firstName) + ",\"running\":true}";
    for (App::Station& st : app.stations)
        o += ",{\"id\":" + std::to_string(st.id) + ",\"name\":" + jsonStr(st.name) + ",\"running\":" + (st.proc && st.proc->alive() ? "true" : "false") + "}";
    for (App::Guest& gs : app.guests)
        o += ",{\"id\":" + std::to_string(App::kGuestBase + 1 + gs.slot) + ",\"name\":" + jsonStr(gs.name) + ",\"running\":" + (gs.proc && gs.proc->alive() ? "true" : "false") + ",\"from\":" + jsonStr(gs.homeName) + "}";
    res.body = o + "]}";
    return true;
}

// Reads the stations out of one of our own lists.
static std::vector<App::RemoteStation> parseStations(const std::string& j) {
    std::vector<App::RemoteStation> v;
    size_t at = j.find("\"stations\":[");
    while (at != std::string::npos && (at = j.find("{\"id\":", at)) != std::string::npos && v.size() < 64) {
        size_t next = j.find("{\"id\":", at + 1);
        std::string one = j.substr(at, next == std::string::npos ? std::string::npos : next - at);
        App::RemoteStation rs;
        rs.id = std::atoi(cluster::jsonField(one, "id").c_str());
        rs.name = App::stationName(cluster::jsonField(one, "name"));
        rs.running = cluster::jsonField(one, "running") == "true";
        rs.from = App::stationName(cluster::jsonField(one, "from"));
        if (rs.id >= 1) v.push_back(rs);
        at = next;
    }
    return v;
}

// What the servers of a group ask each other.  Only reached by a request signed with the group key.
static void handlePeer(App& app, const HttpRequest& req, HttpResponse& res) {
    if (req.path == "/cluster/hello") {
        std::string name;
        { std::lock_guard<std::mutex> g(app.clMu); name = app.clName; }
        HttpRequest list = req;
        list.path = "/api/stations";
        list.method = "GET";
        handleStations(app, list, res);
        if (res.body.size() > 1) res.body = res.body.substr(0, res.body.size() - 1) + ",\"server\":" + jsonStr(name) + ",\"cores\":" + std::to_string(App::cores()) + "}";
    } else if (req.path == "/cluster/copy") {
        int id = std::atoi(req.param("id").c_str());
        std::string key, name;
        { std::lock_guard<std::mutex> g(app.clMu); key = app.clKey; name = app.clName; }
        bool mine = id == 1;
        { std::lock_guard<std::mutex> g(app.stMu); for (const App::Station& st : app.stations) if (st.id == id) mine = true; }
        cluster::Files files;
        if (!mine || !app.copyOf(id, name, files)) { res.status = 404; res.body = "{\"error\":\"no such station\"}"; return; }
        res.type = "application/octet-stream";
        res.body = cluster::seal(key, cluster::pack(files));
    } else { res.status = 404; res.body = "{\"error\":\"not found\"}"; }
}

// The group: which servers are in it, and what happens when one stops answering.
static bool handleCluster(App& app, const HttpRequest& req, HttpResponse& res) {
    if (req.path != "/api/cluster") return false;
    if (app.child) { res.body = "{\"ok\":false,\"error\":\"Servers are set up on the first station's page.\"}"; return true; }
    bool isPost = req.method == "POST", trusted = req.headers.count("x-airproc") > 0;
    std::string err, made;
    size_t mine = 1;
    { std::lock_guard<std::mutex> g(app.stMu); mine += app.stations.size() + app.guests.size(); }
    std::lock_guard<std::mutex> g(app.clMu);
    if (isPost) {
        if (!trusted) { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; return true; }
        std::map<std::string, std::string> f;
        std::istringstream in(req.body);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            size_t eq = line.find('=');
            if (eq != std::string::npos) f[line.substr(0, eq)] = line.substr(eq + 1);
        }
        std::vector<std::shared_ptr<App::Peer>> next;
        if (f.count("peers")) {
            std::istringstream ps(f["peers"]);
            std::string a;
            while (std::getline(ps, a, ',')) {
                while (!a.empty() && a[0] == ' ') a.erase(0, 1);
                while (!a.empty() && a.back() == ' ') a.pop_back();
                if (a.compare(0, 7, "http://") == 0) a.erase(0, 7);
                while (!a.empty() && a.back() == '/') a.pop_back();
                if (a.empty()) continue;
                auto np = app.makePeer(a);
                if (!np) { err = "\"" + a + "\" is not an address. Write it as 192.168.0.20:8740."; break; }
                if (next.size() >= 15) { err = "That is more servers than one group can hold."; break; }
                bool dup = false;
                for (auto& o : next) if (o->addr == np->addr) dup = true;
                if (dup) continue;
                for (auto& o : app.peers) if (o->addr == np->addr) np = o;       // keep what is known of it
                next.push_back(np);
            }
        }
        if (err.empty() && f.count("key") && !f["key"].empty()) {
            const std::string& k = f["key"];
            bool plain = true;
            for (char c : k) if (static_cast<unsigned char>(c) <= 32 || static_cast<unsigned char>(c) > 126) plain = false;
            if (k.size() < 16 || k.size() > 128 || !plain) err = "The group key needs 16 to 128 characters, without spaces.";
        }
        if (err.empty() && f.count("name") && App::stationName(f["name"]).empty()) err = "Give this server a name.";
        if (err.empty() && f.count("witness") && !f["witness"].empty()) { std::string h; int pt; if (!cluster::splitAddr(f["witness"], h, pt) || f["witness"].find(':') == std::string::npos) err = "Write the address to check as 192.168.0.1:80."; }
        if (err.empty()) {
            if (f.count("name")) app.clName = App::stationName(f["name"]);
            if (f.count("key") && !f["key"].empty()) app.clKey = f["key"];
            if (f["newkey"] == "1") { app.clKey = made = auth::hex(auth::randomBytes(20)); }
            if (f.count("peers")) app.peers = next;
            if (f.count("failover")) app.clFailover = f["failover"] == "1";
            if (f.count("failAfter")) app.clFailAfter = std::max(5, std::min(600, std::atoi(f["failAfter"].c_str())));
            if (f.count("witness")) app.clWitness = f["witness"];
            app.saveCluster();
        }
    }
    auto now = std::chrono::steady_clock::now();
    std::string o = std::string("{\"ok\":") + (err.empty() ? "true" : "false") + (err.empty() ? "" : ",\"error\":" + jsonStr(err)) + (made.empty() ? "" : ",\"newKey\":" + jsonStr(made)) +
                    ",\"name\":" + jsonStr(app.clName) + ",\"keySet\":" + (app.clKey.empty() ? "false" : "true") + ",\"network\":" + (app.fixedBind || app.access.network() ? "true" : "false") +
                    ",\"failover\":" + (app.clFailover ? "true" : "false") + ",\"failAfter\":" + std::to_string(app.clFailAfter) + ",\"witness\":" + jsonStr(app.clWitness) +
                    ",\"problem\":" + jsonStr(app.clProblem) + ",\"stations\":" + std::to_string(mine) + ",\"cores\":" + std::to_string(App::cores()) + ",\"peers\":[";
    for (size_t i = 0; i < app.peers.size(); ++i) {
        const App::Peer& pr = *app.peers[i];
        o += std::string(i ? "," : "") + "{\"addr\":" + jsonStr(pr.addr) + ",\"name\":" + jsonStr(pr.name) + ",\"alive\":" + (pr.alive ? "true" : "false") + ",\"error\":" + jsonStr(pr.error) +
             ",\"cores\":" + std::to_string(pr.cores) + ",\"quiet\":" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(now - pr.lastOk).count()) + ",\"copies\":" + std::to_string(pr.copyHash.size()) + ",\"stations\":[";
        for (size_t k = 0; k < pr.stations.size(); ++k) {
            const App::RemoteStation& rs = pr.stations[k];
            o += std::string(k ? "," : "") + "{\"id\":" + std::to_string(rs.id) + ",\"name\":" + jsonStr(rs.name) + ",\"running\":" + (rs.running && pr.alive ? "true" : "false") + (rs.from.empty() ? "" : ",\"from\":" + jsonStr(rs.from)) + "}";
        }
        o += "]}";
    }
    res.body = o + "]}";
    return true;
}

// The tuning assistant's request, sent by the curl program (as alerts and
// now-playing are).  The key and the question go to curl in files only this
// account can read, never on its command line, and the files are removed
// afterwards.
static bool writePrivate(const std::string& path, const std::string& data) {
#ifdef _WIN32
    std::ofstream o(path, std::ios::binary | std::ios::trunc);
    o << data;
    return bool(o);
#else
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < data.size()) { ssize_t n = ::write(fd, data.data() + done, data.size() - done); if (n <= 0) break; done += size_t(n); }
    ::close(fd);
    return done == data.size();
#endif
}
static std::string curlQuoted(const std::string& s) {
    std::string o = "\"";
    for (char c : s) { if (c == '\\' || c == '"') o += '\\'; if (c != '\n' && c != '\r') o += c; }
    return o + "\"";
}
static void assistRun(App& app, int job, assist::Config cfg, std::string key, std::string body, Params base) {
    const bool claude = cfg.provider == "claude";
    std::string url = cfg.url;
    while (!url.empty() && url.back() == '/') url.pop_back();
    const std::string stem = app.dataDir + "/assist-" + std::to_string(job), bodyFile = stem + ".json", cfgFile = stem + ".curl";
    std::string conf = "url = " + curlQuoted(claude ? "https://api.anthropic.com/v1/messages" : url + "/api/chat") + "\n"
                       "header = \"content-type: application/json\"\n"
                       "data-binary = " + curlQuoted("@" + bodyFile) + "\n";
    if (claude) {
        conf += "header = " + curlQuoted("x-api-key: " + key) + "\nheader = \"anthropic-version: 2026-10-21\"\n";
        if (assist::hasFallback(assist::modelOf(cfg))) conf += "header = \"anthropic-beta: server-side-fallback-2026-07-01\"\n";
    }
    assist::Answer a;
    std::string out;
    if (!writePrivate(bodyFile, body) || !writePrivate(cfgFile, conf)) a.error = "The request could not be written to the settings folder.";
    else {
        PipedChild c;
        if (!c.start({"curl", "-s", "-S", "-m", "240", "--proto", "=http,https", "--proto-redir", "=http,https", "-H", "Sec-Fetch-Site: cross-site", "-A", "AirProc", "-w", "\n%{http_code}", "-K", cfgFile}, PipedChild::kRead))
            a.error = "The curl program could not be started.";
        else {
            char buf[8192];
            for (;;) {
                long got = c.read(buf, sizeof buf, 250000);
                if (got <= 0) break;
                if (out.size() < 4000000) out.append(buf, size_t(got));
            }
            int code = c.wait(2000), status = 0;
            size_t nl = out.rfind('\n');
            if (nl != std::string::npos) { status = std::atoi(out.c_str() + nl + 1); out.resize(nl); }
            if (code == 6) a.error = "The server's name was not found. Is this computer on the internet?";
            else if (code == 7) a.error = claude ? "Could not connect to the service." : "Could not connect to the Ollama server at that address.";
            else if (code == 28) a.error = "No answer in time. Try again.";
            else if (code == 35 || code == 60) a.error = "The server's https certificate was not accepted.";
            else if (code != 0 && out.empty()) a.error = "The request could not be sent (curl error " + std::to_string(code) + ").";
            else {
                std::string text, model, err;
                bool ok = claude ? assist::readClaude(out, status, text, model, err) : assist::readOllama(out, status, text, model, err);
                if (!ok) a.error = err;
                else { a = assist::vet(base, text); a.model = model.empty() ? assist::modelOf(cfg) : model; }
            }
        }
    }
    std::remove(bodyFile.c_str());
    std::remove(cfgFile.c_str());
    std::lock_guard<std::mutex> g(app.assistMu);
    if (app.assistJob == job) { app.assistResult = assist::json(a); app.assistBusy = false; }
}

// peer: the request came from another server of the group, signed; it is taken as an engineer's.
static void handle(App& app, const HttpRequest& req, HttpResponse& res, bool peer = false) {
    const std::string& p = req.path;
    bool local = false;
    if (peer) {
        res.headers.push_back({"Cache-Control", "no-store"});
        if (p.compare(0, 9, "/cluster/") == 0) { handlePeer(app, req, res); return; }
        if (p.compare(0, 5, "/api/") != 0 || p == "/api/access" || p == "/api/login" || p == "/api/logout" || p == "/api/cluster") { res.status = 404; res.body = "{\"error\":\"not found\"}"; return; }
    } else if (handleAccess(app, req, res, local)) return;
    if (p.compare(0, 5, "/api/") != 0) { serveStatic(app, p, res); return; }
    if (handleStations(app, req, res)) return;
    if (handleCluster(app, req, res)) return;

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
             ",\"rt\":" + jsonStr(app.base.rdsRt) + ",\"nowPlaying\":" + jsonStr(app.nowPlaying) +
             ",\"tp\":" + (app.base.station.rdsTp ? "1" : "0") + ",\"ta\":" + (app.base.station.rdsTa ? "1" : "0") + ",\"ms\":" + (app.base.station.rdsMusic ? "1" : "0") +
             ",\"rtplus\":" + (app.base.station.rdsRtPlus ? "1" : "0") + ",\"af\":" + jsonStr(app.base.station.rdsAf) + "},\"station\":{\"tone\":" + std::to_string(app.base.station.tone) + ",\"delayFm\":" + num(app.base.station.delayMs[0]) +
             ",\"delayDab\":" + num(app.base.station.delayMs[1]) + ",\"delayStream\":" + num(app.base.station.delayMs[2]) + ",\"cueGain\":" + num(app.base.station.cueGainDb) + "},\"input\":" + jsonStr(S ? S->router.status().onAir : std::string()) +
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
            o += std::string("],\"off\":") + (app.chainOff[k] ? "true" : "false") + ",\"loudM\":" + num(m.loudM[k]) + ",\"loudS\":" + num(m.loudS[k]) + ",\"tp\":" + num(toDb(m.truePeak[k])) + ",\"trim\":" + num(m.trimDb[k]) +
                 ",\"speech\":" + (m.speech[k] ? "true" : "false") + ",\"speechProb\":" + num(m.speechProb[k]) + "}";
        }
        o += "},\"clip\":" + num(100 * m.clipFraction) + ",\"cclip\":" + num(100 * m.compositeClipFraction) +
             ",\"stream\":" + num(toDb(m.streamPeak)) + ",\"dab\":" + num(toDb(m.dabPeak)) + ",\"mon\":" + num(toDb(m.monPeak)) + ",\"tone\":" + std::to_string(app.base.station.tone) + ",\"mpx\":" + num(100 * m.mpxPeak) + ",\"mpxPower\":" + num(m.mpxPowerDbr) + ",\"mpxPowerRed\":" + num(m.mpxPowerRedDb) + ",\"audible\":" + num(m.fmAudibleShare) + ",\"adapt\":" + num(m.fmAdaptDb) + (app.base.clipAdapt.enabled ? ",\"adaptOn\":true" : ",\"adaptOn\":false") +
             ",\"expander\":[" + num(m.expanderDb[0]) + "," + num(m.expanderDb[1]) + "," + num(m.expanderDb[2]) + "],\"declip\":" + num(m.declipPct) + ",\"hfLimit\":" + num(m.hfLimitDb) + ",\"bassClip\":" + num(100 * m.bassClipFraction) +
             ",\"corr\":[" + num(m.corr[0]) + "," + num(m.corr[1]) + "," + num(m.corr[2]) + "],\"side\":[" + num(m.sideDb[0]) + "," + num(m.sideDb[1]) + "," + num(m.sideDb[2]) + "]" + ",\"cpu\":" + num(cpu) +
             ",\"xruns\":" + std::to_string(S ? S->io.xruns() + S->netXruns() : 0) + ",\"io\":" + jsonStr(S ? S->io.stats() : "") + "}";
        res.body = o;
    } else if (p == "/api/audio") {
        std::string s = req.param("src");
        int src = s == "in" ? Engine::kInput : s == "stream" ? Engine::kStream : s == "dab" ? Engine::kDab : Engine::kFm;
        if (s == "in-dab") src = Engine::kInDab;            // the unprocessed input of that chain, for Hold to compare
        else if (s == "in-stream") src = Engine::kInStream;
        else if (s == "micmix") src = Engine::kMicMix;
        else if (s.size() == 4 && s.compare(0, 3, "mic") == 0 && s[3] >= '1' && s[3] <= '4') src = Engine::kMic1 + (s[3] - '1');
        else if (s.size() == 6 && s.compare(0, 5, "micin") == 0 && s[5] >= '1' && s[5] <= '4') src = Engine::kMicIn1 + (s[5] - '1');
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
                 ",\"silentFor\":" + num(r.silentFor) + ",\"failed\":" + (r.failed ? "true" : "false") + ",\"onAir\":" + (r.onAir ? "true" : "false") +
                 ",\"fix\":{\"trim\":" + num(r.fix.trimDb) + ",\"balance\":" + num(r.fix.balanceDb) + ",\"channels\":" + std::to_string(r.fix.channels) +
                 ",\"invL\":" + (r.fix.invL ? "true" : "false") + ",\"invR\":" + (r.fix.invR ? "true" : "false") + "}}";
        }
        o += "],\"backup\":{\"files\":" + std::to_string(st.backupFiles) + ",\"track\":" + jsonStr(st.backupTrack) +
             ",\"failed\":" + (st.backupFailed ? "true" : "false") + ",\"problem\":" + jsonStr(st.backupProblem) + "},\"outputs\":[";
        {
            std::vector<AudioIo::OutInfo> outs = S->io.outputs();
            for (size_t i = 0; i < outs.size(); ++i)
                o += std::string(i ? "," : "") + "{\"device\":" + jsonStr(outs[i].device) + ",\"source\":" + jsonStr(outs[i].source) + ",\"peak\":" + num(toDb(float(outs[i].peak))) +
                     ",\"xruns\":" + std::to_string(outs[i].xruns) + ",\"rate\":" + std::to_string(outs[i].nativeRate) + ",\"open\":" + (outs[i].open ? "true" : "false") +
                     ",\"follows\":" + (outs[i].follows ? "true" : "false") + ",\"ppm\":" + num(outs[i].ppm) + ",\"heldMs\":" + num(outs[i].heldMs) + "}";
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
            o += std::string(o.back() == '[' ? "" : ",") + "{\"name\":" + jsonStr(n.name) + ",\"format\":" + jsonStr(n.state) + ",\"packets\":0,\"lost\":0,\"slips\":" + std::to_string(n.slips) + ",\"ppm\":" + num(n.ppm) + ",\"bufMs\":" + num(n.heldMs) + ",\"web\":true,\"restarts\":" +
                 std::to_string(n.restarts) + ",\"receiving\":" + (n.receiving ? "true" : "false") + "}";
        }
        for (size_t i = 0; i < S->netIns.size(); ++i) {
            RtpReceiver::Info n = S->netIns[i]->info();
            o += std::string(o.back() == '[' ? "" : ",") + "{\"name\":" + jsonStr(n.name) + ",\"format\":" + jsonStr(n.format) + ",\"packets\":" + std::to_string(n.packets) +
                 ",\"lost\":" + std::to_string(n.lost) + ",\"slips\":" + std::to_string(n.slips) + ",\"ppm\":" + num(n.ppm) + ",\"bufMs\":" + num(n.bufMs) + ",\"receiving\":" + (n.receiving ? "true" : "false") + "}";
        }
        o += "],\"cards\":[";
        for (size_t i = 0; i < S->io.captures(); ++i) {
            AudioIo::InInfo c = S->io.captureInfo(i);
            o += std::string(i ? "," : "") + "{\"name\":" + jsonStr(S->io.captureName(i)) + ",\"open\":" + (c.open ? "true" : "false") + ",\"slips\":" + std::to_string(c.xruns) +
                 ",\"ppm\":" + num(c.ppm) + ",\"heldMs\":" + num(c.heldMs) + "}";
        }
        o += "],\"settings\":{\"silenceDb\":" + num(st.settings.silenceDb) + ",\"silenceSecs\":" + num(st.settings.silenceSecs) +
             ",\"returnSecs\":" + num(st.settings.returnSecs) + ",\"force\":" + std::to_string(st.settings.force) + "},\"routes\":[";
        {
            double cpu = 0;
            BlockMeters bm = app.engine->meters(cpu);
            static const char* ids[3] = {"fm", "dab", "stream"};
            for (int k = 0; k < 3; ++k)
                o += std::string(k ? "," : "") + "{\"chain\":\"" + ids[k] + "\",\"set\":" + std::to_string(st.settings.chainSrc[k]) + ",\"now\":" + std::to_string(st.chainNow[k]) +
                     ",\"level\":" + num(toDb(bm.chainInPeak[k])) + ",\"agc\":" + num(bm.chainAgcDb[k]) + ",\"off\":" + (app.chainOff[k] ? "true" : "false") + "}";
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
            int in = s == "stream" ? Engine::kInStream : s == "dab" ? Engine::kInDab : Engine::kInput;
            res.body = "{\"in\":" + insight::audioSpectrumJson(app.engine->recent(in, 2)) + ",\"out\":" + insight::audioSpectrumJson(app.engine->recent(src, 2)) + "}";
        }
    } else if (p == "/api/about") {
        // What this copy is, for the About page.  No paths, no addresses.
#if defined(_WIN32)
        const char* os = "Windows";
#elif defined(__APPLE__)
        const char* os = "macOS";
#elif defined(__linux__)
        const char* os = "Linux";
#else
        const char* os = "Unix";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
        const char* arch = "ARM64";
#elif defined(__x86_64__) || defined(_M_X64)
        const char* arch = "x86-64";
#else
        const char* arch = "";
#endif
        res.body = std::string("{\"version\":") + jsonStr(AIRPROC_VERSION) + ",\"commit\":" + jsonStr(AIRPROC_COMMIT) + ",\"built\":" + jsonStr(__DATE__) +
                   ",\"platform\":" + jsonStr(std::string(os) + (*arch ? std::string(" ") + arch : std::string())) + ",\"cores\":" + std::to_string(App::cores()) +
                   ",\"uptime\":" + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - kStarted).count()) +
                   ",\"ffmpeg\":" + (app.ffmpegOk ? "true" : "false") + ",\"source\":" + jsonStr(AIRPROC_SOURCE_URL) + "}";
    } else if (p == "/api/events") {
        res.body = "{\"now\":" + std::to_string(static_cast<long long>(std::time(nullptr))) + ",\"events\":" + app.events.json() + "}";
    } else if (p == "/api/assist" && !isPost) {
        std::string key;
        bool have = app.secrets.get("assist-key", key) && !key.empty();
        std::lock_guard<std::mutex> g(app.assistMu);
        res.body = "{\"provider\":" + jsonStr(app.assistCfg.provider) + ",\"model\":" + jsonStr(app.assistCfg.model) + ",\"url\":" + jsonStr(app.assistCfg.url) +
                   ",\"keySet\":" + (have ? "true" : "false") + ",\"claudeModel\":" + jsonStr(assist::kClaudeModel) + ",\"ollamaModel\":" + jsonStr(assist::kOllamaModel) + "}";
    } else if (p == "/api/assist/answer" && !isPost) {
        std::lock_guard<std::mutex> g(app.assistMu);
        if (std::atoi(req.param("job").c_str()) != app.assistJob) res.body = "{\"ok\":false,\"error\":\"That question was replaced by a newer one.\"}";
        else res.body = app.assistBusy ? "{\"pending\":true}" : app.assistResult;
    } else if (p == "/api/alerts" && !isPost) {
        insight::AlertConfig c = app.events.config();
        res.body = "{\"url\":" + jsonStr(c.url) + ",\"level\":" + std::to_string(c.minLevel) + "}";
    } else if (p == "/api/nowplaying") {
        // For playout systems: /api/nowplaying?artist=..&title=..  or  ?text=..
        // Empty values put the station's own radiotext back.
        // A browser says when a request was started by a page on another site: that is never a playout system.
        if (req.header("sec-fetch-site") == "cross-site") { res.status = 403; res.body = "{\"error\":\"not allowed\"}"; }
        else {
            std::string text = req.field("text"), artist = req.field("artist"), title = req.field("title");
            if (text.empty()) text = artist.empty() ? title : (title.empty() ? artist : artist + " - " + title);
            for (char& c : text) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) c = ' ';      // no line ends or control bytes on air or in a stream title
            std::lock_guard<std::mutex> g(app.mu);
            app.nowPlaying = text.substr(0, 64);
            app.pushAndSave();
            res.body = "{\"ok\":true,\"radiotext\":" + jsonStr(app.nowPlaying.empty() ? app.base.rdsRt : app.nowPlaying) + "}";
        }
    } else if (p == "/api/playout" && !isPost) {
        std::lock_guard<std::mutex> g(app.mu);
        res.body = "{\"kind\":" + jsonStr(app.playout.kind) + ",\"url\":" + jsonStr(app.playout.url) + ",\"station\":" + jsonStr(app.playout.station) +
                   ",\"text\":" + jsonStr(app.playoutText) + ",\"error\":" + jsonStr(app.playoutErr) +
                   ",\"age\":" + std::to_string(app.playoutAt ? long(std::time(nullptr) - app.playoutAt) : -1L) + "}";
    } else if (p == "/api/playout" && !trusted) {
        res.status = 403;
        res.body = "{\"error\":\"not allowed\"}";
    } else if (p == "/api/playout") {
        // Body: kind= (off, azuracast, libretime, icecast, text), url=, station=
        App::PlayoutSource s;
        s.load(req.body);
        std::string err;
        if (s.kind != "off" && !playout::known(s.kind)) err = "unknown system";
        else if (s.kind != "off") {
            if (s.url.compare(0, 7, "http://") != 0 && s.url.compare(0, 8, "https://") != 0) err = "the address must start with http:// or https://";
            else if (s.url.size() > 300 || s.station.size() > 100) err = "the address is too long";
            else if (s.kind == "azuracast" && s.station.empty()) err = "give the station's short name (it is in the address of the station's public page)";
            for (unsigned char c : s.url + s.station) if (c <= 0x20 || c == 0x7F) err = "the address and the station name cannot contain spaces";
        }
        if (!err.empty()) { res.status = 400; res.body = "{\"ok\":false,\"error\":" + jsonStr(err) + "}"; }
        else {
            std::lock_guard<std::mutex> g(app.mu);
            if (s.kind != app.playout.kind || s.url != app.playout.url || s.station != app.playout.station) {
                app.events.add(0, s.kind == "off" ? "Now playing is no longer read from the playout system" : "Now playing is now read from " + playout::forLog(playout::address(s.kind, s.url, s.station)));
                app.playout = s;
                app.playoutText.clear(); app.playoutErr.clear(); app.playoutAt = 0;
                writeFileAtomic(app.dataDir + "/playout.txt", s.dump());
            }
            res.body = "{\"ok\":true}";
        }
    } else if (p == "/api/schedule" && !isPost) {
        std::lock_guard<std::mutex> g(app.mu);
        res.body = app.schedJson();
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
        o += "],\"mics\":[";
        for (int i = 0; i < 4; ++i) {
            int pick = 0;
            std::string spec;
            label.clear();
            if (micEntry(app.io.mic[i], pick, spec) && !checkInput(spec, label, err)) label = spec;
            o += std::string(i ? "," : "") + "{\"spec\":" + jsonStr(spec) + ",\"pick\":" + jsonStr(pick == 1 ? "R" : pick == 2 ? "LR" : "L") + ",\"label\":" + jsonStr(label) + "}";
        }
        o += "],\"route\":{\"fm\":" + jsonStr(app.io.route[0]) + ",\"dab\":" + jsonStr(app.io.route[1]) + ",\"stream\":" + jsonStr(app.io.route[2]) + "}";
        o += ",\"backup\":" + jsonStr(app.io.backupDir) + ",\"netInterface\":" + jsonStr(app.io.netIface) + ",\"netTtl\":" + std::to_string(app.io.netTtl) + ",\"netBuffer\":" + std::to_string(app.io.netBufferMs) + ",\"micFast\":" + std::to_string(app.io.micFast) + ",\"uecpPort\":" + std::to_string(app.io.uecpPort) + ",\"uecpFrom\":" + jsonStr(app.io.uecpFrom) + ",\"interfaces\":[" + [] { std::string j; for (const netaudio::Iface& f : netaudio::interfaces()) j += std::string(j.empty() ? "" : ",") + "{\"name\":" + jsonStr(f.name) + ",\"addr\":" + jsonStr(f.addr) + "}"; return j; }() + "]" +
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
    } else if (p == "/api/mic/schema") {
        static const MicParams fresh;
        static const MicBankParams freshBank;
        std::string o = "{\"count\":" + std::to_string(kMics) + ",\"latencyMs\":" + num(app.engine->micLatency() / 48.0) + ",\"mic\":[";
        bool first = true;
        for (const MicDef& d : micDefs()) {
            o += std::string(first ? "" : ",") + "{\"key\":" + jsonStr(d.key) + ",\"label\":" + jsonStr(d.label) + ",\"group\":" + jsonStr(d.group) + ",\"unit\":" + jsonStr(d.unit) +
                 ",\"min\":" + num(d.min) + ",\"max\":" + num(d.max) + ",\"step\":" + num(d.step) + ",\"def\":" + num(d.get(fresh)) +
                 ",\"bool\":" + (d.isBool ? "true" : "false") + ",\"sound\":" + (d.inPreset ? "true" : "false") + ",\"choices\":[";
            for (size_t i = 0; i < d.choices.size(); ++i) o += (i ? "," : "") + jsonStr(d.choices[i]);
            o += "]}";
            first = false;
        }
        o += "],\"shared\":[";
        first = true;
        for (const MicSharedDef& d : micSharedDefs()) {
            o += std::string(first ? "" : ",") + "{\"key\":" + jsonStr(d.key) + ",\"label\":" + jsonStr(d.label) + ",\"unit\":" + jsonStr(d.unit) + ",\"min\":" + num(d.min) +
                 ",\"max\":" + num(d.max) + ",\"step\":" + num(d.step) + ",\"def\":" + num(d.get(freshBank)) + ",\"bool\":" + (d.isBool ? "true" : "false") + "}";
            first = false;
        }
        res.body = o + "]}";
    } else if (p == "/api/mic/state") {
        std::lock_guard<std::mutex> g(app.mu);
        std::string o = "{\"mics\":[";
        for (int i = 0; i < kMics; ++i) {
            o += std::string(i ? "," : "") + "{\"name\":" + jsonStr(app.mics.name[i]) + ",\"preset\":" + jsonStr(app.micPreset[i]) + ",\"modified\":" + (app.micTouched[i] ? "true" : "false");
            std::string in;
            bool ok = false, connected = false;
            if (S && S->micSrc[i] >= 0) { const Session::MicSrc& ms = S->micSrcs[size_t(S->micSrc[i])]; in = ms.label; ok = ms.ok; connected = true; }
            o += ",\"input\":" + jsonStr(in) + ",\"connected\":" + (connected ? "true" : "false") + ",\"inputOk\":" + (ok ? "true" : "false") + ",\"params\":{";
            bool first = true;
            for (const MicDef& d : micDefs()) { o += (first ? "" : ",") + jsonStr(d.key) + ":" + num(d.get(app.mics.mic[i])); first = false; }
            o += "}}";
        }
        o += "],\"shared\":{";
        bool first = true;
        for (const MicSharedDef& d : micSharedDefs()) { o += (first ? "" : ",") + jsonStr(d.key) + ":" + num(d.get(app.mics)); first = false; }
        o += "},\"factory\":[";
        first = true;
        for (const auto& f : micFactoryPresets()) { o += (first ? "" : ",") + jsonStr(f.first); first = false; }
        o += "],\"presets\":[";
        first = true;
        for (const std::string& n : App::listFiles(app.micPresetDir(), ".voice")) { o += (first ? "" : ",") + jsonStr(n); first = false; }
        o += "],\"sessions\":[";
        first = true;
        for (const std::string& n : App::listFiles(app.micSessionDir(), ".session")) { o += (first ? "" : ",") + jsonStr(n); first = false; }
        res.body = o + "]}";
    } else if (p == "/api/mic/meters") {
        MicBankMeters m = app.engine->micMeters();
        std::string o = "{\"mics\":[";
        for (int i = 0; i < kMics; ++i) {
            const MicMeters& a = m.mic[i];
            o += std::string(i ? "," : "") + "{\"in\":" + num(toDb(a.inPeak)) + ",\"out\":" + num(toDb(a.outPeak)) + ",\"deess\":" + num(a.deessGr) + ",\"deessHz\":" + num(a.deessHz) +
                 ",\"lev\":" + num(a.levGainDb) + ",\"lim\":" + num(a.limGr) + ",\"duck\":" + num(a.duckDb) + ",\"gate\":[";
            for (int b = 0; b < kMicBands; ++b) o += (b ? "," : "") + num(a.gateGr[b]);
            o += "],\"comp\":[";
            for (int b = 0; b < kMicBands; ++b) o += (b ? "," : "") + num(a.compGr[b]);
            o += "]}";
        }
        // How late a microphone comes out: the chain itself, and when the low-delay path is running the sound card's two buffers.
        o += "],\"delay\":{\"chainMs\":" + num(app.engine->micLatency() / 48.0) + ",\"mixMs\":" + num(app.engine->micMixLatency() / 48.0);
        if (S) {
            AudioIo::FastInfo f = S->io.fastInfo();
            o += std::string(",\"wanted\":") + (S->cfg.micFast > 0 ? "true" : "false") + ",\"running\":" + (S->fastOn && f.open ? "true" : "false") + ",\"asked\":" + std::to_string(S->cfg.micFast) +
                 ",\"inFrames\":" + std::to_string(f.inPeriod) + ",\"outFrames\":" + std::to_string(f.outPeriod) + ",\"inRate\":" + std::to_string(f.inRate) + ",\"outRate\":" + std::to_string(f.outRate) +
                 ",\"capture\":" + jsonStr(f.capture) + ",\"playback\":" + jsonStr(f.playback) + ",\"why\":" + jsonStr(S->fastWhy) + ",\"slips\":" + std::to_string(S->fast ? S->fast->slips() : 0);
        }
        res.body = o + "},\"mix\":" + num(toDb(m.mixPeak)) + ",\"mixLim\":" + num(m.mixLimGr) + "}";
    } else if (p == "/api/mic/preset/export") {
        // Download a voice preset, or what microphone ?mic= is using now.
        std::string name = cleanName(req.param("name")), text;
        int mic = std::atoi(req.param("mic").c_str());
        std::lock_guard<std::mutex> g(app.mu);
        if (name.empty() && mic >= 1 && mic <= kMics) { name = app.mics.name[mic - 1].empty() ? "microphone " + std::to_string(mic) : cleanName(app.mics.name[mic - 1]); text = dumpMicPreset(app.mics.mic[mic - 1]); }
        else if (name.empty() || !readFile(app.micPresetDir() + "/" + name + ".voice", text)) { res.status = 404; res.body = "{\"error\":\"no such preset\"}"; return; }
        std::string file;
        for (char ch : name) file += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_') ? ch : '_';
        res.type = "text/plain; charset=utf-8";
        res.headers.push_back({"Content-Disposition", "attachment; filename=\"" + file + ".voice\""});
        res.body = "# AirProc voice preset: " + name + "\n" + text;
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
        for (int i = 0; i < 4; ++i) if (!next.micGiven[i]) next.mic[i] = app.io.mic[i];      // an older page does not send them: they stay
        if (!next.uecpGiven) next.uecpPort = app.io.uecpPort;
        if (!next.uecpFromGiven) next.uecpFrom = app.io.uecpFrom;
        if (!next.micFastGiven) next.micFast = app.io.micFast;
        next.fix = app.io.fix;                                                               // the input tools are set on their own (/api/inputs/fix)
        if (next.inputs.size() > 16 || next.outputs.size() > 32) err = "16 inputs and 32 outputs at most";
        for (size_t i = 0; err.empty() && i < next.inputs.size(); ++i) checkInput(next.inputs[i], label, err);
        for (int i = 0; err.empty() && i < 4; ++i) {
            int pick = 0;
            std::string spec;
            if (!next.mic[i].empty() && (!micEntry(next.mic[i], pick, spec) || !checkInput(spec, label, err)) && err.empty()) err = "microphone " + std::to_string(i + 1) + ": no input given";
        }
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
    } else if (p == "/api/assist") {
        // Body: lines of provider=claude|ollama|(empty), model=, url=, and key= when a new key is given.
        assist::Config c;
        std::string key, err;
        bool haveKey = false;
        std::istringstream in(req.body);
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.compare(0, 9, "provider=") == 0) c.provider = line.substr(9);
            else if (line.compare(0, 6, "model=") == 0) c.model = line.substr(6);
            else if (line.compare(0, 4, "url=") == 0) c.url = line.substr(4);
            else if (line.compare(0, 4, "key=") == 0) { key = line.substr(4); haveKey = !key.empty(); }
        }
        bool modelOk = c.model.size() <= 100;
        for (char ch : c.model) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '_' || ch == ':' || ch == '/' || ch == '-')) modelOk = false;
        if (!c.provider.empty() && c.provider != "claude" && c.provider != "ollama") err = "Choose Claude, Ollama or off.";
        else if (!modelOk) err = "That is not a model name.";
        else if (c.provider == "ollama" && c.url.compare(0, 7, "http://") != 0 && c.url.compare(0, 8, "https://") != 0) err = "The Ollama address must start with http:// or https://";
        else if (c.url.size() > 300 || key.size() > 400) err = "That is too long.";
        else if (haveKey && !app.secrets.put("assist-key", key)) err = "The key could not be stored.";
        else {
            std::lock_guard<std::mutex> g(app.assistMu);
            app.assistCfg = c;
            if (!writeFileAtomic(app.dataDir + "/assist.txt", "provider=" + c.provider + "\nmodel=" + c.model + "\nurl=" + c.url + "\n")) err = "The setting could not be saved.";
        }
        res.body = err.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":" + jsonStr(err) + "}";
    } else if (p == "/api/assist/ask") {
        // Body: JSON with "question", "meters" (the page's summary of the last minute) and "help" (its explanations of the controls).
        playout::Json j;
        std::string err, key;
        assist::Config cfg;
        { std::lock_guard<std::mutex> g(app.assistMu); cfg = app.assistCfg; }
        std::string question;
        if (!playout::parseJson(req.body, j)) err = "The question could not be read.";
        else {
            question = j["question"].str();
            if (question.empty()) err = "Type what you hear or what you want first.";
            else if (question.size() > 2000) err = "That is too long: say it in a few sentences.";
            else if (cfg.provider.empty()) err = "The assistant is not set up yet.";
            else if (cfg.provider == "claude" && !(app.secrets.get("assist-key", key) && !key.empty())) err = "No API key has been saved.";
        }
        if (!err.empty()) { res.body = "{\"ok\":false,\"error\":" + jsonStr(err) + "}"; return; }
        Params base;
        { std::lock_guard<std::mutex> g(app.mu); base = app.base; }
        const std::string sys = assist::systemText(j["help"].str().substr(0, 80000)), user = assist::userText(base, j["meters"].str().substr(0, 8000), question);
        const std::string body = cfg.provider == "claude" ? assist::claudeBody(cfg, sys, user) : assist::ollamaBody(cfg, sys, user);
        int job;
        {
            std::lock_guard<std::mutex> g(app.assistMu);
            if (app.assistBusy) { res.body = "{\"ok\":false,\"error\":\"Still working on the last question.\"}"; return; }
            job = ++app.assistJob;
            app.assistBusy = true;
            app.assistResult.clear();
        }
        std::thread([&app, job, cfg, key, body, base] { assistRun(app, job, cfg, key, body, base); }).detach();
        res.body = "{\"ok\":true,\"job\":" + std::to_string(job) + "}";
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
    } else if (p == "/api/inputs/fix") {
        // ?input=<n> (place in the inputs list) with any of trim, balance (dB), channels (0 stereo, 1 swapped, 2 left on both,
        // 3 right on both, 4 mono), invL, invR (1 or 0).  Takes effect at once, without a break in the audio.
        std::lock_guard<std::mutex> g(app.mu);
        int idx = req.param("input").empty() ? -1 : std::atoi(req.param("input").c_str());
        if (!isPost || !S || idx < 0 || idx >= int(S->inSpecs.size())) { res.body = "{\"ok\":false}"; return; }
        const std::string& spec = S->inSpecs[size_t(idx)];
        Router::Fix f = app.io.fix[spec];
        auto clampd = [](double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); };
        if (!req.param("trim").empty()) f.trimDb = clampd(std::atof(req.param("trim").c_str()), -24, 24);
        if (!req.param("balance").empty()) f.balanceDb = clampd(std::atof(req.param("balance").c_str()), -12, 12);
        if (!req.param("channels").empty()) f.channels = int(clampd(std::atoi(req.param("channels").c_str()), 0, 4));
        if (!req.param("invL").empty()) f.invL = req.param("invL") == "1";
        if (!req.param("invR").empty()) f.invR = req.param("invR") == "1";
        app.io.fix[spec] = f;
        S->router.setFix(size_t(idx), f);
        app.saveIo();
        res.body = "{\"ok\":true}";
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
        {   // off=fm|dab|stream with value=1|0: a chain nobody needs is not processed
            std::string c = req.param("off");
            int k = c == "fm" ? 0 : c == "dab" ? 1 : c == "stream" ? 2 : -1;
            if (k >= 0) {
                static const char* nm[3] = {"FM", "DAB", "Streaming"};
                bool off = req.param("value") == "1";
                if (off != app.chainOff[k]) app.events.add(0, std::string(nm[k]) + " processing switched " + (off ? "off" : "on"));
                app.chainOff[k] = off;
                app.engine->setChainOff(k, off);
            }
        }
        if (S) S->router.set(s);
        app.routing = s;
        app.routing.force = -1;                                // a hold does not outlive a restart
        app.saveRouting();
        res.body = "{\"ok\":true}";
    } else if (p == "/api/mic/set") {
        // Body: "mic2.gate.range=18" lines; also micN.name= and the shared mics.* settings.
        std::lock_guard<std::mutex> g(app.mu);
        int n = app.micLoad(req.body);
        app.pushMics();
        res.body = "{\"ok\":true,\"applied\":" + std::to_string(n) + "}";
    } else if (p == "/api/mic/preset/save" || p == "/api/mic/preset/load" || p == "/api/mic/preset/import") {
        std::string name = cleanName(req.param("name")), text;
        int mic = std::atoi(req.param("mic").c_str());
        std::lock_guard<std::mutex> g(app.mu);
        bool factory = false;
        for (const auto& f : micFactoryPresets()) if (f.first == name) { factory = true; text = f.second; }
        bool ok = !name.empty();
        if (p == "/api/mic/preset/import") {
            MicParams probe;                                       // only a file with voice settings in it is taken
            ok = ok && !factory && loadMicPreset(probe, req.body) >= 3 && writeFileAtomic(app.micPresetDir() + "/" + name + ".voice", dumpMicPreset(probe));
            if (!ok) { res.body = "{\"ok\":false,\"error\":\"not a voice preset, or the name is taken by a built-in one\"}"; return; }
        } else if (mic < 1 || mic > kMics) ok = false;
        else if (p == "/api/mic/preset/save") {
            ok = ok && !factory && writeFileAtomic(app.micPresetDir() + "/" + name + ".voice", dumpMicPreset(app.mics.mic[mic - 1]));
            if (ok) { app.micPreset[mic - 1] = name; app.micTouched[mic - 1] = false; app.pushMics(); }
        } else {
            ok = ok && (factory || readFile(app.micPresetDir() + "/" + name + ".voice", text));
            if (ok) {
                loadMicPreset(app.mics.mic[mic - 1], text);
                app.micPreset[mic - 1] = name; app.micTouched[mic - 1] = false;
                app.pushMics();
                app.events.add(0, "Microphone " + std::to_string(mic) + ": voice preset loaded: " + name);
            }
        }
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"name\":" + jsonStr(name) + "}";
    } else if (p == "/api/mic/session/save" || p == "/api/mic/session/load") {
        // A session is all four microphones as they stand: names, voices, who leads, the mix.
        std::string name = cleanName(req.param("name")), text;
        std::lock_guard<std::mutex> g(app.mu);
        bool ok = !name.empty();
        if (p == "/api/mic/session/save") ok = ok && writeFileAtomic(app.micSessionDir() + "/" + name + ".session", app.micText());
        else {
            ok = ok && readFile(app.micSessionDir() + "/" + name + ".session", text);
            if (ok) {
                app.mics = MicBankParams();
                app.micLoad(text);
                for (bool& t : app.micTouched) t = false;
                app.pushMics();
                app.events.add(0, "Microphone session loaded: " + name);
            }
        }
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"name\":" + jsonStr(name) + "}";
    } else if (p == "/api/set") {
        std::lock_guard<std::mutex> g(app.mu);
        int toneWas = app.base.station.tone;
        int n = loadText(app.base, req.body);
        if (app.base.station.tone != toneWas) {
            static const char* names[] = {"", "1 kHz at -18 dBFS", "1 kHz, left only", "FM 400 Hz at 100 %", "FM pilot only", "FM carrier-null tone"};
            app.toneUntil = std::chrono::steady_clock::now() + std::chrono::minutes(10);
            app.events.add(1, app.base.station.tone ? std::string("Test tone on air in place of the programme: ") + names[app.base.station.tone] : std::string("Test tone off: programme back on air"));
        }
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
        bool ok = app.loadPresetNamed(name, "Preset loaded: ");
        res.body = std::string("{\"ok\":") + (ok ? "true" : "false") + "}";
    } else if (p == "/api/schedule") {
        std::lock_guard<std::mutex> g(app.mu);
        if (isPost) {
            app.schedLoad(req.body);
            writeFileAtomic(app.dataDir + "/schedule.txt", app.schedText());
            app.events.add(0, std::string("Preset schedule saved: ") + (app.schedOn ? "on, " : "off, ") + std::to_string(app.sched.size()) + (app.sched.size() == 1 ? " entry" : " entries"));
        }
        res.body = app.schedJson();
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

    struct Planned { int kind; std::string name; LoopFile* loop; size_t idx; std::string spec; int mic = -1; };       // kind: 0 file, 1 device, 2 network, 3 web; mic = microphone source, -1 = a programme input
    std::vector<Planned> plan;
    std::vector<std::pair<std::string, int>> wanted;
    for (const std::string& spec : cfg.inputs) wanted.push_back({spec, -1});
    for (int m = 0; m < 4; ++m) {
        std::string spec;
        if (cfg.mic[m].empty() || !micEntry(cfg.mic[m], s->micPick[m], spec)) continue;
        for (size_t k = 0; k < s->micSrcs.size(); ++k) if (s->micSrcs[k].spec == spec) s->micSrc[m] = int(k);
        if (s->micSrc[m] >= 0) continue;
        s->micSrc[m] = int(s->micSrcs.size());
        s->micSrcs.emplace_back();
        s->micSrcs.back().spec = spec;
        wanted.push_back({spec, s->micSrc[m]});
    }
    // Low delay for the microphones: the first microphone that is on a sound
    // card, and the first sound card output that carries a microphone, are
    // opened as one device and the chain runs in its thread.
    std::string fastCapture, fastOutSpec;
    if (cfg.micFast > 0) {
        for (int m = 0; m < 4 && s->fastSrc < 0; ++m)
            if (s->micSrc[m] >= 0 && s->micSrcs[size_t(s->micSrc[m])].spec.compare(0, 7, "device:") == 0) s->fastSrc = s->micSrc[m];
        for (const std::string& spec : cfg.outputs) {
            size_t c = spec.find(':');
            int source = 0;
            if (c == std::string::npos || !AudioIo::parseSource(spec.substr(0, c), source) || source < AudioIo::kMic1 || source > AudioIo::kMicMix) continue;
            std::string where = spec.substr(c + 1);
            if (IcecastSpec::isIcecast(where) || NetSpec::isNet(where)) continue;
            fastOutSpec = spec;
            break;
        }
        if (s->fastSrc < 0 || fastOutSpec.empty()) {
            s->fastWhy = s->fastSrc < 0 ? "no microphone is connected to a sound card input" : "no microphone or mix output goes to a sound card";
            s->problems.push_back("Low delay for the microphones is on but cannot run: " + s->fastWhy + ". They run the ordinary way, about a tenth of a second behind.");
            s->fastSrc = -1;
        } else {
            fastCapture = s->micSrcs[size_t(s->fastSrc)].spec.substr(7);
            int pick[4], source = 0;
            bool fed[4];
            for (int m = 0; m < 4; ++m) { pick[m] = s->micSrc[m] == s->fastSrc ? s->micPick[m] : -1; fed[m] = s->micSrc[m] >= 0 && s->micSrc[m] != s->fastSrc; }
            AudioIo::parseSource(fastOutSpec.substr(0, fastOutSpec.find(':')), source);
            Engine* eng = app.engine;
            s->fast.reset(new MicFast([eng](const float* const* in, size_t n, std::vector<float>* out, std::vector<float>& mix, MicBankMeters& m) { eng->micsRun(in, n, out, mix, m); },
                                      pick, fed, source - AudioIo::kMic1));
            MicFast* mf = s->fast.get();
            ioCfg.fast = [mf](const float* in, float* out, size_t frames) { mf->audio(in, out, frames); };
        }
    }
    for (const auto& w : wanted) {
        const std::string& spec = w.first;
        if (s->fast && w.second == s->fastSrc) continue;          // opened with its output, below
        size_t planned = plan.size();
        struct Tag { std::vector<Planned>& plan; size_t from; int mic; ~Tag() { for (size_t i = from; i < plan.size(); ++i) plan[i].mic = mic; } } tag{plan, planned, w.second};
        if (!checkInput(spec, label, err)) { s->problems.push_back(err); continue; }
        if (spec.compare(0, 7, "device:") == 0) {
            plan.push_back({1, "", nullptr, ioCfg.inDevices.size(), spec, -1});
            ioCfg.inDevices.push_back(spec.substr(7));
        } else if (NetSpec::isNet(spec)) {
            NetSpec ns;
            NetSpec::parse(spec, ns, err);
            std::unique_ptr<RtpReceiver> rx(new RtpReceiver(ns, cfg.netIface));
            if (!rx->start(err)) { s->problems.push_back(err); continue; }
            plan.push_back({2, "", nullptr, s->netIns.size(), spec, -1});
            s->netIns.push_back(std::move(rx));
        } else if (WebStreamIn::isWeb(spec)) {
            if (!app.ffmpegOk) s->problems.push_back(label + " needs ffmpeg, which was not found");
            plan.push_back({3, "", nullptr, s->webIns.size(), spec, -1});
            s->webIns.emplace_back(new WebStreamIn(spec, app.ffmpeg));
        } else {
            std::string path = spec.compare(0, 5, "file:") == 0 ? spec.substr(5) : spec;
            s->loops.emplace_back();
            if (!decodeFile(path, s->loops.back().l, s->loops.back().r, err, size_t(48000) * 60 * 20)) { s->problems.push_back(err); s->loops.pop_back(); continue; }
            if (!err.empty()) s->problems.push_back(err + " (20 minutes at most; use the backup folder for long audio)");
            plan.push_back({0, label, &s->loops.back(), 0, spec, -1});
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
            std::unique_ptr<RtpSender> tx(new RtpSender(ns, cfg.netIface, source, AudioIo::sourceName(source), mpx ? 192000 : 48000, mpx ? 1 : 2, cfg.netTtl, s->ptp.get(), cfg.netBufferMs));
            if (!tx->start(err)) { s->problems.push_back(err); continue; }
            s->netOuts.push_back(std::move(tx));
        } else {
            AudioIo::OutSpec o;
            o.device = where;
            o.source = source;
            if (s->fast && spec == fastOutSpec) { o.fastCapture = fastCapture; o.fastFrames = cfg.micFast; fastOutSpec.clear(); }
            ioCfg.outs.push_back(o);
        }
        std::printf("%s output -> %s\n", AudioIo::sourceName(source), label.c_str());
    }

    s->io.start(ioCfg);
    for (const std::string& pr : s->io.problems()) s->problems.push_back(pr);
    if (s->fast) {
        Session* S = s.get();
        Session::MicSrc& ms = S->micSrcs[size_t(S->fastSrc)];
        AudioIo::FastInfo f = S->io.fastInfo();
        if (S->io.fastRunning()) {
            S->fastOn = true;
            ms.label = f.capture;
            std::printf("Microphones: low delay on %s and %s, buffers of %u and %u frames\n", f.capture.c_str(), f.playback.c_str(), f.inPeriod, f.outPeriod);
        } else {
            S->fastWhy = f.error;
            int idx = S->io.fastFallbackCapture();                // the ordinary way instead
            if (idx >= 0) {
                ms.label = S->io.captureName(size_t(idx));
                ms.pull = [S, idx](float* l, float* r, size_t n) { return S->io.readCapture(size_t(idx), l, r, n); };
            }
        }
    }

    for (const Planned& pl : plan) {
        Session* S = s.get();
        size_t idx = pl.idx;
        std::string name, kind = "net";
        std::function<bool(float*, float*, size_t)> pull;
        if (pl.kind == 3) {
            WebStreamIn* w = S->webIns[idx].get();
            w->start();
            name = w->label();
            pull = [w](float* l, float* r, size_t n) { return w->pull(l, r, n); };
        } else if (pl.kind == 2) {
            RtpReceiver* rx = S->netIns[idx].get();
            name = rx->spec().label;
            pull = [rx](float* l, float* r, size_t n) { return rx->pull(l, r, n); };
        } else if (pl.kind == 1) {
            name = S->io.captureName(idx); kind = "device";
            pull = [S, idx](float* l, float* r, size_t n) { return S->io.readCapture(idx, l, r, n); };
        } else {
            LoopFile* f = pl.loop;
            name = pl.name; kind = "file";
            pull = [f](float* l, float* r, size_t n) {
                for (size_t i = 0; i < n; ++i) {
                    l[i] = f->l[f->pos]; r[i] = f->r[f->pos];
                    if (++f->pos >= f->l.size()) f->pos = 0;
                }
                return true;
            };
        }
        if (pl.mic >= 0) {
            S->micSrcs[size_t(pl.mic)].label = name;
            S->micSrcs[size_t(pl.mic)].pull = pull;
        } else {
            s->inSpecs.push_back(pl.spec);
            s->router.add(name, kind, pull);
            { auto f = cfg.fix.find(pl.spec); if (f != cfg.fix.end()) s->router.setFix(s->router.inputs() - 1, f->second); }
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

// Where a request goes.
//   /api/...           this station
//   /s/3/api/...       station 3 on this server (a copy of the program on this computer)
//   /n/0/s/3/api/...   the same, on the first of the other servers; sent on signed with the group key
//   /c/...             what another server sends: any of the above, signed
// Every request from a browser is checked here (login, view-only) before it goes anywhere.
static void route(App& app, const HttpRequest& rq, HttpResponse& rs, bool peer) {
    const std::string& p = rq.path;
    if (p.compare(0, 3, "/c/") == 0) {
        std::string key, me;
        { std::lock_guard<std::mutex> g(app.clMu); key = app.clKey; me = App::stationName(app.clName); }
        std::string why = peer || app.child ? "not allowed" : app.clVerify.check(key, rq, me, p == "/c/cluster/hello");
        if (!why.empty()) { rs.status = 403; rs.body = "{\"ok\":false,\"error\":" + jsonStr(why) + "}"; return; }
        HttpRequest inner = rq;
        inner.path = p.substr(2);
        inner.headers["x-airproc"] = "1";
        route(app, inner, rs, true);
        rs.headers.push_back({"X-AirProc-Reply", cluster::replyProof(key, rq.header("x-airproc-once"), rs.body)});      // the asker checks that the answer is from a holder of the key
        return;
    }
    size_t cut = 0;
    if (p.compare(0, 3, "/n/") == 0 && (cut = p.find('/', 3)) != std::string::npos) {
        if (peer || app.child) { rs.status = 404; rs.body = "{\"error\":\"not found\"}"; return; }       // never passed on twice
        size_t idx = size_t(std::atoi(p.substr(3, cut - 3).c_str()));
        std::string rest = p.substr(cut);
        HttpRequest check = rq;
        check.path = rest;
        size_t c2 = 0;
        if (rest.compare(0, 3, "/s/") == 0 && (c2 = rest.find('/', 3)) != std::string::npos) check.path = rest.substr(c2);
        const std::string& ap = check.path;
        if (ap.compare(0, 5, "/api/") != 0 || ap == "/api/access" || ap == "/api/login" || ap == "/api/logout" || ap == "/api/cluster") { rs.status = 404; rs.body = "{\"error\":\"not found\"}"; return; }
        bool local = false;
        if (handleAccess(app, check, rs, local)) return;
        std::shared_ptr<App::Peer> to;
        std::string key;
        {
            std::lock_guard<std::mutex> g(app.clMu);
            if (idx < app.peers.size()) to = app.peers[idx];
            key = app.clKey;
        }
        if (!to || key.empty()) { rs.status = 404; rs.body = "{\"error\":\"no such server\"}"; return; }
        if (rq.body.size() > (4u << 20)) { rs.body = "{\"ok\":false,\"error\":\"A file this large is sent on that server's own page.\"}"; return; }
        bool up;
        { std::lock_guard<std::mutex> g(app.clMu); up = to->alive && to->error.empty(); }
        if (!up || !forwardTo(to->host, to->port, rq, "/c" + rest, rs, key, to->name)) { rs.status = 503; rs.body = "{\"error\":\"that server is not answering\"}"; }
        return;
    }
    int id = 0;
    if (p.compare(0, 3, "/s/") == 0 && (cut = p.find('/', 3)) != std::string::npos) id = std::atoi(p.substr(3, cut - 3).c_str());
    if (id < 1) { handle(app, rq, rs, peer); return; }
    HttpRequest inner = rq;
    inner.path = p.substr(cut);
    const std::string& ip = inner.path;
    if (id == 1 || ip.compare(0, 5, "/api/") != 0 || ip == "/api/access" || ip == "/api/login" || ip == "/api/logout" || ip == "/api/cluster" || ip.compare(0, 13, "/api/stations") == 0) { handle(app, inner, rs, peer); return; }
    bool local = false;
    if (!peer && handleAccess(app, inner, rs, local)) return;
    int port = 0;
    {
        std::lock_guard<std::mutex> g(app.stMu);
        for (const App::Station& st : app.stations) if (st.id == id) port = app.stationPort(id);
        for (const App::Guest& gs : app.guests) if (App::kGuestBase + 1 + gs.slot == id) port = app.guestPort(gs.slot);
    }
    if (!port) { rs.status = 404; rs.body = "{\"error\":\"no such station\"}"; return; }
    if (!forwardTo("127.0.0.1", port, inner, inner.path, rs, std::string(), std::string(), app.childToken)) { rs.status = 503; rs.body = "{\"error\":\"that station is not answering\"}"; }
}

// Once a second: asks every other server of the group how it is, keeps
// copies of their stations' settings, and when one has been silent for long
// enough starts its stations here.  They stop here again once it is back.
static void clusterTick(App& app) {
    std::vector<std::shared_ptr<App::Peer>> peers;
    std::string key, me, witness;
    bool failover;
    int failAfter;
    {
        std::lock_guard<std::mutex> g(app.clMu);
        peers = app.peers; key = app.clKey; me = app.clName; witness = app.clWitness; failover = app.clFailover; failAfter = app.clFailAfter;
    }
    if (key.empty() || peers.empty()) {
        std::lock_guard<std::mutex> g(app.stMu);
        if (!app.guests.empty()) app.guests.clear();
        return;
    }
    auto now = std::chrono::steady_clock::now();
    std::vector<std::thread> asks;
    for (auto& pr : peers)
        asks.emplace_back([&app, pr, key, failover, now] {
            std::vector<std::pair<std::string, std::string>> h;
            const std::string once = cluster::signHeaders(key, "GET", "/c/cluster/hello", "", h);
            cluster::Reply r;
            bool got = cluster::call(pr->host, pr->port, "GET", "/c/cluster/hello", h, "", r, 1500);
            std::string err, name;
            std::vector<App::RemoteStation> list;
            int cores = 1;
            if (!got) err = "It does not answer.";
            else if (r.status != 200 || cluster::jsonField(r.body, "ok") != "true") {
                std::string why = cluster::jsonField(r.body, "error");
                if (why == "wrong key") err = "Its group key is not the same as this server's.";
                else if (why.compare(0, 6, "clock ") == 0) err = "Its clock and this server's are " + std::to_string(std::abs(std::atoi(why.c_str() + 6))) + " seconds apart. They must be within " + std::to_string(cluster::Verifier::kWindow) + ".";
                else if (why == "this server is not in a group") err = "It has no group key yet.";
                else if (r.status == 401 || r.status == 404 || r.body.find("login") != std::string::npos) err = "It answers, but is not AirProc with groups (an older version?).";
                else err = "It refused: " + (why.empty() ? "HTTP " + std::to_string(r.status) : why);
            } else if (!auth::sameBytes(r.proof, cluster::replyProof(key, once, r.body))) {
                // Anything at that address can say "ok": only the group key can sign the answer.
                err = r.proof.empty() ? "It answers, but does not prove it holds the group key (an older AirProc? Update it)." : "Its answer was not signed with this group's key.";
            } else {
                name = App::stationName(cluster::jsonField(r.body, "server"));
                cores = std::max(1, std::atoi(cluster::jsonField(r.body, "cores").c_str()));
                list = parseStations(r.body);
            }
            bool ok = err.empty(), wantCopies = false;
            std::vector<int> ids;
            {
                std::lock_guard<std::mutex> g(app.clMu);
                pr->error = err;
                if (ok) {
                    if (!pr->alive) pr->aliveSince = now;
                    pr->alive = true; pr->lastOk = now; pr->name = name.empty() ? pr->addr : name; pr->cores = cores; pr->stations = list;
                    if (failover && (pr->lastCopy == std::chrono::steady_clock::time_point() || now - pr->lastCopy > std::chrono::seconds(20))) {
                        pr->lastCopy = now;
                        wantCopies = true;
                        for (const auto& st : list) if (st.from.empty()) ids.push_back(st.id);
                    }
                } else pr->alive = false;
            }
            if (!wantCopies) return;
            // its stations' settings, sealed as they came: nothing is opened until it is needed
            std::string dir = app.standbyDir(*pr), index = "name|" + name + "\n";
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(dir), ec);
            for (const auto& st : list) if (st.from.empty()) index += std::to_string(st.id) + "|" + st.name + "\n";
            std::string had;
            if (!readFile(dir + "/stations.txt", had) || had != index) writeFileAtomic(dir + "/stations.txt", index);
            for (int id : ids) {
                std::string target = "/c/cluster/copy?id=" + std::to_string(id), plain;
                std::vector<std::pair<std::string, std::string>> h2;
                const std::string once2 = cluster::signHeaders(key, "GET", target, "", h2, name, true);
                cluster::Reply c;
                if (!cluster::call(pr->host, pr->port, "GET", target, h2, "", c, 8000) || c.status != 200) continue;
                // The proof ties the answer to this request (this station, now): an older copy, or
                // another station's, played back by something on the network is not kept.
                if (!auth::sameBytes(c.proof, cluster::replyProof(key, once2, c.body)) || !cluster::unseal(key, c.body, plain)) continue;
                std::string hash = auth::hex(auth::sha256(plain));
                std::lock_guard<std::mutex> g(app.clMu);
                if (pr->copyHash[id] == hash) continue;
                if (writeFileAtomic(dir + "/station-" + std::to_string(id) + ".copy", c.body)) pr->copyHash[id] = hash;
            }
        });
    for (auto& t : asks) t.join();

    // ---- who is away, and is it for this server to step in? ----
    struct Start { std::shared_ptr<App::Peer> home; App::RemoteStation st; };
    std::vector<Start> starts;
    std::vector<std::string> back;                       // addresses of servers that are answering again
    bool anyDown = false;
    {
        std::lock_guard<std::mutex> g(app.clMu);
        std::vector<std::string> names = {me};
        for (auto& pr : peers) if (pr->alive) names.push_back(pr->name);
        std::sort(names.begin(), names.end());
        for (auto& pr : peers) {
            bool down = !pr->alive && now - pr->lastOk > std::chrono::seconds(failAfter);
            if (down && !pr->toldDown) { pr->toldDown = true; app.events.add(2, "The server \"" + (pr->name.empty() ? pr->addr : pr->name) + "\" is not answering"); }
            if (pr->alive && pr->toldDown && now - pr->aliveSince > std::chrono::seconds(5)) { pr->toldDown = false; app.events.add(0, "The server \"" + pr->name + "\" is answering again"); }
            if (pr->alive && now - pr->aliveSince > std::chrono::seconds(5)) back.push_back(pr->addr);
            if (!down || !failover) continue;
            anyDown = true;
            // Shared out in turn among the servers still up, in name order, so each of them works out the same answer.
            std::vector<App::RemoteStation> own;
            for (const auto& st : pr->stations) if (st.from.empty()) own.push_back(st);
            std::sort(own.begin(), own.end(), [](const App::RemoteStation& a, const App::RemoteStation& b) { return a.id < b.id; });
            for (size_t i = 0; i < own.size(); ++i) if (names[i % names.size()] == me) starts.push_back({pr, own[i]});
        }
        // More than half of the group must be in sight, or this server may be the one that is cut off.
        size_t total = peers.size() + 1, up = names.size();
        if (total > 2 && up * 2 <= total) starts.clear();
    }
    if (anyDown && !starts.empty() && peers.size() == 1 && !witness.empty()) {
        // Two servers cannot tell "it has stopped" from "the cable between us is out".  A third address that
        // answers shows this server is still on the network.
        std::string h; int pt = 0;
        sock_t c = cluster::splitAddr(witness, h, pt) ? cluster::connectTo(h, pt, 1000) : kBadSock;
        if (c == kBadSock) starts.clear(); else closeSock(c);
    }
    std::lock_guard<std::mutex> g(app.stMu);
    for (size_t i = 0; i < app.guests.size(); ) {
        bool home = false, known = false;
        for (const auto& a : back) if (a == app.guests[i].homeAddr) home = true;
        for (const auto& pr : peers) if (pr->addr == app.guests[i].homeAddr) known = true;
        if (home || !known || !failover) {
            app.events.add(0, home ? "The server \"" + app.guests[i].homeName + "\" is back: its station \"" + app.guests[i].name + "\" has stopped here" : "Station \"" + app.guests[i].name + "\" of another server has stopped here");
            app.guests.erase(app.guests.begin() + long(i));
        } else ++i;
    }
    for (const Start& s : starts) {
        bool have = false;
        bool used[App::kGuestMax] = {};
        for (const App::Guest& gs : app.guests) { used[gs.slot] = true; if (gs.homeAddr == s.home->addr && gs.homeId == s.st.id) have = true; }
        if (have) continue;
        int slot = 0;
        while (slot < App::kGuestMax && used[slot]) ++slot;
        std::string sealed, plain, who = s.home->name.empty() ? s.home->addr : s.home->name;
        cluster::Files files;
        bool told;
        { std::lock_guard<std::mutex> g2(app.clMuTold); told = s.home->toldNoCopy[s.st.id]; s.home->toldNoCopy[s.st.id] = true; }
        if (slot >= App::kGuestMax) { if (!told) app.events.add(2, "The server \"" + who + "\" is away and there is no room here for its station \"" + s.st.name + "\""); continue; }
        if (!readFile(app.standbyDir(*s.home) + "/station-" + std::to_string(s.st.id) + ".copy", sealed) || !cluster::unseal(key, sealed, plain) || !cluster::unpack(plain, files)) {
            if (!told) app.events.add(2, "The server \"" + who + "\" is away, and there is no copy here of the settings of its station \"" + s.st.name + "\"");
            continue;
        }
        App::Guest gs;
        gs.slot = slot; gs.homeId = s.st.id; gs.homeAddr = s.home->addr; gs.homeName = who; gs.name = s.st.name;
        gs.dir = app.dataDir + "/takeover/" + App::addrDir(s.home->addr) + "-station-" + std::to_string(s.st.id) + "-" + std::to_string(static_cast<long long>(std::time(nullptr)));
        std::error_code ec;
        for (const auto& f : files) {
            std::filesystem::path to = std::filesystem::path(gs.dir) / f.first;
            std::filesystem::create_directories(to.parent_path(), ec);
            writeFileAtomic(to.string(), f.second);
        }
        ++gs.starts;
        app.startCopy(gs.proc, app.guestPort(slot), gs.dir);
        app.events.add(2, "The server \"" + who + "\" is not answering. Its station \"" + s.st.name + "\" now runs here");
        { std::lock_guard<std::mutex> g2(app.clMuTold); s.home->toldNoCopy[s.st.id] = false; }
        app.guests.push_back(std::move(gs));
    }
}

int main(int argc, char** argv) {
#ifndef _WIN32
    ::umask(077);                // settings, password hashes and stored passwords are for this account only, from the moment each file is made
#endif
    std::string bind = "127.0.0.1", nowFile, passwordFile;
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
        app.selfPath = self;
        exeDir = std::filesystem::weakly_canonical(std::filesystem::absolute(std::filesystem::path(self), ec), ec).parent_path();
        if (!ec && std::filesystem::exists(exeDir / "web" / "index.html", ec)) app.webDir = (exeDir / "web").string();
        else if (!ec && std::filesystem::exists(exeDir / ".." / "Resources" / "web" / "index.html", ec)) app.webDir = (exeDir / ".." / "Resources" / "web").lexically_normal().string();   // inside AirProc.app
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
    {   // A click in a console window selects text ("QuickEdit") and stops the program at its next line of output
        // until a key is pressed.  For this program that would be the audio stopping, so it is switched off.
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        if (in && in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode)) SetConsoleMode(in, (mode & ~DWORD(ENABLE_QUICK_EDIT_MODE)) | ENABLE_EXTENDED_FLAGS);
    }
#endif
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&]() -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "missing value for %s\n", a.c_str()); std::exit(2); } return argv[++i]; };
        if (a == "--input") { cli.inputs.push_back(val()); cliIo = true; }
        else if (a == "--in-device") { cli.inputs.push_back("device:" + val()); cliIo = true; }
        else if (a == "--backup-dir") { cli.backupDir = val(); cliIo = true; }
        else if (a.size() == 6 && a.compare(0, 5, "--mic") == 0 && a[5] >= '1' && a[5] <= '4') { cli.mic[a[5] - '1'] = val(); cliIo = true; }
        else if (a == "--output") { cli.outputs.push_back(val()); cliIo = true; }
        else if (a == "--out-device") { legacyOut = val(); cliIo = true; }
        else if (a == "--out-source") legacySource = val();
        else if (a == "--mpx-device") { cli.outputs.push_back("mpx:" + val()); cliIo = true; }
        else if (a == "--silence-db") optSilenceDb = std::atof(val().c_str());
        else if (a == "--silence-secs") optSilenceSecs = std::atof(val().c_str());
        else if (a == "--return-secs") optReturnSecs = std::atof(val().c_str());
        else if (a == "--net-interface") { cli.netIface = val(); cliIo = true; }
        else if (a == "--net-ttl") { cli.netTtl = std::max(1, std::min(255, std::atoi(val().c_str()))); cliIo = true; }
        else if (a == "--mic-fast") { int n = std::atoi(val().c_str()); cli.micFast = n <= 0 ? 0 : std::max(16, std::min(1024, n)); cli.micFastGiven = true; cliIo = true; }
        else if (a == "--net-buffer") { cli.netBufferMs = std::max(20, std::min(1000, std::atoi(val().c_str()))); cliIo = true; }
        else if (a == "--ptp") { cli.ptp = true; cliIo = true; }
        else if (a == "--ptp-domain") { cli.ptp = true; cli.ptpDomain = std::max(0, std::min(127, std::atoi(val().c_str()))); cliIo = true; }
        else if (a == "--ffmpeg") app.ffmpeg = val();
        else if (a == "--audio-backend") app.backend = val();
        else if (a == "--list-devices") listOnly = true;
        else if (a == "--open") openPage = true;
        else if (a == "--child") {
            app.child = true; openPage = false;
            // The copy that started us sends one line on our input: what every request must carry from now on.
            char line[128] = "";
            if (std::fgets(line, sizeof line, stdin)) { g_parentToken = line; while (!g_parentToken.empty() && (g_parentToken.back() == '\n' || g_parentToken.back() == '\r')) g_parentToken.pop_back(); }
        }
        else if (a == "--port") port = std::atoi(val().c_str());
        else if (a == "--version") { std::printf("AirProc %s%s%s%s\n%s\n", AIRPROC_VERSION, *AIRPROC_COMMIT ? " (" : "", AIRPROC_COMMIT, *AIRPROC_COMMIT ? ")" : "", AIRPROC_SOURCE_URL); return 0; }
        else if (a == "--bind") { bind = val(); app.fixedBind = true; }
        else if (a == "--behind-proxy") g_behindProxy = true;
        else if (a == "--web") app.webDir = val();
        else if (a == "--data") app.dataDir = val();
        else if (a == "--nowplaying-file") nowFile = val();
        else if (a == "--password-file") passwordFile = val();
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
                      "  --mic1 .. --mic4 <input>    a microphone for the microphone chain: any input as above; put L; R; or LR;\n"
                      "                              in front to pick a channel (--mic2 \"R;device:Desk\")\n"
                      "  --silence-db -50  --silence-secs 10  --return-secs 5\n"
                      "\n"
                      "Outputs, any number.  Each carries one of the processed signals.\n"
                      "  --output fm:<name|n>        48 kHz audio as an FM receiver hears it\n"
                      "  --output dab:<name|n>       48 kHz audio for a DAB encoder\n"
                      "  --output stream:<name|n>    48 kHz audio for a streaming encoder\n"
                      "  --output mpx:<name|n>       192 kHz composite for an FM exciter\n"
                      "\n"
                      "  --mic-fast 96               low delay for the microphones: run them inside the sound card's own\n"
                      "                              thread with a buffer of this many frames (96 = 2 ms; 0 = off).  Needs a\n"
                      "                              microphone on a sound card input and a mic1..4 or micmix sound card output\n"
                      "\n"
                      "In place of a sound card an output can go to the network as 24-bit RTP:\n"
                      "  --output dab:aes67:239.69.83.2:5004      (1 ms packets, announced by SAP)\n"
                      "  --output fm:livewire:1234                (5 ms packets on that Livewire channel)\n"
                      "  --net-interface <ip>        this computer's address on the audio network\n"
                      "  --net-ttl 16                how many routers a multicast output may cross\n"
                      "  --net-buffer 150            ms of audio each network output keeps in hand (20-1000): rides out a\n"
                      "                              busy computer, and is also the delay the output adds\n"
                      "  --ptp                       follow the PTP grandmaster on the network and lock network\n"
                      "                              outputs to it, as AES67 equipment expects (--ptp-domain 0)\n"
                      "\n"
                      "Or to a streaming server (needs ffmpeg beside the program, installed, or --ffmpeg <path>):\n"
                      "  --output stream:icecast://source:password@host:8000/live\n"
                      "  --output stream:icecasts://source:password@host/live     (secure, port 443)\n"
                      "      add ?codec=mp3|aac|opus&bitrate=128&rate=44100&name=My%20Station&genre=Pop as wanted\n"
                      "\n"
                      "  --open                      open the tuning page in the browser once running\n"
                      "  --port 8740  --bind 127.0.0.1  --data <dir>  --web <dir>  --nowplaying-file <path>\n"
                      "  --behind-proxy              a web server on this computer passes visitors on: nobody is let in without logging in\n"
                      "  --version                   print the version and exit\n"
                      "  --password-file <path>      set the page password from the first line of this file (or the\n"
                      "                              AIRPROC_PASSWORD environment variable), for containers and scripted installs");
            return 2;
        }
    }
    if (listOnly) return AudioIo::listDevices(app.backend);
    if (!legacyOut.empty()) cli.outputs.insert(cli.outputs.begin(), legacySource + ":" + legacyOut);

    {
        std::error_code ec;
        namespace fs = std::filesystem;
        std::filesystem::create_directories(std::filesystem::path(app.presetDir()), ec);
#ifndef _WIN32
        // Files an older version made readable by other accounts on this computer.
        for (const char* f : {"access.txt", "secrets.txt", "cluster.txt", "io.txt", "alerts.txt", "playout.txt", "assist.txt"}) ::chmod((app.dataDir + "/" + f).c_str(), 0600);
#endif
        std::filesystem::create_directories(std::filesystem::path(app.micPresetDir()), ec);
        std::filesystem::create_directories(std::filesystem::path(app.micSessionDir()), ec);
        installShippedPresets(app.presetDir());
    }
    app.secrets.open(app.dataDir, app.dataDir == defaultDataDir ? std::string() : app.dataDir);
    std::string saved;
    if (readFile(app.dataDir + "/state.txt", saved)) loadText(app.base, saved);
    app.loadPresetMark();
    { std::string text; if (readFile(app.dataDir + "/playout.txt", text)) { app.playout.load(text); if (app.playout.kind != "off" && !playout::known(app.playout.kind)) app.playout = App::PlayoutSource(); } }
    { std::string text; if (readFile(app.dataDir + "/schedule.txt", text)) app.schedLoad(text); }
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
                else if (k == "off.fm") app.chainOff[0] = v > 0.5; else if (k == "off.dab") app.chainOff[1] = v > 0.5; else if (k == "off.stream") app.chainOff[2] = v > 0.5;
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
    else if (!app.child) app.io.outputs.push_back("fm:default");     // a new extra station plays nowhere until it is set up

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
    for (int k = 0; k < 3; ++k) engine.setChainOff(k, app.chainOff[k]);
    {
        std::string text;
        if (readFile(app.dataDir + "/mics.txt", text)) {
            app.micLoad(text);
            for (int i = 0; i < kMics; ++i) app.micTouched[i] = text.find("mic" + std::to_string(i + 1) + ".touched=1") != std::string::npos;
        }
        engine.setMicParams(app.mics);
    }

    app.port = port;
    app.access.open(app.dataDir);
    {
        // A container or a scripted install has no browser on the same computer to set the first password from.
        std::string pw;
        if (!passwordFile.empty()) {
            if (!readFile(passwordFile, pw)) { std::fprintf(stderr, "cannot read the password file %s\n", passwordFile.c_str()); return 1; }
            pw = pw.substr(0, pw.find_first_of("\r\n"));
        } else if (const char* env = std::getenv("AIRPROC_PASSWORD")) pw = env;
        if (!pw.empty()) {
            if (int(pw.size()) < auth::Access::kMinLength || pw.size() > 256) { std::fprintf(stderr, "the page password needs at least %d characters\n", auth::Access::kMinLength); return 1; }
            if (!app.access.check(pw) && !app.access.setPassword(pw)) { std::fprintf(stderr, "the page password could not be saved in %s\n", app.dataDir.c_str()); return 1; }
        }
    }
    if (!app.fixedBind && app.access.network()) bind = "0.0.0.0";
    HttpServer http;
    http.bodyLimit = [&app](const HttpRequest& rq) { return uploadLimit(app, rq); };
    auto onRequest = [&app](const HttpRequest& rq, HttpResponse& rs) { route(app, rq, rs, false); };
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
    if (app.child) {
        // One of several stations: stop when the first station's copy does (it holds the other end of our input).
        std::thread([] { char b[64]; while (std::fread(b, 1, sizeof b, stdin) > 0) {} std::_Exit(0); }).detach();
    } else {
        // Start the other stations, and start any of them again if it stops.
        {
            std::lock_guard<std::mutex> g(app.stMu);
            app.loadStations();
            for (App::Station& st : app.stations) app.startStation(st);
        }
        { std::lock_guard<std::mutex> g(app.clMu); app.loadCluster(); }
        std::thread([&app] { for (;;) { std::this_thread::sleep_for(std::chrono::seconds(1)); clusterTick(app); } }).detach();
        std::thread([&app] {
            for (;;) {
                std::this_thread::sleep_for(std::chrono::seconds(3));
                std::lock_guard<std::mutex> g(app.stMu);
                const auto now = std::chrono::steady_clock::now();
                for (App::Station& st : app.stations)
                    if (int say = st.retry.due(st.proc && st.proc->alive(), now)) {
                        if (say == 2) app.events.add(st.starts > 1 ? 2 : 1, "Station \"" + st.name + "\" had stopped and is being started again");
                        if (say == 3) app.events.add(2, "Station \"" + st.name + "\" keeps stopping. It is now tried once a minute; look at its set-up");
                        app.startStation(st);
                    }
                for (App::Guest& gs : app.guests)
                    if (int say = gs.retry.due(gs.proc && gs.proc->alive(), now)) {
                        ++gs.starts;
                        if (say == 2) app.events.add(2, "Station \"" + gs.name + "\" (here while its server is away) had stopped and is being started again");
                        if (say == 3) app.events.add(2, "Station \"" + gs.name + "\" (here while its server is away) keeps stopping. It is now tried once a minute");
                        app.startCopy(gs.proc, app.guestPort(gs.slot), gs.dir);
                    }
            }
        }).detach();
    }
    // These two run in every station's own copy of the program.
    // A test tone left on is dead air: after ten minutes the programme comes back by itself.
    std::thread([&app] {
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::lock_guard<std::mutex> sg(app.sessMu);
            std::lock_guard<std::mutex> g(app.mu);
            if (app.base.station.tone && std::chrono::steady_clock::now() > app.toneUntil) {
                app.base.station.tone = 0;
                app.events.add(1, "Test tone switched off after 10 minutes: programme back on air");
                app.pushAndSave();
            }
        }
    }).detach();
    // UECP over UDP: PI, PS, radiotext, PTY, TP/TA and M/S from a playout or RDS management system.
    std::thread([&app] {
        sock_t fd = kBadSock;
        int bound = 0;
        std::vector<uint8_t> buf(2048);
        for (;;) {
            int want;
            std::string allow;
            { std::lock_guard<std::mutex> g(app.mu); want = app.io.uecpPort; allow = app.io.uecpFrom; }
            if (want != bound) {
                if (fd != kBadSock) { closeSock(fd); fd = kBadSock; }
                bound = want;
                if (want > 0) {
                    netInit();
                    fd = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
                    sockaddr_in a{};
                    a.sin_family = AF_INET; a.sin_port = htons(uint16_t(want)); a.sin_addr.s_addr = htonl(INADDR_ANY);
                    if (fd == kBadSock || ::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
                        std::fprintf(stderr, "UECP: cannot listen on UDP port %d\n", want);
                        if (fd != kBadSock) { closeSock(fd); fd = kBadSock; }
                    } else {
#ifdef _WIN32
                        DWORD tv = 1000;
#else
                        timeval tv{1, 0};
#endif
                        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
                        std::printf("UECP: listening on UDP port %d\n", want);
                    }
                }
            }
            if (fd == kBadSock) { std::this_thread::sleep_for(std::chrono::seconds(1)); continue; }
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            auto got = ::recvfrom(fd, reinterpret_cast<char*>(buf.data()), int(buf.size()), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            if (got <= 0) { if (got < 0) std::this_thread::sleep_for(std::chrono::milliseconds(20)); continue; }   // a socket error must not spin a core
            // UECP has no password of its own, so it is taken only from the address
            // the engineer named: this computer when none is given, anywhere only for "any".
            if (allow != "any") {
                char who[INET_ADDRSTRLEN] = "";
                ::inet_ntop(AF_INET, &from.sin_addr, who, sizeof who);
                if (allow.empty() ? (ntohl(from.sin_addr.s_addr) >> 24) != 127 : allow != who) continue;
            }
            UecpUpdate u;
            if (!uecpParse(buf.data(), size_t(got), u)) continue;
            std::lock_guard<std::mutex> sg(app.sessMu);
            std::lock_guard<std::mutex> g(app.mu);
            // RDS systems repeat every message several times a second: only a change is acted on and saved.
            bool changed = false;
            auto put = [&changed](auto& dst, const auto& v) { if (!(dst == v)) { dst = v; changed = true; } };
            if (u.pi >= 0) put(app.base.rdsPi, uint16_t(u.pi));
            if (u.pty >= 0) put(app.base.rdsPty, u.pty);
            if (u.tp >= 0) put(app.base.station.rdsTp, u.tp != 0);
            if (u.ta >= 0) put(app.base.station.rdsTa, u.ta != 0);
            if (u.ms >= 0) put(app.base.station.rdsMusic, u.ms != 0);
            if (u.hasPs) put(app.base.rdsPs, u.ps);
            if (u.hasRt) put(app.nowPlaying, u.rt.substr(0, 64));      // like /api/nowplaying: the station's own text is kept for when it is empty
            if (changed) app.pushAndSave();
        }
    }).detach();
    if (!app.child)
    std::printf("AirProc %s%s%s%s\n", AIRPROC_VERSION, *AIRPROC_COMMIT ? " (" : "", AIRPROC_COMMIT, *AIRPROC_COMMIT ? ")" : "");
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
    app.assistLoad();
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
            { std::lock_guard<std::mutex> sg(app.sessMu); app.schedTick(); }      // a scheduled preset reaches the outputs: session lock first, as everywhere
            {
                static int seenResets = 0;
                int r = app.engine->resets();
                if (r != seenResets) { seenResets = r; app.events.add(2, "The processing produced a value that is not a number and was started afresh (a tenth of a second of silence). Please report this with the settings in use."); }
            }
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
                    if (st.backupFailed) {
                        if (onAir == "Backup folder") now["backup"] = {2, "The backup folder is on air but cannot play (" + st.backupProblem + "): listeners hear silence"};
                        else now["backup"] = {1, "The backup folder cannot play (" + st.backupProblem + ")"};
                    }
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


    // Now playing read from the playout system's own web interface (AzuraCast,
    // LibreTime, an Icecast server, or a line of text at an address), every ten
    // seconds.  curl fetches it: macOS, Windows 10 and later and nearly every
    // Linux have it, and it brings https with it.
    std::thread([&app] {
        App::PlayoutSource cur;
        std::string applied;                 // the text this reader last put on air
        bool haveApplied = false;
        int fails = 0;
        auto last = std::chrono::steady_clock::now() - std::chrono::seconds(60);
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            App::PlayoutSource want;
            { std::lock_guard<std::mutex> g(app.mu); want = app.playout; }
            bool changed = want.kind != cur.kind || want.url != cur.url || want.station != cur.station;
            if (changed) {
                cur = want;
                fails = 0;
                if (haveApplied) {           // the old source's text does not stay on air under a new one
                    std::lock_guard<std::mutex> sg(app.sessMu);
                    std::lock_guard<std::mutex> g(app.mu);
                    if (app.nowPlaying == applied) { app.nowPlaying.clear(); app.pushAndSave(); }
                    haveApplied = false;
                }
            }
            if (!playout::known(cur.kind) || cur.url.empty()) continue;
            auto now = std::chrono::steady_clock::now();
            if (!changed && now - last < std::chrono::seconds(10)) continue;
            last = now;
            std::string body, text, err;
            {
                PipedChild c;
                if (!c.start({"curl", "-s", "-L", "--max-redirs", "3", "-m", "8", "--max-filesize", "2000000", "--proto", "=http,https", "--proto-redir", "=http,https", "-H", "Sec-Fetch-Site: cross-site", "-A", "AirProc", "-w", "\n%{http_code}", "--", playout::address(cur.kind, cur.url, cur.station)}, PipedChild::kRead))
                    err = "the curl program could not be started";
                else {
                    char buf[8192];
                    for (;;) {
                        long got = c.read(buf, sizeof buf, 10000);
                        if (got <= 0) break;
                        if (body.size() < 2000000) body.append(buf, size_t(got));
                    }
                    int code = c.wait(2000);
                    // curl was asked to end the answer with a line holding the HTTP status
                    int status = 0;
                    size_t nl = body.rfind('\n');
                    if (nl != std::string::npos) { status = std::atoi(body.c_str() + nl + 1); body.resize(nl); }
                    if (code == 0 && status >= 400) {
                        std::string t2, e2;
                        if (!playout::read(cur.kind, body, cur.station, t2, e2) && (e2.find("says:") != std::string::npos || e2.find("refused") != std::string::npos)) err = e2;   // the system's own explanation
                        else err = "the server answered " + std::to_string(status) + (status == 404 ? " (not found): check the address" + std::string(cur.kind == "azuracast" ? " and the station's short name" : "") : status == 401 || status == 403 ? " (not allowed)" : "");
                    }
                    else if (code == 6) err = "the server's name was not found";
                    else if (code == 7) err = "could not connect to the server";
                    else if (code == 28) err = "the server did not answer in time";
                    else if (code == 35 || code == 60) err = "the server's https certificate was not accepted";
                    else if (code != 0) err = "the address could not be fetched (curl error " + std::to_string(code) + ")";
                }
            }
            bool ok = err.empty() && playout::read(cur.kind, body, cur.station, text, err);
            std::lock_guard<std::mutex> sg(app.sessMu);
            std::lock_guard<std::mutex> g(app.mu);
            if (app.playout.kind != cur.kind || app.playout.url != cur.url || app.playout.station != cur.station) continue;   // changed while fetching
            app.playoutAt = std::time(nullptr);
            if (ok) {
                if (fails >= 3) app.events.add(0, "Now playing is being read from the playout system again");
                fails = 0;
                app.playoutErr.clear();
                app.playoutText = text;
                if (!haveApplied || text != applied) {
                    applied = text;
                    haveApplied = true;
                    if (app.nowPlaying != text) { app.nowPlaying = text; app.pushAndSave(); }
                }
            } else {
                app.playoutErr = err;
                if (++fails == 3) app.events.add(1, "Now playing could not be read from the playout system: " + err);
                if (fails == 6 && haveApplied) {                       // a minute without an answer: a title that may be long over comes off air
                    if (app.nowPlaying == applied && !applied.empty()) { app.nowPlaying.clear(); app.pushAndSave(); }
                    haveApplied = false;
                }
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
            for (size_t k = 0; k < S.micSrcs.size(); ++k) {
                Session::MicSrc& ms = S.micSrcs[k];
                if (S.fastOn && int(k) == S.fastSrc) continue;       // on the low-delay sound card: not read here
                ms.l.resize(blk); ms.r.resize(blk);
                ms.ok = ms.pull && ms.pull(ms.l.data(), ms.r.data(), blk);
                if (!ms.ok) { std::fill(ms.l.begin(), ms.l.end(), 0.0f); std::fill(ms.r.begin(), ms.r.end(), 0.0f); }
            }
            const float* micIn[4];
            for (int m = 0; m < 4; ++m) {
                micIn[m] = nullptr;
                if (S.micSrc[m] < 0 || (S.fastOn && S.micSrc[m] == S.fastSrc)) continue;
                Session::MicSrc& ms = S.micSrcs[size_t(S.micSrc[m])];
                if (S.micPick[m] == 2) {
                    S.micBuf[m].resize(blk);
                    for (size_t i = 0; i < blk; ++i) S.micBuf[m][i] = 0.5f * (ms.l[i] + ms.r[i]);
                    micIn[m] = S.micBuf[m].data();
                } else micIn[m] = S.micPick[m] == 1 ? ms.r.data() : ms.l.data();
            }
            if (S.fastOn) {
                // The chain is running in the sound card's thread.  Hand it the
                // microphones that are not on that card and collect what it made.
                for (int m = 0; m < 4; ++m) if (micIn[m]) S.fast->feed(m, micIn[m], blk);
                MicBankMeters mm;
                S.micSrcs[size_t(S.fastSrc)].ok = S.fast->take(blk, S.fastIn, out.mic, out.micMix, mm);
                engine.micsShow(S.fastIn, blk, out, mm);
            } else engine.processMics(micIn, blk, out);
            engine.process(cl, cr, blk, out);
            S.io.write(out);
            auto stereo = [&](int source) {
                const std::vector<float> *pl, *pr;
                AudioIo::stereoOf(out, source, pl, pr);
                const std::vector<float> &L = *pl, &R = *pr;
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
        // With no sound card the system clock paces the loop.  When the
        // computer holds it up, say so in the log, at most every 10 s: it is the
        // usual reason for network-output slips.
        int lagBlocks = 0;
        double lagWorst = 0, lagBehind = 0;
        auto lagSince = next;
        auto lagNote = [&](double tookMs, double lateMs) {
            if (tookMs > 15 || lateMs > 30) { ++lagBlocks; lagWorst = std::max(lagWorst, tookMs); lagBehind = std::max(lagBehind, lateMs); }
            auto t = std::chrono::steady_clock::now();
            if (t - lagSince < std::chrono::seconds(10)) return;
            if (lagBlocks) std::fprintf(stderr, "Processing fell behind: %d slow 10 ms blocks in the last %d s (longest %.0f ms), up to %.0f ms behind\n",
                                        lagBlocks, int(std::chrono::duration<double>(t - lagSince).count() + 0.5), lagWorst, lagBehind);
            lagBlocks = 0; lagWorst = lagBehind = 0; lagSince = t;
        };
        // The first sound-card output sets the pace.  If that card stops taking
        // audio (unplugged, driver stopped) the computer's clock takes over, so
        // the stream, the network outputs and the other cards stay on air.
        long long paceSeen = S.io.paceAsked();
        auto paceMoved = std::chrono::steady_clock::now();
        bool paceLost = false;
        while (!app.reload) {
            if (S.io.hasOutput()) {
                auto now = std::chrono::steady_clock::now();
                long long asked = S.io.paceAsked();
                if (asked != paceSeen) {
                    paceSeen = asked;
                    paceMoved = now;
                    if (paceLost) { paceLost = false; app.events.add(0, "The sound card that sets the pace is taking audio again"); }
                } else if (!paceLost && now - paceMoved > std::chrono::milliseconds(1500)) {
                    paceLost = true;
                    next = now;
                    app.events.add(2, "The sound card that sets the pace has stopped taking audio. Processing carries on by the computer's clock so the other outputs stay on air");
                }
            }
            if (S.io.hasOutput() && !paceLost) {
                while (S.io.queuedFrames() < 4800 && !app.reload) oneBlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                next = std::chrono::steady_clock::now();
            } else {
                auto t0 = std::chrono::steady_clock::now();
                double lateMs = std::chrono::duration<double, std::milli>(t0 - next).count();
                oneBlock();
                lagNote(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), lateMs);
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
