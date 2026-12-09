#include "config.h"
#include "util.h"

#include <fstream>

// Settings of the old "server tools" feature, now the lobbies feature's.
static const char* OldFeatureKey(const std::string& key) {
    if (key == "server_tools") return "lobbies.enabled";
    if (key == "lobby_distance") return "lobbies.distance";
    if (key == "lobby_official_only") return "lobbies.official_only";
    if (key == "finder_enabled") return "lobbies.finder";
    if (key == "finder_checks") return "lobbies.finder_checks";
    if (key == "finder_hits") return "lobbies.finder_hits";
    return nullptr;
}

bool LoadConfig(const std::string& path, Config& cfg) {
    std::ifstream in(Widen(path));
    if (!in) return false;
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));
        if (key == "api_key") cfg.apiKey = val;
        else if (key == "netcon_port") cfg.netconPort = atoi(val.c_str());
        else if (key == "netcon_password") cfg.netconPassword = val;
        else if (key == "poll_seconds") cfg.pollSeconds = atoi(val.c_str());
        else if (key == "always_on_top") cfg.alwaysOnTop = val == "1";
        else if (key == "game_dir") cfg.gameDir = val;
        else if (key == "detail_open") cfg.detailOpen = val == "1";
        else if (key == "theme") {
            // Older versions saved a number
            if (val == "0" || val == "1") cfg.theme = "Source";
            else if (val == "2") cfg.theme = "GoldSrc";
            else if (!val.empty()) cfg.theme = val;
        }
        else if (key == "language") cfg.language = val.empty() ? "en" : val;
        else if (key == "auto_leave_blocked") cfg.autoLeaveBlocked = val == "1";
        else if (key == "avatar_days") cfg.avatarDays = atoi(val.c_str());
        else if (key.find('.') != std::string::npos) cfg.features[key] = val;   // a feature's setting
        else if (const char* renamed = OldFeatureKey(key)) {
            if (!cfg.features.count(renamed)) cfg.features[renamed] = val;
        }
        else if (key == "main_hotkey" || key == "insert_hotkey") cfg.mainHotkey = val == "1";
        else if (key == "main_key") cfg.mainKey = (unsigned)atoi(val.c_str());
        else if (key == "main_key_mods") cfg.mainKeyMods = (unsigned)atoi(val.c_str());
        else if (key == "hud_hotkey") cfg.hudHotkey = val == "1";
        else if (key == "hud_key") cfg.hudKey = (unsigned)atoi(val.c_str());
        else if (key == "hud_key_mods") cfg.hudKeyMods = (unsigned)atoi(val.c_str());
        else if (key == "hud_enabled") cfg.hudEnabled = val == "1";
        else if (key == "hud_mode") cfg.hudMode = atoi(val.c_str());
        else if (key == "hud_corner") cfg.hudCorner = atoi(val.c_str());
        else if (key == "hud_opacity") cfg.hudOpacity = (float)atof(val.c_str());
        else if (key == "hud_show_players") cfg.hudShowPlayers = val == "1";
        else if (key == "hud_show_chat") cfg.hudShowChat = val == "1";
        else if (key == "hud_event_seconds") cfg.hudEventSeconds = atoi(val.c_str());
        else if (key == "hud_max_events") cfg.hudMaxEvents = atoi(val.c_str());
    }
    if (cfg.mainKey == 0 || cfg.mainKey > 0xFE) cfg.mainKey = 0x2D;
    if (cfg.hudKey == 0 || cfg.hudKey > 0xFE) cfg.hudKey = 0x79;
    cfg.mainKeyMods &= 7;
    cfg.hudKeyMods &= 7;
    if (cfg.hudCorner < 0 || cfg.hudCorner > 3) cfg.hudCorner = 1;
    if (cfg.hudMode < 0 || cfg.hudMode > 1) cfg.hudMode = 0;
    if (cfg.hudOpacity < 0.0f || cfg.hudOpacity > 1.0f) cfg.hudOpacity = 0.70f;
    if (cfg.hudEventSeconds < 3 || cfg.hudEventSeconds > 300) cfg.hudEventSeconds = 20;
    if (cfg.hudMaxEvents < 1 || cfg.hudMaxEvents > 30) cfg.hudMaxEvents = 8;
    if (cfg.netconPort <= 0 || cfg.netconPort > 65535) cfg.netconPort = 2121;
    if (cfg.pollSeconds < 2) cfg.pollSeconds = 2;
    if (cfg.avatarDays < 0) cfg.avatarDays = 0;
    return true;
}

bool SaveConfig(const std::string& path, const Config& cfg) {
    std::ofstream out(Widen(path), std::ios::trunc);
    if (!out) return false;
    out << "# L4D2 Player Tracker settings\n"
        << "# Steam Web API key: https://steamcommunity.com/dev/apikey\n"
        << "api_key=" << cfg.apiKey << "\n"
        << "# Launch the game with: -netconport " << cfg.netconPort << "\n"
        << "netcon_port=" << cfg.netconPort << "\n"
        << "netcon_password=" << cfg.netconPassword << "\n"
        << "poll_seconds=" << cfg.pollSeconds << "\n"
        << "always_on_top=" << (cfg.alwaysOnTop ? 1 : 0) << "\n"
        << "# Left 4 Dead 2 folder for map names and pictures (empty: found through Steam)\n"
        << "game_dir=" << cfg.gameDir << "\n"
        << "detail_open=" << (cfg.detailOpen ? 1 : 0) << "\n"
        << "# Avatars of players not seen for this many days are removed (0: keep all)\n"
        << "avatar_days=" << cfg.avatarDays << "\n"
        << "# Theme name: Tracker or Source (built in), or one from the themes folder\n"
        << "theme=" << cfg.theme << "\n"
        << "# Language: en (built in) or the name of a file in the locales folder (tr for tr.po)\n"
        << "language=" << cfg.language << "\n"
        << "# Disconnect right away from servers on your block list\n"
        << "auto_leave_blocked=" << (cfg.autoLeaveBlocked ? 1 : 0) << "\n"
        << "# Hotkeys: Windows virtual-key code, modifiers 1 Alt, 2 Ctrl, 4 Shift (change them in the app)\n"
        << "main_hotkey=" << (cfg.mainHotkey ? 1 : 0) << "\n"
        << "main_key=" << cfg.mainKey << "\n"
        << "main_key_mods=" << cfg.mainKeyMods << "\n"
        << "hud_hotkey=" << (cfg.hudHotkey ? 1 : 0) << "\n"
        << "hud_key=" << cfg.hudKey << "\n"
        << "hud_key_mods=" << cfg.hudKeyMods << "\n"
        << "# Mini HUD. Corner: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right\n"
        << "hud_enabled=" << (cfg.hudEnabled ? 1 : 0) << "\n"
        << "# Mode: 0 always visible, 1 pops up when something happens and hides again\n"
        << "hud_mode=" << cfg.hudMode << "\n"
        << "hud_corner=" << cfg.hudCorner << "\n"
        << "hud_opacity=" << cfg.hudOpacity << "\n"
        << "hud_show_players=" << (cfg.hudShowPlayers ? 1 : 0) << "\n"
        << "hud_show_chat=" << (cfg.hudShowChat ? 1 : 0) << "\n"
        << "hud_event_seconds=" << cfg.hudEventSeconds << "\n"
        << "hud_max_events=" << cfg.hudMaxEvents << "\n";
    if (!cfg.features.empty()) {
        out << "# Optional features (the features folder): <feature>.enabled turns one on, the rest are its settings\n";
        for (const auto& [key, val] : cfg.features) out << key << "=" << val << "\n";
    }
    return (bool)out;
}

std::string Config::Get(const std::string& key, const std::string& def) const {
    auto it = features.find(key);
    return it != features.end() ? it->second : def;
}

int Config::GetInt(const std::string& key, int def) const {
    auto it = features.find(key);
    return it != features.end() && !it->second.empty() ? atoi(it->second.c_str()) : def;
}

bool Config::GetBool(const std::string& key, bool def) const {
    auto it = features.find(key);
    return it != features.end() && !it->second.empty() ? it->second == "1" : def;
}
