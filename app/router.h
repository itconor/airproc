// Input routing: several inputs in priority order, silence detection on each,
// and a folder of backup audio files that goes to air when every input is
// silent.  The highest-priority input that has audio is the one on air.
#pragma once
#include "audio_io.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Decodes a whole audio file (WAV, MP3, FLAC) to 48 kHz stereo.
inline bool decodeFile(const std::string& path, std::vector<float>& l, std::vector<float>& r, std::string& err, size_t maxFrames) {
    ma_decoder_config c = ma_decoder_config_init(ma_format_f32, 2, 48000);
    ma_decoder d;
    if (ma_decoder_init_file(path.c_str(), &c, &d) != MA_SUCCESS) { err = "cannot read " + path + " (WAV, MP3 and FLAC are supported)"; return false; }
    std::vector<float> buf(4096 * 2);
    for (;;) {
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&d, buf.data(), 4096, &got);
        if (!got) break;
        for (ma_uint64 i = 0; i < got; ++i) { l.push_back(buf[2 * i]); r.push_back(buf[2 * i + 1]); }
        if (l.size() >= maxFrames) { err = "only the first part of " + path + " was loaded"; break; }
    }
    ma_decoder_uninit(&d);
    if (l.size() < 4800) { err = path + " is too short"; return false; }
    return true;
}

// Plays the audio files in a folder one after another, in name order, for
// ever.  Decoding runs in its own thread so the processing thread never
// waits on the disk.  The folder is read again after every track, so files
// can be added or removed while running.
class BackupPlayer {
public:
    explicit BackupPlayer(std::string dir) : dir_(std::move(dir)), ring_(kCap) {
        thread_ = std::thread([this] { run(); });
    }
    ~BackupPlayer() {
        stop_ = true;
        if (thread_.joinable()) thread_.join();
    }
    bool pull(float* l, float* r, size_t n) {
        tmp_.resize(n * 2);
        if (!ring_.read(tmp_.data(), n * 2)) { std::fill(l, l + n, 0.0f); std::fill(r, r + n, 0.0f); return false; }
        for (size_t i = 0; i < n; ++i) { l[i] = tmp_[2 * i]; r[i] = tmp_[2 * i + 1]; }
        return true;
    }
    std::string track() { std::lock_guard<std::mutex> g(mu_); return track_; }
    int files() { std::lock_guard<std::mutex> g(mu_); return files_; }
    // Half a second or more decoded and waiting: it could go to air now.
    bool ready() { return ring_.avail() >= 48000; }
    // Why it cannot play, when it cannot: no files, or the last file would not open.
    std::string problem() { std::lock_guard<std::mutex> g(mu_); return problem_; }
    const std::string& dir() const { return dir_; }

    static std::vector<std::string> list(const std::string& dir) {
        std::vector<std::string> v;
        std::error_code ec;
        for (std::filesystem::directory_iterator it(std::filesystem::path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            std::string n = it->path().filename().string(), low = n;
            for (char& c : low) c = char(std::tolower(static_cast<unsigned char>(c)));
            size_t dot = low.rfind('.');
            if (n.empty() || n[0] == '.' || dot == std::string::npos) continue;
            std::string ext = low.substr(dot);
            if (ext == ".mp3" || ext == ".wav" || ext == ".flac") v.push_back(n);
        }
        std::sort(v.begin(), v.end());
        return v;
    }

private:
    static constexpr size_t kCap = 48000 * 2 * 2;      // two seconds decoded ahead

    void run() {
        std::string last;
        std::vector<float> buf(2048 * 2);
        while (!stop_) {
            std::vector<std::string> v = list(dir_);
            { std::lock_guard<std::mutex> g(mu_); files_ = int(v.size()); if (v.empty()) { track_.clear(); problem_ = "no MP3, WAV or FLAC files in " + dir_; } }
            if (v.empty()) { for (int i = 0; i < 20 && !stop_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
            auto it = std::upper_bound(v.begin(), v.end(), last);
            std::string name = it == v.end() ? v.front() : *it;
            last = name;
            ma_decoder_config c = ma_decoder_config_init(ma_format_f32, 2, 48000);
            ma_decoder d;
            if (ma_decoder_init_file((dir_ + "/" + name).c_str(), &c, &d) != MA_SUCCESS) {
                std::fprintf(stderr, "backup: cannot read %s, skipping\n", name.c_str());
                { std::lock_guard<std::mutex> g(mu_); problem_ = "cannot read " + name; }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            { std::lock_guard<std::mutex> g(mu_); track_ = name; }
            bool gotAny = false;
            while (!stop_) {
                if (kCap - ring_.avail() < buf.size()) { std::this_thread::sleep_for(std::chrono::milliseconds(15)); continue; }
                ma_uint64 got = 0;
                ma_decoder_read_pcm_frames(&d, buf.data(), 2048, &got);
                if (!got) break;
                ring_.write(buf.data(), size_t(got) * 2);
                if (!gotAny) { gotAny = true; std::lock_guard<std::mutex> g(mu_); problem_.clear(); }
            }
            ma_decoder_uninit(&d);
            if (!gotAny) {                              // opened, but no audio came out of it
                { std::lock_guard<std::mutex> g(mu_); problem_ = "no audio in " + name; }
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
        }
    }

    std::string dir_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    SampleRing ring_;
    std::mutex mu_;
    std::string track_, problem_;
    int files_ = 0;
    std::vector<float> tmp_;
};

class Router {
public:
    struct Settings {
        double silenceDb = -50;     // below this an input counts as silent
        double silenceSecs = 10;    // silent this long -> fail over
        double returnSecs = 5;      // audio back this long -> return
        int force = -1;             // -1 automatic, else the index held on air
        int chainSrc[3] = {-1, -1, -1};   // per processing chain (FM, DAB, Streaming): -1 = the on-air programme, else that input
    };
    // Put right at the input, before anything listens to it: level, balance,
    // which channel is which, and polarity.
    struct Fix {
        double trimDb = 0;          // gain on both channels
        double balanceDb = 0;       // above 0 the left is turned down by this much, below 0 the right
        int channels = 0;           // 0 stereo, 1 left and right swapped, 2 left on both, 3 right on both, 4 mono (left + right)
        bool invL = false, invR = false;   // polarity turned over
        bool plain() const { return trimDb == 0 && balanceDb == 0 && channels == 0 && !invL && !invR; }
        bool operator==(const Fix& o) const { return trimDb == o.trimDb && balanceDb == o.balanceDb && channels == o.channels && invL == o.invL && invR == o.invR; }
    };
    struct Row {
        std::string name, kind;
        double levelDb = -120, silentFor = 0;
        bool failed = false, onAir = false;
        Fix fix;
    };
    struct Status {
        std::vector<Row> rows;      // inputs in priority order; the backup folder, if any, is last
        std::vector<std::string> events;
        Settings settings;
        std::string onAir, backupTrack;
        bool backupFailed = false;  // the backup folder cannot deliver audio (on air: it has run dry)
        std::string backupProblem;  // why, when it is known
        int chainNow[3] = {-1, -1, -1};   // what each chain is really fed from: -1 = the on-air programme
        int backupFiles = -1;       // -1 = no backup folder
    };
    using Pull = std::function<bool(float*, float*, size_t)>;

    void add(const std::string& name, const std::string& kind, Pull pull) {
        Input in;
        in.name = name; in.kind = kind; in.pull = std::move(pull);
        in_.push_back(std::move(in));
    }
    void setFix(size_t idx, const Fix& f) { std::lock_guard<std::mutex> g(mu_); if (idx < in_.size()) in_[idx].want = f; }
    void setBackup(BackupPlayer* b) { backup_ = b; }
    size_t inputs() const { return in_.size(); }
    void set(const Settings& s) { std::lock_guard<std::mutex> g(mu_); s_ = s; }
    Settings settings() { std::lock_guard<std::mutex> g(mu_); return s_; }

    // Fills l/r with n frames of whichever input is on air.
    void process(float* l, float* r, size_t n) {
        Settings s;
        { std::lock_guard<std::mutex> g(mu_); s = s_; for (Input& in : in_) in.next = in.want; }
        const double dt = double(n) / 48000.0;
        const float thr = float(std::pow(10.0, s.silenceDb / 20.0));
        const int nIn = int(in_.size()), backupIdx = backup_ ? nIn : -1;
        if (!nIn && !backup_) {                         // nothing set up yet: silence
            std::fill(l, l + n, 0.0f);
            std::fill(r, r + n, 0.0f);
            return;
        }

        for (Input& in : in_) {
            in.l.resize(n); in.r.resize(n);
            if (!in.pull(in.l.data(), in.r.data(), n)) { std::fill(in.l.begin(), in.l.end(), 0.0f); std::fill(in.r.begin(), in.r.end(), 0.0f); }
            if (!in.next.plain() || !in.fix.plain()) {          // a change glides in over this block
                const bool same = in.next == in.fix;
                const Lin a = linOf(in.fix), b = linOf(in.next);
                for (size_t i = 0; i < n; ++i) {
                    float t = float(i + 1) / float(n), al = in.l[i], ar = in.r[i], bl = al, br = ar;
                    applyFix(a, al, ar);
                    if (same) { in.l[i] = al; in.r[i] = ar; continue; }
                    applyFix(b, bl, br);
                    in.l[i] = al * (1 - t) + bl * t; in.r[i] = ar * (1 - t) + br * t;
                }
                in.fix = in.next;
            }
            float pk = 0;
            for (size_t i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(in.l[i]), std::fabs(in.r[i])));
            in.level = std::max(pk, in.level * 0.97f);
            if (pk < thr) {
                in.quiet += dt;
                if (in.quiet > 1.0) in.good = 0;
                if (in.quiet >= s.silenceSecs) in.failed = true;
            } else {
                in.quiet = 0;
                in.good += dt;
                if (in.good >= s.returnSecs) in.failed = false;
            }
        }

        int want = 0;
        std::string why;
        if (s.force >= 0 && s.force < nIn + (backup_ ? 1 : 0)) { want = s.force; why = "held by the engineer"; }
        else {
            want = -1;
            for (int i = 0; i < nIn && want < 0; ++i) if (!in_[size_t(i)].failed) want = i;
            if (want < 0) want = backup_ ? backupIdx : cur_ < nIn ? cur_ : 0;
        }

        bool needBackup = backup_ && (want == backupIdx || cur_ == backupIdx);
        if (needBackup) {
            bl_.resize(n); br_.resize(n);
            if (backup_->pull(bl_.data(), br_.data(), n)) backupDry_ = 0;
            else backupDry_ += dt;
            float pk = 0;
            for (size_t i = 0; i < n; ++i) pk = std::max(pk, std::max(std::fabs(bl_[i]), std::fabs(br_[i])));
            backupLevel_ = std::max(pk, backupLevel_ * 0.97f);
        } else {
            backupLevel_ = 0;
            if (backup_) { if (backup_->ready()) backupDry_ = 0; else backupDry_ += dt; }
        }

        auto src = [&](int idx, bool right) -> const float* {
            if (idx == backupIdx) return right ? br_.data() : bl_.data();
            return right ? in_[size_t(idx)].r.data() : in_[size_t(idx)].l.data();
        };
        if (want == cur_) {
            std::copy(src(cur_, false), src(cur_, false) + n, l);
            std::copy(src(cur_, true), src(cur_, true) + n, r);
        } else {                                        // crossfade over this block
            const float *al = src(cur_, false), *ar = src(cur_, true), *bl = src(want, false), *br = src(want, true);
            for (size_t i = 0; i < n; ++i) {
                float t = float(i + 1) / float(n);
                l[i] = al[i] * (1 - t) + bl[i] * t;
                r[i] = ar[i] * (1 - t) + br[i] * t;
            }
            if (why.empty()) {
                if (cur_ < nIn && in_[size_t(cur_)].failed) why = in_[size_t(cur_)].name + " silent for " + secs(in_[size_t(cur_)].quiet);
                else if (want < nIn) why = "audio is back";
            }
            std::lock_guard<std::mutex> g(mu_);
            note("On air: " + nameOf(want) + (why.empty() ? "" : " (" + why + ")"));
            cur_ = want;
        }

        std::lock_guard<std::mutex> g(mu_);
        snap_.resize(in_.size() + (backup_ ? 1 : 0));
        for (size_t i = 0; i < in_.size(); ++i) {
            Row& row = snap_[i];
            row.name = in_[i].name; row.kind = in_[i].kind;
            row.levelDb = in_[i].level < 1e-6f ? -120.0 : 20.0 * std::log10(double(in_[i].level));
            row.silentFor = in_[i].quiet; row.failed = in_[i].failed; row.onAir = int(i) == cur_;
            row.fix = in_[i].want;
        }
        if (backup_) {
            Row& row = snap_.back();
            row.name = "Backup folder"; row.kind = "backup";
            row.levelDb = backupLevel_ < 1e-6f ? -120.0 : 20.0 * std::log10(double(backupLevel_));
            // Judged by whether the player delivers audio, not by its level, so a
            // quiet start to a good track is not a fault.
            row.silentFor = 0; row.failed = backupDry_ >= 2.0; row.onAir = cur_ == backupIdx;
        }
    }

    // After process(): where chain k's audio is.  A chain given its own input
    // gets it while it has audio, and the on-air programme when it is silent.
    void chainFeed(int k, const float* progL, const float* progR, size_t n, const float*& l, const float*& r) {
        int want;
        { std::lock_guard<std::mutex> g(mu_); want = s_.chainSrc[k]; }
        if (want < 0 || want >= int(in_.size()) || in_[size_t(want)].failed) want = -1;
        auto src = [&](int idx, bool right) { return idx < 0 ? (right ? progR : progL) : (right ? in_[size_t(idx)].r.data() : in_[size_t(idx)].l.data()); };
        int was = chainCur_[k];
        if (was >= int(in_.size())) was = -1;
        if (want == was) { l = src(want, false); r = src(want, true); }
        else {                                          // crossfade over this block
            cl_[k].resize(n); cr_[k].resize(n);
            const float *al = src(was, false), *ar = src(was, true), *bl = src(want, false), *br = src(want, true);
            for (size_t i = 0; i < n; ++i) {
                float t = float(i + 1) / float(n);
                cl_[k][i] = al[i] * (1 - t) + bl[i] * t;
                cr_[k][i] = ar[i] * (1 - t) + br[i] * t;
            }
            l = cl_[k].data(); r = cr_[k].data();
            static const char* names[3] = {"FM", "DAB", "Streaming"};
            std::lock_guard<std::mutex> g(mu_);
            note(std::string(names[k]) + " processing: " + (want < 0 ? std::string(s_.chainSrc[k] >= 0 ? "its input is silent, taking the on-air programme" : "the on-air programme") : in_[size_t(want)].name));
        }
        chainCur_[k] = want;
        std::lock_guard<std::mutex> g(mu_);
        chainNow_[k] = want;
    }

    Status status() {
        Status st;
        std::lock_guard<std::mutex> g(mu_);
        st.rows = snap_;
        st.events.assign(events_.begin(), events_.end());
        st.settings = s_;
        for (int k = 0; k < 3; ++k) st.chainNow[k] = chainNow_[k];
        for (const Row& row : st.rows) if (row.onAir) st.onAir = row.name;
        if (backup_) {
            st.backupTrack = backup_->track(); st.backupFiles = backup_->files();
            st.backupFailed = !snap_.empty() && snap_.back().failed;
            if (st.backupFailed) { st.backupProblem = backup_->problem(); if (st.backupProblem.empty()) st.backupProblem = "it is not delivering audio"; }
        }
        return st;
    }

private:
    struct Input {
        std::string name, kind;
        Pull pull;
        std::vector<float> l, r;
        float level = 0;
        double quiet = 0, good = 0;
        bool failed = false;
        Fix want, next, fix;        // asked for (under mu_), taken for this block, in use
    };
    struct Lin { int channels; float gl, gr; };          // a Fix worked out once for a block
    static Lin linOf(const Fix& f) {
        float g = float(std::pow(10.0, f.trimDb / 20.0));
        float gl = f.balanceDb > 0 ? g * float(std::pow(10.0, -f.balanceDb / 20.0)) : g;
        float gr = f.balanceDb < 0 ? g * float(std::pow(10.0, f.balanceDb / 20.0)) : g;
        return {f.channels, f.invL ? -gl : gl, f.invR ? -gr : gr};
    }
    static inline void applyFix(const Lin& f, float& l, float& r) {
        float a = l, b = r;
        switch (f.channels) {
            case 1: l = b; r = a; break;
            case 2: r = a; break;
            case 3: l = b; break;
            case 4: l = r = 0.5f * (a + b); break;
            default: break;
        }
        l *= f.gl; r *= f.gr;
    }
    static std::string secs(double s) { char b[32]; std::snprintf(b, sizeof b, "%.0f s", s); return b; }
    std::string nameOf(int idx) const { return idx < int(in_.size()) ? in_[size_t(idx)].name : "Backup folder"; }
    void note(const std::string& text) {                // mu_ held
        char t[16];
        std::time_t now = std::time(nullptr);
        std::tm tmv;
#ifdef _WIN32
        localtime_s(&tmv, &now);
#else
        localtime_r(&now, &tmv);
#endif
        std::strftime(t, sizeof t, "%H:%M:%S", &tmv);
        events_.push_front(std::string(t) + "  " + text);
        if (events_.size() > 30) events_.pop_back();
        std::printf("%s  %s\n", t, text.c_str());
        std::fflush(stdout);
    }

    std::vector<Input> in_;
    BackupPlayer* backup_ = nullptr;
    std::vector<float> bl_, br_;
    float backupLevel_ = 0;
    double backupDry_ = 0;                              // seconds the backup player has had nothing to give
    int cur_ = 0;
    int chainCur_[3] = {-1, -1, -1}, chainNow_[3] = {-1, -1, -1};
    std::vector<float> cl_[3], cr_[3];
    std::mutex mu_;
    Settings s_;
    std::vector<Row> snap_;
    std::deque<std::string> events_;
};
