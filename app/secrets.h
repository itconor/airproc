// Passwords are kept by the operating system, not in the settings files.
//
//   macOS    the login keychain (service "AirProc")
//   Windows  a file in the settings folder, encrypted with the Windows
//            account's own key (DPAPI): only that account on that PC can read it
//   others   a file in the settings folder that only the owner may read.
//            Not encrypted: there is no store every Linux system has.
//
// A name is "user@host:port/mount"; no tabs or line breaks in names.
#pragma once
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#if defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#elif defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#else
#include <sys/stat.h>
#endif

class Secrets {
public:
    // dir = the settings folder.  scope keeps a second settings folder's passwords apart.
    void open(const std::string& dir, const std::string& scope) { file_ = dir + "/secrets.txt"; service_ = scope.empty() ? "AirProc" : "AirProc (" + scope + ")"; }

    bool put(const std::string& name, const std::string& value) {
#if defined(__APPLE__)
        CFMutableDictionaryRef q = query(name);
        CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(value.data()), CFIndex(value.size()));
        CFMutableDictionaryRef change = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(change, kSecValueData, data);
        OSStatus st = SecItemUpdate(q, change);
        if (st == errSecItemNotFound) {
            CFDictionarySetValue(q, kSecValueData, data);
            st = SecItemAdd(q, nullptr);
        }
        CFRelease(change); CFRelease(data); CFRelease(q);
        return st == errSecSuccess;
#else
        std::map<std::string, std::string> all = readAll();
        std::string stored;
        if (!seal(value, stored)) return false;
        all[name] = stored;
        return writeAll(all);
#endif
    }
    bool get(const std::string& name, std::string& value) {
#if defined(__APPLE__)
        CFMutableDictionaryRef q = query(name);
        CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
        CFDictionarySetValue(q, kSecMatchLimit, kSecMatchLimitOne);
        CFTypeRef out = nullptr;
        OSStatus st = SecItemCopyMatching(q, &out);
        CFRelease(q);
        if (st != errSecSuccess || !out) return false;
        CFDataRef d = static_cast<CFDataRef>(out);
        value.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(d)), size_t(CFDataGetLength(d)));
        CFRelease(out);
        return true;
#else
        std::map<std::string, std::string> all = readAll();
        auto it = all.find(name);
        return it != all.end() && unseal(it->second, value);
#endif
    }
    void erase(const std::string& name) {
#if defined(__APPLE__)
        CFMutableDictionaryRef q = query(name);
        SecItemDelete(q);
        CFRelease(q);
#else
        std::map<std::string, std::string> all = readAll();
        if (all.erase(name)) writeAll(all);
#endif
    }

private:
    std::string file_, service_;

#if defined(__APPLE__)
    CFMutableDictionaryRef query(const std::string& name) const {
        CFMutableDictionaryRef q = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFStringRef service = CFStringCreateWithCString(nullptr, service_.c_str(), kCFStringEncodingUTF8);
        CFStringRef account = CFStringCreateWithCString(nullptr, name.c_str(), kCFStringEncodingUTF8);
        CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
        CFDictionarySetValue(q, kSecAttrService, service);
        CFDictionarySetValue(q, kSecAttrAccount, account);
        CFRelease(service); CFRelease(account);
        return q;
    }
#else
    static std::string hex(const std::string& in) {
        static const char* d = "0123456789abcdef";
        std::string o;
        for (unsigned char c : in) { o += d[c >> 4]; o += d[c & 15]; }
        return o;
    }
    static bool unhex(const std::string& in, std::string& out) {
        auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
        out.clear();
        if (in.size() % 2) return false;
        for (size_t i = 0; i < in.size(); i += 2) {
            int a = v(in[i]), b = v(in[i + 1]);
            if (a < 0 || b < 0) return false;
            out += char(a * 16 + b);
        }
        return true;
    }
#if defined(_WIN32)
    static bool seal(const std::string& plain, std::string& stored) {
        DATA_BLOB in{DWORD(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))}, out{};
        if (!CryptProtectData(&in, L"AirProc", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
        stored = hex(std::string(reinterpret_cast<char*>(out.pbData), out.cbData));
        LocalFree(out.pbData);
        return true;
    }
    static bool unseal(const std::string& stored, std::string& plain) {
        std::string raw;
        if (!unhex(stored, raw)) return false;
        DATA_BLOB in{DWORD(raw.size()), reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()))}, out{};
        if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return false;
        plain.assign(reinterpret_cast<char*>(out.pbData), out.cbData);
        LocalFree(out.pbData);
        return true;
    }
#else
    static bool seal(const std::string& plain, std::string& stored) { stored = hex(plain); return true; }
    static bool unseal(const std::string& stored, std::string& plain) { return unhex(stored, plain); }
#endif
    std::map<std::string, std::string> readAll() const {
        std::map<std::string, std::string> all;
        std::ifstream f(file_, std::ios::binary);
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && line.back() == '\r') line.pop_back();
            size_t tab = line.find('\t');
            if (tab != std::string::npos) all[line.substr(0, tab)] = line.substr(tab + 1);
        }
        return all;
    }
    bool writeAll(const std::map<std::string, std::string>& all) const {
        std::string tmp = file_ + ".tmp";
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            if (!f) return false;
#if !defined(_WIN32)
            ::chmod(tmp.c_str(), 0600);
#endif
            for (const auto& kv : all) f << kv.first << '\t' << kv.second << '\n';
            if (!f) return false;
        }
#if defined(_WIN32)
        return MoveFileExA(tmp.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
        return std::rename(tmp.c_str(), file_.c_str()) == 0;
#endif
    }
#endif
};
