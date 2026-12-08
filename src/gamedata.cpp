#include "gamedata.h"
#include "util.h"
#include "vtf.h"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <sstream>

// ---------------------------------------------------------------- KeyValues (Valve's text format)

namespace {

struct KV {
    std::string key;
    std::string value;
    std::vector<KV> children;
    bool block = false;

    const KV* Find(const std::string& k) const {
        for (const KV& c : children)
            if (_stricmp(c.key.c_str(), k.c_str()) == 0) return &c;
        return nullptr;
    }
    std::string Get(const std::string& k) const {
        const KV* c = Find(k);
        return c && !c->block ? c->value : std::string();
    }
};

class KVParser {
public:
    explicit KVParser(const std::string& s) : s_(s) {}

    KV ParseRoot() {
        KV root;
        root.block = true;
        ParseBlock(root, true);
        return root;
    }

private:
    enum Tok { End, Str, Open, Close };

    Tok Next(std::string& out) {
        for (;;) {
            while (p_ < s_.size() && (unsigned char)s_[p_] <= ' ') ++p_;
            if (p_ >= s_.size()) return End;
            if (s_[p_] == '/' && p_ + 1 < s_.size() && s_[p_ + 1] == '/') {
                while (p_ < s_.size() && s_[p_] != '\n') ++p_;
                continue;
            }
            if (s_[p_] == '[') {   // platform conditional like [$X360]: ignore
                while (p_ < s_.size() && s_[p_] != ']') ++p_;
                ++p_;
                continue;
            }
            break;
        }
        char c = s_[p_];
        if (c == '{') { ++p_; return Open; }
        if (c == '}') { ++p_; return Close; }
        out.clear();
        if (c == '"') {
            ++p_;
            while (p_ < s_.size() && s_[p_] != '"') {
                if (s_[p_] == '\\' && p_ + 1 < s_.size() && (s_[p_ + 1] == '"' || s_[p_ + 1] == '\\')) ++p_;
                out += s_[p_++];
            }
            ++p_;
        } else {
            while (p_ < s_.size() && (unsigned char)s_[p_] > ' ' && s_[p_] != '{' && s_[p_] != '}' && s_[p_] != '"')
                out += s_[p_++];
        }
        return Str;
    }

    void ParseBlock(KV& parent, bool root) {
        std::string key, val;
        for (;;) {
            Tok t = Next(key);
            if (t == End || t == Close) return;
            if (t != Str) continue;
            Tok t2 = Next(val);
            KV kv;
            kv.key = key;
            if (t2 == Open) {
                kv.block = true;
                ParseBlock(kv, false);
            } else if (t2 == Str) {
                kv.value = val;
            } else {
                parent.children.push_back(std::move(kv));
                return;
            }
            parent.children.push_back(std::move(kv));
        }
        (void)root;
    }

    const std::string& s_;
    size_t p_ = 0;
};

std::string ReadWholeFile(const std::string& path) {
    std::ifstream in(Widen(path), std::ios::binary);
    if (!in) return {};
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool FileExists(const std::string& path) {
    return GetFileAttributesW(Widen(path).c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Localization files are UTF-16 LE with a BOM; mission files are UTF-8/ASCII.
std::string ToUtf8Text(const std::string& raw) {
    if (raw.size() >= 2 && (uint8_t)raw[0] == 0xFF && (uint8_t)raw[1] == 0xFE) {
        std::wstring w((raw.size() - 2) / 2, L'\0');
        memcpy(w.data(), raw.data() + 2, w.size() * 2);
        return Narrow(w);
    }
    if (raw.size() >= 3 && (uint8_t)raw[0] == 0xEF && (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF)
        return raw.substr(3);
    return raw;
}

std::vector<std::string> ListDir(const std::string& dir, const std::string& pattern) {
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\" + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out.push_back(dir + "\\" + Narrow(fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

// ---------------------------------------------------------------- Finding the game

std::string FindL4D2Dir() {
    const std::string rel = "\\steamapps\\common\\Left 4 Dead 2";
    auto valid = [](const std::string& dir) { return FileExists(dir + "\\left4dead2\\pak01_dir.vpk"); };

    std::vector<std::string> libraries;
    wchar_t buf[MAX_PATH];
    DWORD size = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, buf, &size) ==
        ERROR_SUCCESS) {
        std::string steam = Narrow(buf);
        std::replace(steam.begin(), steam.end(), '/', '\\');
        libraries.push_back(steam);
        std::string vdf = ReadWholeFile(steam + "\\steamapps\\libraryfolders.vdf");
        if (!vdf.empty()) {
            KV root = KVParser(vdf).ParseRoot();
            if (const KV* lf = root.Find("libraryfolders"))
                for (const KV& lib : lf->children) {
                    std::string p = lib.block ? lib.Get("path") : lib.value;   // new and old formats
                    if (!p.empty()) libraries.push_back(p);
                }
        }
    }
    libraries.push_back("C:\\Program Files (x86)\\Steam");
    for (std::string lib : libraries) {
        std::replace(lib.begin(), lib.end(), '/', '\\');
        if (valid(lib + rel)) return lib + rel;
    }
    return {};
}

// ---------------------------------------------------------------- GameData

bool GameData::Load(const std::string& gameDirOverride) {
    gameDir_ = gameDirOverride.empty() ? FindL4D2Dir() : gameDirOverride;
    if (gameDir_.empty() || !FileExists(gameDir_ + "\\left4dead2\\pak01_dir.vpk")) return false;

    // Same priority the game uses: newest content first.
    for (const char* sub : {"update", "left4dead2_dlc3", "left4dead2_dlc2", "left4dead2_dlc1", "left4dead2"}) {
        std::string dir = gameDir_ + "\\" + sub;
        if (!FileExists(dir)) continue;
        looseDirs_.push_back(dir);
        auto vpk = std::make_unique<VpkArchive>();
        if (vpk->Open(dir + "\\pak01_dir.vpk")) vpks_.push_back(std::move(vpk));
    }
    for (const char* sub : {"\\left4dead2\\addons", "\\left4dead2\\addons\\workshop"})
        for (const std::string& f : ListDir(gameDir_ + sub, "*.vpk")) {
            auto vpk = std::make_unique<VpkArchive>();
            if (vpk->Open(f)) addons_.push_back(std::move(vpk));
        }

    LoadLocalization();

    // Official missions first, then any campaigns the addons add.
    std::vector<std::string> seen;
    for (const auto& vpk : vpks_)
        for (const std::string& p : vpk->List("missions/", "txt")) {
            if (std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
            seen.push_back(p);
            std::string text;
            if (ReadGameFile(p, text)) LoadMissions(ToUtf8Text(text), true);
        }
    for (const auto& vpk : addons_)
        for (const std::string& p : vpk->List("missions/", "txt")) {
            std::string text;
            if (vpk->Read(p, text)) LoadMissions(ToUtf8Text(text), false);
        }

    loaded_ = !campaigns_.empty();
    return loaded_;
}

bool GameData::ReadGameFile(const std::string& path, std::string& out) const {
    std::string winPath = path;
    std::replace(winPath.begin(), winPath.end(), '/', '\\');
    for (const std::string& dir : looseDirs_) {
        std::string full = dir + "\\" + winPath;
        if (FileExists(full)) {
            out = ReadWholeFile(full);
            if (!out.empty()) return true;
        }
    }
    for (const auto& vpk : vpks_)
        if (vpk->Read(path, out)) return true;
    for (const auto& vpk : addons_)
        if (vpk->Read(path, out)) return true;
    return false;
}

void GameData::LoadLocalization() {
    // Base strings first, then the title-update file which adds/overrides (e.g. The Last Stand).
    for (const char* file : {"resource/l4d360ui_english.txt", "resource/left4dead2_english.txt",
                             "resource/l4d360ui_tu_english.txt"}) {
        std::string raw;
        if (!ReadGameFile(file, raw)) continue;
        KV root = KVParser(ToUtf8Text(raw)).ParseRoot();
        const KV* lang = root.Find("lang");
        const KV* tokens = lang ? lang->Find("Tokens") : nullptr;
        if (!tokens) continue;
        for (const KV& t : tokens->children)
            if (!t.block) loc_[ToLowerAscii(t.key)] = t.value;
    }
}

std::string GameData::Localize(const std::string& token) const {
    if (token.empty() || token[0] != '#') return token;
    auto it = loc_.find(ToLowerAscii(token.substr(1)));
    return it != loc_.end() ? it->second : std::string();
}

static std::string StripChapterNumber(std::string s) {
    // "1: The Junkyard" -> "The Junkyard"
    size_t i = 0;
    while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
    if (i > 0 && i < s.size() && s[i] == ':') s = Trim(s.substr(i + 1));
    return s;
}

void GameData::LoadMissions(const std::string& text, bool official) {
    KV root = KVParser(text).ParseRoot();
    const KV* mission = root.Find("mission");
    if (!mission) return;

    Campaign c;
    c.key = mission->Get("Name");
    if (c.key.empty() || CampaignByKey(c.key)) return;
    c.title = Localize(mission->Get("DisplayTitle"));
    if (c.title.empty()) c.title = c.key;
    c.image = mission->Get("Image");
    c.official = official;

    const KV* modes = mission->Find("modes");
    if (!modes) return;
    // Chapter order comes from coop; other modes only add maps we haven't seen.
    std::vector<const KV*> order;
    if (const KV* coop = modes->Find("coop")) order.push_back(coop);
    for (const KV& m : modes->children)
        if (m.block && _stricmp(m.key.c_str(), "coop") != 0) order.push_back(&m);

    size_t index = campaigns_.size();
    bool any = false;
    for (const KV* mode : order) {
        bool isCoop = _stricmp(mode->key.c_str(), "coop") == 0;
        for (const KV& ch : mode->children) {
            if (!ch.block) continue;
            std::string map = ToLowerAscii(ch.Get("Map"));
            if (map.empty()) continue;
            if (isCoop) {
                Chapter chapter;
                chapter.map = map;
                chapter.name = StripChapterNumber(Localize(ch.Get("DisplayName")));
                if (chapter.name.empty()) chapter.name = map;
                chapter.image = ch.Get("Image");
                c.chapters.push_back(chapter);
                if (!mapIndex_.count(map)) mapIndex_[map] = {index, (int)c.chapters.size()};
                any = true;
            } else if (!mapIndex_.count(map)) {
                // A map that only exists in this mode (e.g. a survival-only map).
                auto it = std::find_if(c.chapters.begin(), c.chapters.end(), [&](const Chapter& x) { return x.map == map; });
                mapIndex_[map] = {index, it != c.chapters.end() ? (int)(it - c.chapters.begin()) + 1 : 0};
                any = true;
            }
        }
    }
    if (any) campaigns_.push_back(std::move(c));
}

const Campaign* GameData::CampaignForMap(const std::string& map, int* chapterIndex) const {
    auto it = mapIndex_.find(ToLowerAscii(map));
    if (it == mapIndex_.end()) return nullptr;
    if (chapterIndex) *chapterIndex = it->second.second;
    return &campaigns_[it->second.first];
}

const Campaign* GameData::CampaignByKey(const std::string& key) const {
    for (const Campaign& c : campaigns_)
        if (c.key == key) return &c;
    return nullptr;
}

std::string GameData::CampaignKeyForMap(const std::string& map) const {
    const Campaign* c = CampaignForMap(map);
    return c ? c->key : "map:" + ToLowerAscii(map);
}

std::string GameData::CampaignTitle(const std::string& key) const {
    if (const Campaign* c = CampaignByKey(key)) return c->title;
    if (key.rfind("map:", 0) == 0) return key.substr(4);
    return key.empty() ? "Unknown" : key;
}

std::string GameData::DescribeMap(const std::string& map) const {
    int chapter = 0;
    const Campaign* c = CampaignForMap(map, &chapter);
    if (!c) return map;
    std::string s = c->title;
    if (chapter > 0 && chapter <= (int)c->chapters.size())
        s += " " + std::to_string(chapter) + "/" + std::to_string(c->chapters.size()) + ": " +
             c->chapters[chapter - 1].name;
    return s;
}

bool GameData::LoadVguiImage(const std::string& vguiImage, std::vector<uint8_t>& rgba, int& w, int& h) const {
    if (vguiImage.empty()) return false;
    std::string data;
    std::string path = "materials/vgui/" + ToLowerAscii(vguiImage) + ".vtf";
    return ReadGameFile(path, data) && DecodeVtf(data, rgba, w, h);
}
