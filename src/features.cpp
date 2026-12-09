#include "features.h"
#include "i18n.h"
#include "util.h"

#include <windows.h>
#include <fstream>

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

std::vector<Feature*>& FeatureRegistry() {
    static std::vector<Feature*> features;   // filled before main() by REGISTER_FEATURE
    return features;
}

std::string LoadFeatures(const std::string& dir, std::vector<FeatureInfo>& out) {
    out.clear();
    std::string problems;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.') continue;
        FeatureInfo f;
        f.dir = dir + "\\" + Narrow(fd.cFileName);
        std::ifstream in(Widen(f.dir + "\\feature.ini"));
        if (!in) continue;   // not a feature folder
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
        if (f.id.empty()) {
            problems += (problems.empty() ? "" : "\n") + Narrow(fd.cFileName) + "\\feature.ini: no id = ...";
            continue;
        }
        for (Feature* impl : FeatureRegistry())
            if (f.id == impl->Id()) f.impl = impl;
        out.push_back(std::move(f));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return problems;
}
