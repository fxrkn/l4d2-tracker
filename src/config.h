#pragma once
#include <map>
#include <string>

struct Config {
    std::string apiKey;
    int netconPort = 2121;
    std::string netconPassword;
    int pollSeconds = 5;
    bool alwaysOnTop = true;
    std::string gameDir;          // "Left 4 Dead 2" folder; empty = find it through Steam
    bool detailOpen = true;       // player detail panel on the left
    int avatarDays = 180;         // avatars of players not seen for this long are dropped; 0 = keep all
    std::string theme = "Tracker"; // theme name: built-in Tracker or Source, or one from themes\*.ini
    std::string language = "en";  // en (built in) or a locales\*.po file name
    bool autoLeaveBlocked = true; // disconnect right away when you land on a blocked server

    // Hotkeys: virtual-key code + MOD_* flags (MOD_ALT 1, MOD_CONTROL 2, MOD_SHIFT 4)
    bool mainHotkey = true;       // shows / hides the main window
    unsigned mainKey = 0x2D;      // VK_INSERT
    unsigned mainKeyMods = 0;
    bool hudHotkey = true;        // toggles the mini HUD
    unsigned hudKey = 0x79;       // VK_F10
    unsigned hudKeyMods = 0;

    // Mini HUD over the game
    bool hudEnabled = true;
    int hudMode = 0;              // 0 always visible, 1 pops up when something happens, then hides again
    int hudCorner = 1;            // 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    float hudOpacity = 0.70f;     // panel background
    bool hudShowPlayers = true;
    bool hudShowChat = true;
    int hudEventSeconds = 20;     // how long an event stays on the HUD
    int hudMaxEvents = 8;

    // Settings of optional features, "<feature id>.<name>" -> value ("lobbies.enabled" = 1).
    // Kept as they are, also for features that aren't installed right now.
    std::map<std::string, std::string> features;
    std::string Get(const std::string& key, const std::string& def = "") const;
    int GetInt(const std::string& key, int def) const;
    bool GetBool(const std::string& key, bool def) const;
    void SetStr(const std::string& key, const std::string& value) { features[key] = value; }
    void SetInt(const std::string& key, int value) { features[key] = std::to_string(value); }
    void SetBool(const std::string& key, bool value) { features[key] = value ? "1" : "0"; }
};

// Missing file or keys keep their defaults. Returns false if the file did not exist.
bool LoadConfig(const std::string& path, Config& cfg);
bool SaveConfig(const std::string& path, const Config& cfg);
