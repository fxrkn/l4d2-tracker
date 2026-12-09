#include "i18n.h"
#include "util.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <unordered_map>

namespace {

struct Catalog {
    LocaleInfo info;
    std::string file;
    std::unordered_map<std::string, std::string> strings;
    int skipped = 0;   // translations left out because their %s / %d ... don't match the English
};

// The printf conversions of a text in order, "%5.1f" -> "f", "%lld" -> "lld"; "%%" is not one.
// Texts are printf formats (also ones without arguments), so a translation must keep exactly these.
std::string FormatSpecs(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') continue;
        if (i + 1 < s.size() && s[i + 1] == '%') { ++i; continue; }
        size_t j = i + 1;
        while (j < s.size() && strchr("-+ #0123456789.*", s[j])) ++j;   // flags, width, precision
        std::string spec;
        while (j < s.size() && strchr("hlLjzt", s[j])) spec += s[j++];   // length
        if (j < s.size()) spec += s[j];                                   // conversion
        out += spec + "|";
        i = j;
    }
    return out;
}

std::vector<Catalog> g_catalogs;          // [0] = English, empty
std::vector<LocaleInfo> g_infos;
int g_current = 0;
int g_generation = 0;

struct CacheEntry {
    std::string source;
    std::string text;
};
std::unordered_map<const char*, CacheEntry> g_cache;   // keyed by the caller's pointer (usually a literal)

// C escapes inside a .po string: backslash n, t, r, quote and backslash
std::string Unescape(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { out += s[i]; continue; }
        char c = s[++i];
        out += c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
    }
    return out;
}

// The quoted part of `msgid "..."` or of a continuation line `"..."`. False if there is none.
bool Quoted(const std::string& line, std::string& out) {
    size_t a = line.find('"');
    size_t b = line.rfind('"');
    if (a == std::string::npos || b <= a) return false;
    out = Unescape(line.substr(a + 1, b - a - 1));
    return true;
}

std::string HeaderField(const std::string& header, const char* name) {
    std::string key = std::string(name) + ":";
    size_t p = 0;
    while (p < header.size()) {
        size_t e = header.find('\n', p);
        if (e == std::string::npos) e = header.size();
        std::string line = header.substr(p, e - p);
        if (line.rfind(key, 0) == 0) return Trim(line.substr(key.size()));
        p = e + 1;
    }
    return {};
}

std::string ReadPo(const std::wstring& path, Catalog& cat) {
    std::ifstream in(path);
    if (!in) return "can't open";
    std::string line, id, str, header;
    int part = 0;   // 0 none, 1 msgid, 2 msgstr
    bool fuzzy = false, haveEntry = false;
    int lineNo = 0;
    auto flush = [&]() {
        if (haveEntry) {
            if (id.empty()) header = str;
            else if (!str.empty() && !fuzzy) {
                if (FormatSpecs(id) == FormatSpecs(str)) cat.strings[id] = str;
                else ++cat.skipped;   // would print garbage or crash: English is shown instead
            }
        }
        id.clear();
        str.clear();
        part = 0;
        fuzzy = false;
        haveEntry = false;
    };
    while (std::getline(in, line)) {
        ++lineNo;
        if (lineNo == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line = line.substr(3);
        line = Trim(line);
        std::string q;
        if (line.empty()) { flush(); continue; }
        if (line[0] == '#') {
            if (part == 2) flush();
            if (line.rfind("#,", 0) == 0 && line.find("fuzzy") != std::string::npos) fuzzy = true;
            continue;
        }
        if (line.rfind("msgctxt", 0) == 0) { if (part == 2) flush(); continue; }
        if (line.rfind("msgid_plural", 0) == 0) continue;
        if (line.rfind("msgid", 0) == 0) {
            if (part == 2) {
                bool keepFuzzy = fuzzy;
                flush();
                fuzzy = keepFuzzy;
            }
            if (!Quoted(line, q)) return "line " + std::to_string(lineNo) + ": msgid without a \"text\"";
            id = q;
            part = 1;
            haveEntry = true;
            continue;
        }
        if (line.rfind("msgstr", 0) == 0) {
            if (!Quoted(line, q)) return "line " + std::to_string(lineNo) + ": msgstr without a \"text\"";
            if (str.empty()) str = q;   // msgstr[0] for plurals
            part = 2;
            continue;
        }
        if (line[0] == '"' && Quoted(line, q)) {
            if (part == 1) id += q;
            else if (part == 2) str += q;
            continue;
        }
        return "line " + std::to_string(lineNo) + ": can't read \"" + line.substr(0, 40) + "\"";
    }
    flush();
    cat.info.name = HeaderField(header, "X-Language-Name");
    if (cat.info.name.empty()) cat.info.name = HeaderField(header, "Language");
    if (cat.info.name.empty()) cat.info.name = cat.info.code;
    cat.info.translated = (int)cat.strings.size();
    return {};
}

void Rebuild() {
    g_infos.clear();
    for (const Catalog& c : g_catalogs) g_infos.push_back(c.info);
}

// Translates the visible part of "Label##id".
std::string Translate(const char* english) {
    const Catalog& cat = g_catalogs[g_current];
    const char* hash = strstr(english, "##");
    std::string visible = hash ? std::string(english, hash) : std::string(english);
    if (visible.empty()) return english;
    auto it = cat.strings.find(visible);
    if (it == cat.strings.end()) return english;
    return hash ? it->second + hash : it->second;
}

}  // namespace

std::string LoadLocales(const std::string& dir) {
    std::string current = CurrentLocale();
    g_catalogs.clear();
    Catalog en;
    en.info.code = "en";
    en.info.name = "English";
    g_catalogs.push_back(std::move(en));
    std::string problems;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\*.po").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string file = Narrow(fd.cFileName);
            Catalog c;
            c.info.code = file.substr(0, file.size() - 3);
            c.file = file;
            std::string err = ReadPo(Widen(dir) + L"\\" + fd.cFileName, c);
            if (!err.empty()) {
                problems += (problems.empty() ? "" : "\n") + file + ": " + err;
                continue;
            }
            if (ToLowerAscii(c.info.code) == "en") continue;
            if (c.skipped > 0)   // the file still loads, without those texts
                problems += (problems.empty() ? "" : "\n") + file + ": " + std::to_string(c.skipped) +
                            " translations left out, their %s / %d don't match the English text";
            g_catalogs.push_back(std::move(c));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    Rebuild();
    g_current = 0;
    SetLocale(current);
    return problems;
}

const std::vector<LocaleInfo>& Locales() {
    if (g_catalogs.empty()) LoadLocales("");
    return g_infos;
}

bool SetLocale(const std::string& code) {
    if (g_catalogs.empty()) LoadLocales("");
    int found = 0;
    for (int i = 0; i < (int)g_catalogs.size(); ++i)
        if (ToLowerAscii(g_catalogs[i].info.code) == ToLowerAscii(code)) found = i;
    g_current = found;
    g_cache.clear();
    ++g_generation;
    return found > 0 || ToLowerAscii(code) == "en";
}

const std::string& CurrentLocale() {
    static const std::string en = "en";
    return g_catalogs.empty() ? en : g_catalogs[g_current].info.code;
}

int LocaleGeneration() { return g_generation; }

const char* T(const char* english) {
    if (!english || g_current == 0 || g_catalogs.empty()) return english;
    auto it = g_cache.find(english);
    if (it != g_cache.end() && it->second.source == english) return it->second.text.c_str();
    CacheEntry& e = g_cache[english];
    e.source = english;
    e.text = Translate(english);
    return e.text.c_str();
}

std::string Fmt(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < (int)sizeof(buf)) return n < 0 ? std::string() : std::string(buf, n);
    std::string out(n + 1, '\0');
    va_start(ap, fmt);
    vsnprintf(&out[0], out.size(), fmt, ap);
    va_end(ap);
    out.resize(n);
    return out;
}

std::string ReadTranslations(const std::string& poFile, std::unordered_map<std::string, std::string>& out) {
    out.clear();
    if (GetFileAttributesW(Widen(poFile).c_str()) == INVALID_FILE_ATTRIBUTES) return {};
    Catalog c;
    std::string err = ReadPo(Widen(poFile), c);
    if (!err.empty()) return err;
    out = std::move(c.strings);
    if (c.skipped > 0)
        return std::to_string(c.skipped) + " translations left out, their %s / %d don't match the English text";
    return {};
}

std::string Tr(const std::string& english) {
    if (g_current == 0 || g_catalogs.empty()) return english;
    return Translate(english.c_str());
}
