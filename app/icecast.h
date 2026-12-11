// Icecast output: one of the processed signals, encoded and sent to a
// streaming server as a source.
//
//   icecast://[user:]password@host[:port]/mount[?codec=mp3&bitrate=128&rate=44100&name=..&genre=..&legacy=1]
//   icecasts://...   the same over TLS (https), port 443 unless given.  The
//                    server's certificate is checked; insecure=1 turns that
//                    off for a server with a self-signed one.
//
// The user is "source" and the port 8000 unless given.  codec is mp3 (the
// default), aac or opus.  Encoding and the connection are done by ffmpeg,
// which must be installed (or sit beside this program): audio is piped to it
// and it is started again whenever it stops, so a server restart or a network
// drop heals by itself.  Now-playing text is sent to the server's metadata
// page for MP3 and AAC mounts.
#pragma once
#include "http.h"
#include "child.h"
#include "ring.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#ifndef _WIN32
#include <netdb.h>
#endif

struct IcecastSpec {
    std::string user = "source", password, host, mount, codec = "mp3", name, genre;
    int port = 8000, bitrate = 128, rate = 48000;
    bool legacy = false, tls = false, insecure = false;

    static bool isIcecast(const std::string& s) { return s.compare(0, 10, "icecast://") == 0 || s.compare(0, 11, "icecasts://") == 0; }
    // The address as typed, complete.  With hide the password is replaced by ****.
    std::string spec(bool hide) const {
        std::string o = std::string(tls ? "icecasts://" : "icecast://") + enc(user) + ":" + (hide ? "****" : enc(password)) + "@" + host + ":" + std::to_string(port) + mount +
                        "?codec=" + codec + "&bitrate=" + std::to_string(bitrate) + "&rate=" + std::to_string(rate);
        if (!name.empty()) o += "&name=" + enc(name);
        if (!genre.empty()) o += "&genre=" + enc(genre);
        if (legacy) o += "&legacy=1";
        if (insecure) o += "&insecure=1";
        return o;
    }
    bool sameMount(const IcecastSpec& b) const { return host == b.host && port == b.port && mount == b.mount && user == b.user; }
    std::string label() const { return "Icecast " + host + ":" + std::to_string(port) + mount + (tls ? (insecure ? " (secure, certificate not checked)" : " (secure)") : ""); }
    std::string detail() const { return std::string(codec == "aac" ? "AAC" : codec == "opus" ? "Opus" : "MP3") + " " + std::to_string(bitrate) + " kbps"; }
    bool metadata() const { return codec != "opus"; }

    static std::string enc(const std::string& s) {
        std::string o;
        for (unsigned char c : s) {
            if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += char(c);
            else { char b[4]; std::snprintf(b, sizeof b, "%%%02X", c); o += b; }
        }
        return o;
    }
    // Without the password: ffmpeg prints this address in its error messages.
    std::string url() const { return "icecast://" + enc(user) + "@" + host + ":" + std::to_string(port) + mount; }

    static bool parse(const std::string& in, IcecastSpec& o, std::string& err) {
        const std::string usage = "expected icecast://[user:]password@host[:port]/mount (icecasts:// for a secure server), got ";
        o.tls = in.compare(0, 11, "icecasts://") == 0;
        if (o.tls) o.port = 443;
        std::string s = in.substr(o.tls ? 11 : 10), query;
        size_t q = s.find('?');
        if (q != std::string::npos) { query = s.substr(q + 1); s.erase(q); }
        size_t at = s.rfind('@'), slash = s.find('/', at == std::string::npos ? 0 : at);
        if (at == std::string::npos || slash == std::string::npos || slash + 1 >= s.size()) { err = usage + "a URL without " + (at == std::string::npos ? "a password" : "a mount"); return false; }
        std::string cred = s.substr(0, at), hp = s.substr(at + 1, slash - at - 1);
        o.mount = s.substr(slash);
        size_t colon = cred.find(':');
        if (colon == std::string::npos) o.password = HttpRequest::decode(cred);
        else { o.user = HttpRequest::decode(cred.substr(0, colon)); o.password = HttpRequest::decode(cred.substr(colon + 1)); }
        colon = hp.rfind(':');
        if (colon != std::string::npos) { o.port = std::atoi(hp.c_str() + colon + 1); hp.erase(colon); }
        o.host = hp;
        bool hostOk = !hp.empty();
        for (char c : hp) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-')) hostOk = false;
        bool mountOk = true;
        for (char c : o.mount) if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '.' || c == '-' || c == '_')) mountOk = false;
        if (o.password.find('"') != std::string::npos) { err = "the icecast password cannot contain a quote mark"; return false; }
        if (!hostOk || !mountOk || o.password.empty() || o.port < 1 || o.port > 65535) { err = usage + "something else (letters, digits, . - _ only in the host and mount)"; return false; }
        size_t pos = 0;
        while (pos < query.size()) {
            size_t amp = query.find('&', pos);
            if (amp == std::string::npos) amp = query.size();
            std::string kv = query.substr(pos, amp - pos), k = kv.substr(0, kv.find('=')), v = kv.find('=') == std::string::npos ? "" : HttpRequest::decode(kv.substr(kv.find('=') + 1));
            pos = amp + 1;
            if (k == "codec" && (v == "mp3" || v == "aac" || v == "opus")) o.codec = v;
            else if (k == "bitrate" && std::atoi(v.c_str()) >= 16 && std::atoi(v.c_str()) <= 512) o.bitrate = std::atoi(v.c_str());
            else if (k == "rate" && (v == "44100" || v == "48000" || v == "32000")) o.rate = std::atoi(v.c_str());
            else if (k == "name") o.name = v;
            else if (k == "genre") o.genre = v;
            else if (k == "legacy") o.legacy = v == "1";
            else if (k == "insecure") o.insecure = v == "1";
            else { err = "icecast option not understood: " + kv + " (codec=mp3|aac|opus, bitrate=16..512, rate=32000|44100|48000, name=, genre=, legacy=1, insecure=1)"; return false; }
        }
        if (o.codec == "opus") o.rate = 48000;
        for (const std::string* t : {&o.name, &o.genre}) {
            if (t->find('"') != std::string::npos) { err = "no quote marks in the icecast name or genre, please"; return false; }
            for (unsigned char c : *t) if (c < 0x20 || c == 0x7F) { err = "the icecast name and genre are one line of plain text"; return false; }
        }
        return true;
    }
};

class IcecastOut {
public:
    IcecastOut(const IcecastSpec& spec, int source, std::string sourceName, std::string ffmpeg)
        : spec_(spec), source_(source), sourceName_(std::move(sourceName)), ffmpeg_(std::move(ffmpeg)), ring_(48000 * 2 * 2) {}
    ~IcecastOut() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    void start() { netInit(); thread_ = std::thread([this] { run(); }); }

    int source() const { return source_; }
    // Interleaved 48 kHz stereo from the processing thread.
    void write(const float* p, size_t samples) {
        float m = peak_.load(std::memory_order_relaxed);
        for (size_t i = 0; i < samples; ++i) { float v = std::fabs(p[i]); if (v > m) m = v; }
        peak_.store(m, std::memory_order_relaxed);
        if (!ring_.write(p, samples) && sending_.load()) ++dropped_;       // encoder or network is not keeping up
    }
    void setSong(const std::string& text) { std::lock_guard<std::mutex> g(mu_); if (text != song_) { song_ = text; songDirty_ = true; } }

    struct Info { std::string device, source, detail, state; bool sending; long long restarts, dropped; double peak; };
    Info info() {
        std::lock_guard<std::mutex> g(mu_);
        return {spec_.label(), sourceName_, spec_.detail(), state_, sending_.load(), restarts_.load(), dropped_.load(), double(peak_.exchange(0))};
    }
    long long problems() const { return restarts_.load() + dropped_.load(); }
    bool sending() const { return sending_.load(); }            // unlike info(), leaves the level reading alone
    std::string label() { std::lock_guard<std::mutex> g(mu_); return spec_.label(); }

private:
    void setState(const std::string& s) { std::lock_guard<std::mutex> g(mu_); state_ = s; }

    std::vector<std::string> command() const {
        std::vector<std::string> a = {ffmpeg_, "-hide_banner", "-loglevel", "fatal", "-f", "s16le", "-ar", "48000", "-ac", "2", "-i", "pipe:0",
                                      "-rw_timeout", "10000000"};      // ten seconds without the server taking anything: ffmpeg ends and we connect again
        if (spec_.rate != 48000) { a.push_back("-ar"); a.push_back(std::to_string(spec_.rate)); }
        const char *codec = "libmp3lame", *fmt = "mp3", *type = "audio/mpeg";
        if (spec_.codec == "aac") { codec = "aac"; fmt = "adts"; type = "audio/aac"; }
        else if (spec_.codec == "opus") { codec = "libopus"; fmt = "ogg"; type = "application/ogg"; }
        for (const std::string& s : {std::string("-c:a"), std::string(codec), std::string("-b:a"), std::to_string(spec_.bitrate) + "k"}) a.push_back(s);
        if (spec_.tls) {
            // Not ffmpeg's icecast:// here: that one cannot be told to check the
            // server's certificate.  The same request, made as a plain https PUT.
            std::string headers = "Authorization: Basic " + base64(spec_.user + ":" + spec_.password) + "\r\n";
            if (!spec_.name.empty()) headers += "Ice-Name: " + spec_.name + "\r\n";
            if (!spec_.genre.empty()) headers += "Ice-Genre: " + spec_.genre + "\r\n";
            for (const std::string& s : {std::string("-method"), std::string(spec_.legacy ? "SOURCE" : "PUT"), std::string("-chunked_post"), std::string("0"),
                                         std::string("-send_expect_100"), std::string(spec_.legacy ? "0" : "1"), std::string("-tls_verify"), std::string(spec_.insecure ? "0" : "1"),
                                         std::string("-headers"), headers, std::string("-content_type"), std::string(type), std::string("-f"), std::string(fmt),
                                         "https://" + spec_.host + ":" + std::to_string(spec_.port) + spec_.mount}) a.push_back(s);
            return a;
        }
        if (!spec_.name.empty()) { a.push_back("-ice_name"); a.push_back(spec_.name); }
        if (!spec_.genre.empty()) { a.push_back("-ice_genre"); a.push_back(spec_.genre); }
        if (spec_.legacy) { a.push_back("-legacy_icecast"); a.push_back("1"); }
        for (const std::string& s : {std::string("-password"), IcecastSpec::enc(spec_.password),   /* ffmpeg puts it in a URL and decodes it again: a / or @ would break that */ std::string("-content_type"), std::string(type), std::string("-f"), std::string(fmt), spec_.url()}) a.push_back(s);
        return a;
    }

    static std::string base64(const std::string& in) {
        static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string o;
        for (size_t i = 0; i < in.size(); i += 3) {
            unsigned v = static_cast<unsigned char>(in[i]) << 16;
            if (i + 1 < in.size()) v |= static_cast<unsigned char>(in[i + 1]) << 8;
            if (i + 2 < in.size()) v |= static_cast<unsigned char>(in[i + 2]);
            o += t[(v >> 18) & 63]; o += t[(v >> 12) & 63];
            o += i + 1 < in.size() ? t[(v >> 6) & 63] : '=';
            o += i + 2 < in.size() ? t[v & 63] : '=';
        }
        return o;
    }
    // Tells the server what is playing.  On its own thread: a slow server must not hold up the audio.
    static void sendSong(IcecastSpec spec, std::string song, std::string ffmpeg) {
        std::thread([spec, song, ffmpeg] {
            if (spec.tls) {
                // No TLS of our own: ffmpeg fetches the page.  It then finds no audio in it and stops, which is fine.
                PipedChild c;
                if (c.start({ffmpeg, "-hide_banner", "-loglevel", "quiet", "-nostdin", "-tls_verify", spec.insecure ? "0" : "1", "-headers", "Authorization: Basic " + base64(spec.user + ":" + spec.password) + "\r\n",
                             "-i", "https://" + spec.host + ":" + std::to_string(spec.port) + "/admin/metadata?mount=" + IcecastSpec::enc(spec.mount) + "&mode=updinfo&song=" + IcecastSpec::enc(song),
                             "-f", "null", "-"}, PipedChild::kNeither))
                    c.wait(8000);
                return;
            }
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (::getaddrinfo(spec.host.c_str(), std::to_string(spec.port).c_str(), &hints, &res) != 0 || !res) return;
            sock_t s = ::socket(AF_INET, SOCK_STREAM, 0);
            if (s != kBadSock) {
#ifdef _WIN32
                DWORD tv = 5000;
#else
                timeval tv{5, 0};
#endif
                ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
                ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof tv);
                if (::connect(s, res->ai_addr, int(res->ai_addrlen)) == 0) {
                    std::string rq = "GET /admin/metadata?mount=" + IcecastSpec::enc(spec.mount) + "&mode=updinfo&song=" + IcecastSpec::enc(song) +
                                     " HTTP/1.0\r\nHost: " + spec.host + "\r\nUser-Agent: AirProc\r\nAuthorization: Basic " + base64(spec.user + ":" + spec.password) + "\r\n\r\n";
                    ::send(s, rq.data(), int(rq.size()), 0);
                    char b[256];
                    ::recv(s, b, sizeof b, 0);
                }
                closeSock(s);
            }
            ::freeaddrinfo(res);
        }).detach();
    }

    void run() {
        std::vector<float> f(4800 * 2);
        std::vector<int16_t> pcm(f.size());
        bool warned = false;
        while (!stop_) {
            PipedChild child;
            setState("Connecting");
            if (!child.start(command())) {
                setState("Cannot start ffmpeg");
                if (!warned) { std::fprintf(stderr, "%s: cannot start \"%s\". Install ffmpeg or give its path with --ffmpeg.\n", spec_.label().c_str(), ffmpeg_.c_str()); warned = true; }
            } else {
                auto began = std::chrono::steady_clock::now(), lastCheck = began;
                bool up = false;
                while (!stop_) {
                    size_t frames = std::min(ring_.avail() / 2, size_t(4800));
                    auto now = std::chrono::steady_clock::now();
                    if (now - lastCheck > std::chrono::milliseconds(500)) {
                        lastCheck = now;
                        if (!child.alive()) break;
                        if (!up && now - began > std::chrono::seconds(3)) {      // still running: the server took the connection
                            up = true;
                            sending_ = true;
                            setState("Sending");
                            std::printf("%s: sending %s\n", spec_.label().c_str(), spec_.detail().c_str());
                            std::fflush(stdout);
                            std::lock_guard<std::mutex> g(mu_);
                            songDirty_ = !song_.empty();
                        }
                        if (up && spec_.metadata()) {
                            std::string song;
                            { std::lock_guard<std::mutex> g(mu_); if (songDirty_) { song = song_; songDirty_ = false; } }
                            if (!song.empty()) sendSong(spec_, song, ffmpeg_);
                        }
                    }
                    if (frames < 480) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
                    ring_.read(f.data(), frames * 2);
                    for (size_t i = 0; i < frames * 2; ++i) {
                        float v = f[i] < -1.0f ? -1.0f : (f[i] > 1.0f ? 1.0f : f[i]);
                        pcm[i] = int16_t(std::lrintf(v * 32767.0f));
                    }
                    if (!child.write(pcm.data(), frames * 2 * sizeof(int16_t), 10000)) break;     // ffmpeg stuck on a dead connection: start again
                }
                sending_ = false;
                if (!stop_) {
                    ++restarts_;
                    setState(up ? "Connection lost, trying again" : spec_.tls && !spec_.insecure ? "Refused, not reachable or certificate not valid; trying again" : "Server refused or not reachable, trying again");
                    if (!warned || up) {
                        std::fprintf(stderr, "%s: %s\n", spec_.label().c_str(), up ? "connection lost; trying again every 5 seconds" :
                                     (spec_.tls && !spec_.insecure ? "could not connect (check the address, mount and password, and that the server's certificate is valid for that address); trying again every 5 seconds" :
                                     "could not connect (check the address, mount and password); trying again every 5 seconds"));
                        warned = true;
                    }
                }
            }
            for (int i = 0; i < 50 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }

    IcecastSpec spec_;
    int source_;
    std::string sourceName_, ffmpeg_;
    SampleRing ring_;
    std::thread thread_;
    std::atomic<bool> stop_{false}, sending_{false};
    std::atomic<long long> restarts_{0}, dropped_{0};
    mutable std::atomic<float> peak_{0};
    std::mutex mu_;
    std::string state_ = "Starting", song_;
    bool songDirty_ = false;
};
