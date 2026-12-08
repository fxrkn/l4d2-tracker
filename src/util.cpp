#include "util.h"
#include "i18n.h"

#include <windows.h>
#include <cstdio>
#include <ctime>

static const uint64_t kSteamId64Base = 76561197960265728ULL;

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

int64_t NowUnix() { return (int64_t)time(nullptr); }

static std::string FormatTime(int64_t t, const char* fmt) {
    if (t <= 0) return "-";
    time_t tt = (time_t)t;
    tm lt{};
    localtime_s(&lt, &tt);
    char buf[64];
    strftime(buf, sizeof(buf), fmt, &lt);
    return buf;
}

std::string FormatDate(int64_t t) { return FormatTime(t, "%Y-%m-%d %H:%M"); }
std::string FormatDay(int64_t t) { return FormatTime(t, "%Y-%m-%d"); }

std::string FormatAgo(int64_t t) {
    if (t <= 0) return "-";
    int64_t d = NowUnix() - t;
    char buf[64];
    if (d < 60) return T("just now");
    if (d < 3600) snprintf(buf, sizeof(buf), T("%lld min ago"), d / 60);
    else if (d < 86400) snprintf(buf, sizeof(buf), T("%lld h ago"), d / 3600);
    else if (d < 86400LL * 30) snprintf(buf, sizeof(buf), T("%lld days ago"), d / 86400);
    else if (d < 86400LL * 365) snprintf(buf, sizeof(buf), T("%lld months ago"), d / (86400LL * 30));
    else snprintf(buf, sizeof(buf), T("%lld years ago"), d / (86400LL * 365));
    return buf;
}

std::string FormatDuration(int64_t s) {
    if (s < 0) s = 0;
    char buf[64];
    if (s < 60) snprintf(buf, sizeof(buf), "%lld s", s);
    else if (s < 3600) snprintf(buf, sizeof(buf), T("%lld min"), s / 60);
    else snprintf(buf, sizeof(buf), T("%lld h %lld min"), s / 3600, (s % 3600) / 60);
    return buf;
}

uint64_t ParseSteamId(const std::string& s) {
    unsigned x = 0, y = 0, z = 0;
    if (sscanf_s(s.c_str(), "STEAM_%u:%u:%u", &x, &y, &z) == 3)
        return kSteamId64Base + (uint64_t)z * 2 + y;
    if (sscanf_s(s.c_str(), "[U:1:%u]", &z) == 1 && z != 0)
        return kSteamId64Base + z;
    return 0;
}

uint64_t GetSelfSteamId() {
    DWORD account = 0, size = sizeof(account);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam\\ActiveProcess", L"ActiveUser",
                     RRF_RT_REG_DWORD, nullptr, &account, &size) == ERROR_SUCCESS && account != 0)
        return kSteamId64Base + account;
    return 0;
}

std::string ExeDir() {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring w(path, n);
    size_t slash = w.find_last_of(L"\\/");
    if (slash != std::wstring::npos) w.resize(slash);
    return Narrow(w);
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// Length of the valid UTF-8 sequence starting at s[i], or 0 if it isn't one.
static size_t Utf8SequenceLength(const std::string& s, size_t i) {
    unsigned char c = (unsigned char)s[i];
    size_t len;
    uint32_t cp;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
    else return 0;
    if (i + len > s.size()) return 0;
    for (size_t k = 1; k < len; ++k) {
        unsigned char cc = (unsigned char)s[i + k];
        if ((cc & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (cc & 0x3F);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) || (cp >= 0xD800 && cp <= 0xDFFF))
        return 0;
    return len;
}

std::string FixTextEncoding(const std::string& s) {
    bool clean = true;
    for (size_t i = 0; i < s.size() && clean;) {
        if ((unsigned char)s[i] < 0x80) { ++i; continue; }
        size_t len = Utf8SequenceLength(s, i);
        if (!len) clean = false;
        i += len;
    }
    if (clean) return s;

    std::string out;
    out.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size();) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { out += (char)c; ++i; continue; }
        size_t len = Utf8SequenceLength(s, i);
        if (len) { out.append(s, i, len); i += len; continue; }
        wchar_t w = 0;
        if (MultiByteToWideChar(1254, 0, (const char*)&c, 1, &w, 1) == 1 && w) out += Narrow(std::wstring(1, w));
        else out += '?';
        ++i;
    }
    return out;
}

uint32_t NextCodePoint(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i];
    size_t len = c < 0x80 ? 0 : Utf8SequenceLength(s, i);
    if (!len) { ++i; return c; }
    uint32_t cp = len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
    for (size_t k = 1; k < len; ++k) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
    i += len;
    return cp;
}

bool HasCjk(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        uint32_t cp = NextCodePoint(s, i);
        if ((cp >= 0x2E80 && cp <= 0x9FFF) ||    // CJK radicals, punctuation, kana, ideographs
            (cp >= 0xAC00 && cp <= 0xD7AF) ||    // Hangul
            (cp >= 0xF900 && cp <= 0xFAFF) ||    // compatibility ideographs
            (cp >= 0xFF00 && cp <= 0xFFEF) ||    // full-width forms
            (cp >= 0x20000 && cp <= 0x2FFFF))
            return true;
    }
    return false;
}
