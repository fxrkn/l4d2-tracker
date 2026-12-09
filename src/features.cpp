#include "features.h"
#include "i18n.h"
#include "util.h"
#include "version.h"

#include <algorithm>

#include <windows.h>
#include <bcrypt.h>
#include <fstream>
#include <sstream>

static std::string Localized(const FeatureInfo& f, const std::string& key) {
    auto it = f.values.find(key + "." + ToLowerAscii(CurrentLocale()));
    if (it != f.values.end() && !it->second.empty()) return it->second;
    it = f.values.find(key);
    return it != f.values.end() ? it->second : std::string();
}

std::string FeatureInfo::Name() const {
    std::string n = Localized(*this, "name");
    return n.empty() ? id : n;
}

std::string FeatureInfo::Description() const { return Localized(*this, "description"); }

std::string FeatureInfo::ProgramsHash() const {
    std::string out;
    for (const std::string& p : programs) out += (out.empty() ? "" : ",") + p + ":" + FileSha256(dir + "\\" + p);
    return out;
}

std::string FileSha256(const std::string& path) {
    std::ifstream in(Widen(path), std::ios::binary);
    if (!in) return {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    std::string out;
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        char buf[65536];
        while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
            BCryptHashData(hash, (PUCHAR)buf, (ULONG)in.gcount(), 0);
        unsigned char digest[32];
        if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            static const char* hex = "0123456789abcdef";
            for (unsigned char c : digest) { out += hex[c >> 4]; out += hex[c & 15]; }
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

// "a, b c" -> {"a", "b", "c"}
static std::vector<std::string> List(const std::string& s) {
    std::vector<std::string> out;
    std::string item;
    std::istringstream in(s);
    while (in >> item) {
        while (!item.empty() && item.back() == ',') item.pop_back();
        size_t comma;
        while ((comma = item.find(',')) != std::string::npos) {
            if (comma) out.push_back(item.substr(0, comma));
            item.erase(0, comma + 1);
        }
        if (!item.empty()) out.push_back(item);
    }
    return out;
}

static bool PlainName(const std::string& s, const char* extra) {
    if (s.empty() || s.size() > 64 || s[0] == '.') return false;
    for (char c : s)
        if (!isalnum((unsigned char)c) && !strchr(extra, c)) return false;
    return true;
}

std::string LoadFeatures(const std::string& dir, std::vector<FeatureInfo>& out) {
    out.clear();
    std::string problems;
    auto problem = [&](const std::string& folder, const std::string& text) {
        problems += (problems.empty() ? "" : "\n") + folder + ": " + text;
    };
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        std::string folder = Narrow(fd.cFileName);
        FeatureInfo f;
        f.dir = dir + "\\" + folder;
        std::ifstream in(Widen(f.dir + "\\feature.ini"));
        if (!in) continue;   // not a package folder
        std::string line;
        bool first = true;
        while (std::getline(in, line)) {
            if (first && line.rfind("\xEF\xBB\xBF", 0) == 0) line = line.substr(3);
            first = false;
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#') continue;
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            f.values[ToLowerAscii(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
        }
        f.id = ToLowerAscii(f.values["id"]);
        if (!PlainName(f.id, "_-")) {
            problem(folder, "feature.ini needs an id (letters, digits, _ and -)");
            continue;
        }
        bool duplicate = false;
        for (const FeatureInfo& o : out) duplicate |= o.id == f.id;
        if (duplicate) {
            problem(folder, "another package has the id " + f.id);
            continue;
        }
        for (const std::string& host : List(f.values["network"])) f.network.push_back(ToLowerAscii(host));
        std::string servers = ToLowerAscii(f.values["servers"]);
        f.servers = servers == "yes" || servers == "1" || servers == "true";
        f.discord = f.values["discord"];   // the application id from discord.com/developers
        if (!f.discord.empty() &&
            (f.discord.size() < 15 || f.discord.size() > 25 || f.discord.find_first_not_of("0123456789") != std::string::npos))
            f.problem = "discord: " + f.discord + " isn't a Discord application id (only digits)";
        for (const std::string& p : List(f.values["programs"])) {
            // Only .exe files right in its folder
            if (!PlainName(p, "_-.") || ToLowerAscii(p).size() < 5 || ToLowerAscii(p).substr(p.size() - 4) != ".exe")
                f.problem = "programs: " + p + " isn't a program name";
            else if (GetFileAttributesW(Widen(f.dir + "\\" + p).c_str()) == INVALID_FILE_ATTRIBUTES)
                f.problem = p + " is missing from its folder";
            else
                f.programs.push_back(p);
        }
        // min_tracker = 0.2.0: what it uses came in that version
        int need[3] = {0, 0, 0};
        if (!f.values["min_tracker"].empty() &&
            sscanf_s(f.values["min_tracker"].c_str(), "%d.%d.%d", &need[0], &need[1], &need[2]) >= 2) {
            int have[3] = {TRACKER_VERSION_MAJOR, TRACKER_VERSION_MINOR, TRACKER_VERSION_PATCH};
            if (std::lexicographical_compare(have, have + 3, need, need + 3))
                f.problem = "needs L4D2 Tracker " + f.values["min_tracker"] + " or newer";
        }
        if (f.problem.empty() && GetFileAttributesW(Widen(f.dir + "\\main.lua").c_str()) == INVALID_FILE_ATTRIBUTES)
            f.problem = "main.lua is missing";
        if (f.problem.empty()) f.impl = MakeLuaFeature(f);
        out.push_back(std::move(f));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return problems;
}
