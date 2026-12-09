#pragma once
// The tracker's state and the UI helpers that optional features (src\features\) may use.

#include "imgui.h"

#include <windows.h>
#include <d3d11.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "config.h"
#include "db.h"
#include "features.h"
#include "gamedata.h"
#include "hud.h"
#include "netcon.h"
#include "steam.h"
#include "tracker.h"

struct LobbyRow {
    LobbyPlayer lobby;
    PlayerInfo info;
    int64_t previousSeen = 0;
    std::string otherName;   // the name they used before this one, if any
};

struct GameMember {
    GamePlayer gp;
    PlayerInfo info;
};

// Map / campaign pictures decoded from the game's own VTF files.
struct Picture {
    ID3D11ShaderResourceView* srv = nullptr;
    int w = 0, h = 0;
};

struct App {
    ~App() {
        for (auto& [path, pic] : pictures)
            if (pic.srv) pic.srv->Release();
    }

    Config cfg;
    std::string dataDir, cfgPath, dbPath;
    Db db;
    SteamFetcher fetcher;
    AvatarCache avatars;
    Netcon netcon;
    std::unique_ptr<Tracker> tracker;

    // Game files (campaign names, pictures), loaded in the background at startup
    GameData gameData;
    std::thread gameDataThread;
    std::atomic<bool> gameDataReady{false};
    bool netconStarted = false;
    std::unordered_map<std::string, Picture> pictures;   // srv null = not in the game files
    int pictureBudget = 0;                                // decodes allowed this frame

    // Games tab
    std::vector<GameRow> games;
    int64_t selectedGame = 0;
    bool gameFound = false;
    GameRow game;
    std::vector<GameMember> gameMembers;
    std::vector<ChatEntry> gameChat;
    int switchTab = 0;           // tab to select on the next frame: 1-3 History (games, players, chat log), 4 settings
    std::string switchFeature;   // or a feature's tab, by its id
    GameRow currentGame;
    bool currentGameFound = false;
    std::string friendsStatus;

    // Cached data, refreshed from the database once a second
    double nextRefresh = 0;
    LobbyState lobby;            // the game you're in, from the console
    std::vector<LobbyRow> lobbyRows;
    std::vector<PlayerInfo> history;
    std::vector<int> historyView;
    bool historyViewDirty = true;
    std::string fetchError;
    std::vector<TrackerEvent> events;
    std::vector<ChatEntry> chat;
    char chatSearchBuf[128] = {};
    uint64_t selfId = 0;

    // Mini HUD
    Hud hud;
    HudFrame hudFrame;
    double nextHudRefresh = 0;
    bool settingsTabOpen = false;
    double saveConfigAt = 0;

    // Hotkey rebinding: -1 idle, 0 main window, 1 HUD
    int capturingKey = -1;
    bool keyHeldAtCapture[256] = {};
    bool hotkeyFailed[2] = {};

    int chatLimit = 500;

    // Selection / detail panel
    uint64_t selected = 0;
    bool detailFound = false;
    PlayerInfo detail;
    std::vector<GameRow> detailGames;
    std::vector<Encounter> detailEncounters;   // from before games were tracked
    std::vector<NameEntry> detailNames;
    std::vector<ChatEntry> detailChat;
    char noteBuf[4096] = {};
    char tagsBuf[256] = {};

    char searchBuf[128] = {};

    // Settings being edited
    char keyBuf[128] = {};
    char pwBuf[128] = {};
    int portEdit = 2121;
    int pollEdit = 5;
    bool topmostEdit = true;
    bool showKey = false;
    char gameDirBuf[MAX_PATH] = {};

    std::string toast;
    double toastUntil = 0;
    std::string themeProblems;   // theme files that couldn't be read
    std::string localeProblems;  // language files that couldn't be read
    std::vector<FeatureInfo> features;   // installed features (the features folder, read at startup)
    std::string featureProblems;
    int settingsPage = 0;
    int historyPage = 0;   // 0 games, 1 players, 2 chat log
    int featureSel = 0;    // Settings > Features: the selected feature
    int featureAsk = -1;   // feature whose programs wait for your OK before it turns on

    // Blocked servers
    std::vector<BlockedServer> blocked;
    std::atomic<int> firewallBusy{0};          // firewall changes still running (waiting for UAC / netsh)
    std::mutex asyncMu;
    std::vector<std::string> asyncToasts;      // messages from background threads
    std::atomic<int64_t> lastAutoLeave{0};
    int64_t leftGameId = 0;
};

// ---------------------------------------------------------------- Helpers (main.cpp)

inline const ImVec4 kGreen(0.40f, 0.85f, 0.45f, 1.0f);
inline const ImVec4 kRed(1.00f, 0.38f, 0.35f, 1.0f);
inline const ImVec4 kYellow(1.00f, 0.80f, 0.30f, 1.0f);
inline const ImVec4 kBlue(0.45f, 0.70f, 1.00f, 1.0f);

double NowSec();                                  // seconds, monotonic
float S(float v);                                 // scaled for the screen's DPI
void Toast(App& a, const std::string& text);      // short message in the corner
void SaveConfigSoon(App& a);                      // writes config.ini a moment later
void OpenUrl(const std::string& url);             // also folders and steam:// links
bool ComboT(const char* label, int* value, const char* const* items, int count);   // items translated
std::string ThousandsText(int n);                 // 12345 -> "12,345"

// Campaigns, maps and their pictures (from the game files)
bool GameDataReady(const App& a);
std::string CampaignTitle(const App& a, const std::string& key);
const Campaign* FindCampaign(const App& a, const std::string& key);
std::vector<std::string> MapPictures(const App& a, const std::string& map, const std::string& campaignKey);
void DrawPicture(App& a, const std::vector<std::string>& candidates, ImVec2 size);
bool DrawChapterBoxes(App& a, const std::string& campaignKey, const std::string& maps, const std::string& currentMap,
                      float h);
