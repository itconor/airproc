// A helper program (ffmpeg) run as a child process, either fed through its
// standard input or read from its standard output.  No shell is involved:
// the arguments are passed as they are.
#pragma once
#include "airproc/winquote.h"
#include <cerrno>
#include <chrono>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

class PipedChild {
public:
    enum Mode { kFeed, kRead, kNeither };
    ~PipedChild() { stop(); }

    bool start(const std::vector<std::string>& argv, Mode mode = kFeed) {
        stop();
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE childIn = nullptr, childOut = nullptr, nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
        HANDLE rd = nullptr, wr = nullptr;
        if (mode != kNeither) {
            if (!CreatePipe(&rd, &wr, &sa, 1 << 16)) return false;
            if (mode == kFeed) { childIn = rd; pipe_ = wr; } else { childOut = wr; pipe_ = rd; }
            SetHandleInformation(pipe_, HANDLE_FLAG_INHERIT, 0);
        }
        std::string cmd;
        for (const std::string& a : argv) { if (!cmd.empty()) cmd += ' '; cmd += airproc::winQuote(a); }
        STARTUPINFOEXA sx{};
        STARTUPINFOA& si = sx.StartupInfo;
        si.cb = sizeof sx;
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = childIn ? childIn : nul;
        si.hStdOutput = childOut ? childOut : (mode == kNeither ? nul : GetStdHandle(STD_OUTPUT_HANDLE));
        si.hStdError = mode == kNeither ? nul : GetStdHandle(STD_ERROR_HANDLE);
        PROCESS_INFORMATION pi{};
        std::vector<char> line(cmd.begin(), cmd.end());
        line.push_back(0);
        // Without a list the helper would be handed every inheritable handle
        // this program has open at that moment: sockets, other helpers' pipes
        // (which then never close) and files.  So it is given exactly its
        // three standard handles.  Each may be in the list once, and must be
        // inheritable.
        std::vector<HANDLE> pass;
        for (HANDLE h : {si.hStdInput, si.hStdOutput, si.hStdError}) {
            if (!h || h == INVALID_HANDLE_VALUE) continue;
            bool have = false;
            for (HANDLE x : pass) if (x == h) have = true;
            DWORD flags = 0;
            if (!have && GetHandleInformation(h, &flags) && (flags & HANDLE_FLAG_INHERIT)) pass.push_back(h);
        }
        std::vector<char> attrMem;
        LPPROC_THREAD_ATTRIBUTE_LIST attrs = nullptr;
        SIZE_T need = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &need);
        if (need && !pass.empty()) {
            attrMem.resize(need);
            attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrMem.data());
            if (!InitializeProcThreadAttributeList(attrs, 1, 0, &need)) attrs = nullptr;
            else if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, pass.data(), pass.size() * sizeof(HANDLE), nullptr, nullptr)) { DeleteProcThreadAttributeList(attrs); attrs = nullptr; }
        }
        BOOL ok = FALSE;
        if (attrs) {
            sx.lpAttributeList = attrs;
            ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si, &pi);
            DeleteProcThreadAttributeList(attrs);
        }
        if (!ok) {                                                 // the list could not be made (or was refused): start it the plain way
            sx.lpAttributeList = nullptr;
            si.cb = sizeof si;
            line.assign(cmd.begin(), cmd.end());
            line.push_back(0);
            ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        }
        if (childIn) CloseHandle(childIn);
        if (childOut) CloseHandle(childOut);
        if (nul && nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!ok) { if (pipe_) CloseHandle(pipe_); pipe_ = nullptr; return false; }
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        return true;
#else
        int fds[2] = {-1, -1};
        if (mode != kNeither && ::pipe(fds) != 0) return false;
        std::vector<char*> args;
        for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
        args.push_back(nullptr);
        pid_ = ::fork();
        if (pid_ < 0) { if (fds[0] >= 0) { ::close(fds[0]); ::close(fds[1]); } return false; }
        if (pid_ == 0) {
            int nul = ::open("/dev/null", O_RDWR);
            ::dup2(mode == kFeed ? fds[0] : nul, 0);
            if (mode == kRead) ::dup2(fds[1], 1);
            if (mode == kNeither) { ::dup2(nul, 1); ::dup2(nul, 2); }
            for (int fd = 3; fd < 1024; ++fd) ::close(fd);        // none of our sockets or devices
            ::execvp(args[0], args.data());
            ::_exit(127);
        }
        if (mode == kFeed) { ::close(fds[0]); pipe_ = fds[1]; }
        else if (mode == kRead) { ::close(fds[1]); pipe_ = fds[0]; }
        return true;
#endif
    }

    // The same, giving up when the program has taken nothing for `ms`: a
    // helper stuck on a dead network connection must not hold its feeder for
    // ever.  (On Windows the wait cannot be bounded here; ffmpeg is given its
    // own network time limit instead and ends by itself.)
    bool write(const void* p, size_t n, int ms) {
#ifdef _WIN32
        (void)ms;
        return write(p, n);
#else
        if (pipe_ < 0) return false;
        if (!nonBlocking_) { ::fcntl(pipe_, F_SETFL, ::fcntl(pipe_, F_GETFL) | O_NONBLOCK); nonBlocking_ = true; }
        const char* c = static_cast<const char*>(p);
        auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (n) {
            ssize_t w = ::write(pipe_, c, n);
            if (w > 0) { c += w; n -= size_t(w); continue; }
            if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
            auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
            if (left <= 0) return false;
            pollfd pf{pipe_, POLLOUT, 0};
            ::poll(&pf, 1, int(left < 200 ? left : 200));
        }
        return true;
#endif
    }

    bool write(const void* p, size_t n) {
        const char* c = static_cast<const char*>(p);
#ifdef _WIN32
        if (!pipe_) return false;
        while (n) { DWORD w = 0; if (!WriteFile(pipe_, c, DWORD(n), &w, nullptr) || !w) return false; c += w; n -= w; }
#else
        if (pipe_ < 0) return false;
        while (n) { ssize_t w = ::write(pipe_, c, n); if (w <= 0) return false; c += w; n -= size_t(w); }
#endif
        return true;
    }

    // Up to n bytes.  0 = nothing arrived within the time, -1 = the program has closed its output.
    long read(void* p, size_t n, int timeoutMs) {
#ifdef _WIN32
        if (!pipe_) return -1;
        for (int waited = 0;; waited += 10) {
            DWORD avail = 0;
            if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr)) return -1;
            if (avail) { DWORD got = 0; if (!ReadFile(pipe_, p, DWORD(n < avail ? n : avail), &got, nullptr)) return -1; return long(got); }
            if (waited >= timeoutMs) return 0;
            Sleep(10);
        }
#else
        if (pipe_ < 0) return -1;
        pollfd pf{pipe_, POLLIN, 0};
        int r = ::poll(&pf, 1, timeoutMs);
        if (r == 0) return 0;
        if (r < 0) return -1;
        ssize_t got = ::read(pipe_, p, n);
        return got <= 0 ? -1 : long(got);
#endif
    }

    bool alive() {
#ifdef _WIN32
        return proc_ && WaitForSingleObject(proc_, 0) == WAIT_TIMEOUT;
#else
        if (pid_ <= 0) return false;
        int st;
        if (::waitpid(pid_, &st, WNOHANG) == pid_) { pid_ = -1; code_ = WIFEXITED(st) ? WEXITSTATUS(st) : 1; return false; }
        return true;
#endif
    }
    // Waits for it to finish by itself; its exit code, or -1 if it is still running.
    int wait(int ms) {
#ifdef _WIN32
        if (!proc_) return -1;
        if (WaitForSingleObject(proc_, DWORD(ms)) == WAIT_TIMEOUT) return -1;
        DWORD code = 1;
        GetExitCodeProcess(proc_, &code);
        return int(code);
#else
        for (int t = 0; t <= ms; t += 20) {
            if (!alive()) return code_;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return -1;
#endif
    }

    void stop() {
#ifdef _WIN32
        if (pipe_) { CloseHandle(pipe_); pipe_ = nullptr; }
        if (proc_) {
            if (WaitForSingleObject(proc_, 1000) == WAIT_TIMEOUT) TerminateProcess(proc_, 1);
            CloseHandle(proc_);
            proc_ = nullptr;
        }
#else
        if (pipe_ >= 0) { ::close(pipe_); pipe_ = -1; nonBlocking_ = false; }
        if (pid_ > 0) {
            int st;
            for (int i = 0; i < 10 && ::waitpid(pid_, &st, WNOHANG) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (::waitpid(pid_, &st, WNOHANG) == 0) { ::kill(pid_, SIGKILL); ::waitpid(pid_, &st, 0); }
            pid_ = -1;
        }
#endif
    }

private:
#ifdef _WIN32
    static void closeAll(HANDLE a, HANDLE b, HANDLE c) { for (HANDLE h : {a, b, c}) if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    HANDLE pipe_ = nullptr, proc_ = nullptr;
#else
    int pipe_ = -1, code_ = 1;
    bool nonBlocking_ = false;
    pid_t pid_ = -1;
#endif
};
