// What is playing now, read from a playout system's own web interface.
//
// AzuraCast and LibreTime publish the current track as JSON, an Icecast server
// lists the title of each mount, and many other systems can give one line of
// text at a web address.  This file knows where to ask and how to read the
// answer; fetching the address is the caller's job.
#pragma once
#include <string>
#include <utility>
#include <vector>

namespace playout {

// ---- a small JSON reader: enough for the answers above ----
struct Json {
    enum Type { kNull, kBool, kNumber, kString, kArray, kObject } type = kNull;
    std::string s;                                   // string value, or the number as written
    bool b = false;
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;
    const Json& operator[](const std::string& name) const {
        static const Json none;
        for (const auto& f : fields) if (f.first == name) return f.second;
        return none;
    }
    const std::string& str() const { static const std::string e; return type == kString ? s : e; }
};

namespace detail {
inline void utf8(std::string& o, unsigned c) {
    if (c < 0x80) o += char(c);
    else if (c < 0x800) { o += char(0xC0 | (c >> 6)); o += char(0x80 | (c & 0x3F)); }
    else if (c < 0x10000) { o += char(0xE0 | (c >> 12)); o += char(0x80 | ((c >> 6) & 0x3F)); o += char(0x80 | (c & 0x3F)); }
    else { o += char(0xF0 | (c >> 18)); o += char(0x80 | ((c >> 12) & 0x3F)); o += char(0x80 | ((c >> 6) & 0x3F)); o += char(0x80 | (c & 0x3F)); }
}
struct Reader {
    const std::string& t;
    size_t i = 0;
    bool ok = true;
    explicit Reader(const std::string& text) : t(text) {}
    void ws() { while (i < t.size() && (t[i] == ' ' || t[i] == '\n' || t[i] == '\r' || t[i] == '\t')) ++i; }
    bool hex4(unsigned& v) {
        if (i + 4 > t.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = t[i++];
            v = v * 16 + unsigned(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 99);
            if (v > 0xFFFFF) return false;
        }
        return true;
    }
    bool string(std::string& o) {
        if (i >= t.size() || t[i] != '"') return false;
        for (++i; i < t.size(); ++i) {
            char c = t[i];
            if (c == '"') { ++i; return true; }
            if (c != '\\') { o += c; continue; }
            if (++i >= t.size()) return false;
            switch (t[i]) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case 'b': case 'f': o += ' '; break;
                case 'u': {
                    unsigned v, lo;
                    ++i;
                    if (!hex4(v)) return false;
                    if (v >= 0xD800 && v < 0xDC00 && i + 1 < t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                        i += 2;
                        if (!hex4(lo)) return false;
                        v = 0x10000 + ((v - 0xD800) << 10) + (lo & 0x3FF);
                    }
                    utf8(o, v);
                    --i;
                    break;
                }
                default: o += t[i];
            }
        }
        return false;
    }
    Json value(int depth) {
        Json j;
        ws();
        if (depth > 40 || i >= t.size()) { ok = false; return j; }
        char c = t[i];
        if (c == '{') {
            j.type = Json::kObject;
            ++i; ws();
            if (i < t.size() && t[i] == '}') { ++i; return j; }
            while (ok) {
                std::string name;
                ws();
                if (!string(name)) { ok = false; break; }
                ws();
                if (i >= t.size() || t[i] != ':') { ok = false; break; }
                ++i;
                Json v = value(depth + 1);
                j.fields.emplace_back(std::move(name), std::move(v));
                ws();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == '}') { ++i; break; }
                ok = false;
            }
        } else if (c == '[') {
            j.type = Json::kArray;
            ++i; ws();
            if (i < t.size() && t[i] == ']') { ++i; return j; }
            while (ok) {
                j.items.push_back(value(depth + 1));
                ws();
                if (i < t.size() && t[i] == ',') { ++i; continue; }
                if (i < t.size() && t[i] == ']') { ++i; break; }
                ok = false;
            }
        } else if (c == '"') {
            j.type = Json::kString;
            if (!string(j.s)) ok = false;
        } else if (t.compare(i, 4, "true") == 0) { j.type = Json::kBool; j.b = true; i += 4; }
        else if (t.compare(i, 5, "false") == 0) { j.type = Json::kBool; i += 5; }
        else if (t.compare(i, 4, "null") == 0) { i += 4; }
        else {
            size_t a = i;
            while (i < t.size() && (std::string("+-.eE0123456789").find(t[i]) != std::string::npos)) ++i;
            if (i == a) ok = false;
            j.type = Json::kNumber;
            j.s = t.substr(a, i - a);
        }
        return j;
    }
};
} // namespace detail

inline bool parseJson(const std::string& text, Json& out) {
    detail::Reader r(text);
    out = r.value(0);
    r.ws();
    return r.ok && r.i == text.size();
}

// ---- tidying a title ----
// Web pages' escapes (&amp; and the like), which LibreTime and Icecast put in their answers.
inline std::string unescape(const std::string& in) {
    static const std::pair<const char*, const char*> named[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&#039;", "'"}, {"&#39;", "'"}, {"&apos;", "'"}};
    std::string o;
    for (size_t i = 0; i < in.size();) {
        bool hit = false;
        if (in[i] == '&')
            for (const auto& n : named) {
                size_t len = std::char_traits<char>::length(n.first);
                if (in.compare(i, len, n.first) == 0) { o += n.second; i += len; hit = true; break; }
            }
        if (!hit) o += in[i++];
    }
    return o;
}
// One line, no control characters, no space at the ends, at most `max` bytes without cutting a character in two.
inline std::string tidy(const std::string& in, size_t max = 64) {
    std::string o;
    for (unsigned char c : in) {
        if (c < 0x20 || c == 0x7F) { if (!o.empty() && o.back() != ' ') o += ' '; }
        else if (c == ' ' && (o.empty() || o.back() == ' ')) {}
        else o += char(c);
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    if (o.size() > max) {
        size_t n = max;
        while (n > 0 && (static_cast<unsigned char>(o[n]) & 0xC0) == 0x80) --n;
        o.resize(n);
        while (!o.empty() && o.back() == ' ') o.pop_back();
    }
    return o;
}
inline std::string join(const std::string& artist, const std::string& title) {
    return artist.empty() ? title : title.empty() ? artist : artist + " - " + title;
}

// ---- the systems ----
// kind: "azuracast", "libretime", "icecast" or "text".
//   base     the server's address, e.g. https://radio.example.org   (text: the whole address)
//   station  azuracast: the station's short name or number;  icecast: the mount, e.g. /live
inline bool known(const std::string& kind) { return kind == "azuracast" || kind == "libretime" || kind == "icecast" || kind == "text"; }

inline std::string address(const std::string& kind, std::string base, const std::string& station) {
    if (kind == "text") return base;
    while (!base.empty() && base.back() == '/') base.pop_back();
    if (kind == "azuracast") {
        std::string enc;
        for (unsigned char c : station) {                       // a short name is letters, digits, - and _; anything else is escaped
            static const char* hex = "0123456789ABCDEF";
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') enc += char(c);
            else { enc += '%'; enc += hex[c >> 4]; enc += hex[c & 15]; }
        }
        return base + "/api/nowplaying/" + enc;
    }
    if (kind == "libretime") return base + "/api/live-info";
    if (kind == "icecast") return base + "/status-json.xsl";
    return "";
}

// The address as it may be shown in a log: without a user:password@ part and without what follows a ?.
inline std::string forLog(std::string url) {
    size_t q = url.find('?');
    if (q != std::string::npos) url = url.substr(0, q) + "?…";
    size_t scheme = url.find("://"), at = url.find('@');
    size_t slash = url.find('/', scheme == std::string::npos ? 0 : scheme + 3);
    if (scheme != std::string::npos && at != std::string::npos && (slash == std::string::npos || at < slash)) url.erase(scheme + 3, at - scheme - 2);
    return url;
}

// Reads the answer.  True with `text` set (empty = nothing is playing); false with `err` saying why not.
inline bool read(const std::string& kind, const std::string& body, const std::string& station, std::string& text, std::string& err) {
    text.clear();
    err.clear();
    if (kind == "text") {
        std::string line = body.substr(0, body.find_first_of("\r\n"));
        if (line.find('<') != std::string::npos && line.find('>') != std::string::npos) { err = "the address gave a web page, not a line of text"; return false; }
        text = tidy(unescape(line));
        return true;
    }
    if (kind == "libretime" && body.compare(0, 19, "You are not allowed") == 0) { err = "LibreTime refused: switch on the public API in its settings (General, Public LibreTime API)"; return false; }
    Json j;
    if (!parseJson(body, j)) { err = "the answer could not be read (it is not the data this system normally gives)"; return false; }
    if (kind == "azuracast") {
        if (j.type == Json::kArray) { err = "give the station's short name: this address lists every station"; return false; }
        const Json& np = j["now_playing"];
        if (np.type != Json::kObject) {
            const std::string& m = j["message"].str();
            err = m.empty() ? "no now-playing data in the answer" : "AzuraCast says: " + tidy(m, 120);
            return false;
        }
        const Json& song = np["song"];
        std::string t = join(song["artist"].str(), song["title"].str());
        if (t.empty()) t = song["text"].str();
        text = tidy(t);
        return true;
    }
    if (kind == "libretime") {
        // /api/live-info: "current" holds the item on air, or is null between items.
        const Json* cur = &j["current"];
        if (cur->type != Json::kObject && j["tracks"].type == Json::kObject) cur = &j["tracks"]["current"];      // the layout of /api/live-info-v2
        if (cur->type != Json::kObject) {
            if (j["current"].type == Json::kNull && (j["schedulerTime"].type != Json::kNull || j["next"].type != Json::kNull || j["station"].type != Json::kNull)) return true;
            err = "no now-playing data in the answer (is the public API switched on in LibreTime's settings?)";
            return false;
        }
        const Json& md = (*cur)["metadata"];
        std::string t = join(md["artist_name"].str(), md["track_title"].str());
        if (t.empty()) t = (*cur)["name"].str();
        t = tidy(unescape(t));
        if (t.compare(0, 2, "- ") == 0) t.erase(0, 2);                      // no artist: LibreTime writes " - Title"
        if (t.size() >= 2 && t.compare(t.size() - 2, 2, " -") == 0) t.erase(t.size() - 2);
        text = t;
        return true;
    }
    if (kind == "icecast") {
        const Json& src = j["icestats"]["source"];
        std::string mount = station;
        if (!mount.empty() && mount[0] != '/') mount = "/" + mount;
        auto mountOf = [](const Json& s) {
            const std::string& u = s["listenurl"].str();
            size_t a = u.find("://");
            a = u.find('/', a == std::string::npos ? 0 : a + 3);
            return a == std::string::npos ? std::string() : u.substr(a);
        };
        const Json* pick = nullptr;
        if (src.type == Json::kObject) { if (mount.empty() || mountOf(src) == mount) pick = &src; }
        else if (src.type == Json::kArray) {
            for (const Json& s : src.items) if (!mount.empty() && mountOf(s) == mount) pick = &s;
            if (!pick && mount.empty() && src.items.size() == 1) pick = &src.items[0];
            if (!pick && mount.empty() && src.items.size() > 1) { err = "the server has several mounts: say which one"; return false; }
        }
        if (j["icestats"].type != Json::kObject) { err = "the answer is not an Icecast status page"; return false; }
        if (!pick) { err = mount.empty() ? "nothing is being sent to the server" : "nothing is being sent to the mount " + mount; return false; }
        std::string t = join((*pick)["artist"].str(), (*pick)["title"].str());
        if (t.empty()) t = (*pick)["yp_currently_playing"].str();
        text = tidy(unescape(t));
        return true;
    }
    err = "unknown system";
    return false;
}

} // namespace playout
