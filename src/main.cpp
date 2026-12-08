// L4D2 Player Tracker
// Logs the players you meet in Left 4 Dead 2: when, how often, for how long, plus their public Steam profile.
// It reads the game's own `status` command through the netcon port (-netconport); it never touches game memory.

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windows.h>
#include <commdlg.h>
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <ctime>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "config.h"
#include "db.h"
#include "features.h"
#include "firewall.h"
#include "gamedata.h"
#include "hud.h"
#include "i18n.h"
#include "lobbies.h"
#include "theme.h"
#include "netcon.h"
#include "steam.h"
#include "tracker.h"
#include "util.h"

// ---------------------------------------------------------------- D3D11 plumbing (from the ImGui example)

static ID3D11Device* g_device = nullptr;
static ID3D11DeviceContext* g_context = nullptr;
static IDXGISwapChain* g_swapChain = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static bool g_occluded = false;
static UINT g_resizeW = 0, g_resizeH = 0;
static HWND g_hwnd = nullptr;
static const int kHotkeyId = 1;      // main window (Insert by default)
static const int kHudHotkeyId = 2;   // mini HUD (F10 by default)

static double NowSec() { return (double)GetTickCount64() / 1000.0; }

// Borderless window: the title bar is drawn by ImGui; WM_NCHITTEST uses these (client pixels).
static float g_scale = 1.0f;
static float g_titleBarHeight = 0;
static float g_titleButtonsX = 0;
static UiFonts g_fonts;

static void CreateRenderTarget() {
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
}

static void CleanupRenderTarget() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

static bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate = {60, 1};
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL level;
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &level, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &g_swapChain, &g_device, &level, &g_context);
    if (hr != S_OK) return false;
    CreateRenderTarget();
    return true;
}

static void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

// ---------------------------------------------------------------- App state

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
    int switchTab = 0;   // tab to select on the next frame: 1 games, 2 players, 3 chat log, 4 settings
    GameRow currentGame;
    bool currentGameFound = false;
    std::string friendsStatus;

    // Cached data, refreshed from the database once a second
    double nextRefresh = 0;
    LobbyState lobby;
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
    std::vector<FeatureInfo> features;   // found in the features folder (read at startup)
    std::string featureProblems;
    std::string serverToolsDir;  // features\server-tools, empty if not installed
    int settingsPage = 0;

    // Blocked servers
    std::vector<BlockedServer> blocked;
    std::atomic<int> firewallBusy{0};          // firewall changes still running (waiting for UAC / netsh)
    std::mutex asyncMu;
    std::vector<std::string> asyncToasts;      // messages from background threads
    std::atomic<int64_t> lastAutoLeave{0};
    int64_t leftGameId = 0;

    // Lobby browser (server tools)
    LobbyBrowser lobbyBrowser;
    std::vector<LobbyInfo> lobbies;
    int64_t lobbiesAt = 0;
    std::string lobbyError;
    int lobbyMode = 0;            // index into kLobbyModes
    int lobbyDifficulty = 0;      // index into kLobbyDifficulties
    bool lobbyHideFull = true;
    bool lobbyHideMenu = false;
    char lobbySearch[64] = {};
    double lobbyLastTry = -1000;
    LobbyInfo gatewayConfirm;     // lobby waiting for "join anyway" (id 0: none)
};

static App* g_app = nullptr;

// Server tools: turned on in Settings and installed (features\server-tools).
static bool ServerTools(const App& a) { return a.cfg.serverTools && !a.serverToolsDir.empty(); }

static float S(float v) { return v * g_scale; }

static void Toast(App& a, const std::string& text) {
    a.toast = text;
    a.toastUntil = NowSec() + 3.0;
}

static void ApplyWindowOptions(App& a) {
    SetWindowPos(g_hwnd, a.cfg.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    UnregisterHotKey(g_hwnd, kHotkeyId);
    UnregisterHotKey(g_hwnd, kHudHotkeyId);
    a.hotkeyFailed[0] = a.hotkeyFailed[1] = false;
    if (a.capturingKey >= 0) return;   // keys are being rebound: don't let them fire
    if (a.cfg.mainHotkey)
        a.hotkeyFailed[0] = !RegisterHotKey(g_hwnd, kHotkeyId, a.cfg.mainKeyMods | MOD_NOREPEAT, a.cfg.mainKey);
    if (a.cfg.hudHotkey)
        a.hotkeyFailed[1] = !RegisterHotKey(g_hwnd, kHudHotkeyId, a.cfg.hudKeyMods | MOD_NOREPEAT, a.cfg.hudKey);
}

static void AsyncToast(App& a, const std::string& text) {
    std::lock_guard<std::mutex> lk(a.asyncMu);
    a.asyncToasts.push_back(text);
}

// Disconnects from a blocked server (any thread).
static void LeaveBlockedServer(App& a, const std::string& what) {
    int64_t now = NowUnix();
    if (now - a.lastAutoLeave < 5) return;   // "Connecting to" and "Connected to" both get here
    a.lastAutoLeave = now;
    a.netcon.SendCommand("disconnect");
    a.tracker->Notice(Fmt(T("Left blocked server %s"), what.c_str()));
}

static void StartNetcon(App& a) {
    a.netconStarted = true;
    a.netcon.Start(a.cfg.netconPort, a.cfg.netconPassword, a.cfg.pollSeconds,
                   [&a](const StatusSnapshot& s) { a.tracker->OnSnapshot(s); },
                   [&a](const std::string& line, bool cut) {
                       if (!a.tracker->OnConsoleLine(line, cut)) return;
                       // Joining a server: ask for `status` every second so its name shows before the map loads.
                       a.netcon.PollFastFor(60);
                       if (!ServerTools(a) || !a.cfg.autoLeaveBlocked) return;
                       LobbyState l = a.tracker->Lobby();
                       if (a.db.IsServerBlocked(IpOnly(l.joiningAddress), l.joiningName))
                           LeaveBlockedServer(a, l.joiningName.empty() ? l.joiningAddress : l.joiningName);
                   });
}

static bool IsPrivateIp(const std::string& ip) {
    unsigned b1 = 0, b2 = 0;
    sscanf_s(ip.c_str(), "%u.%u", &b1, &b2);
    return b1 == 10 || b1 == 127 || b1 == 0 || (b1 == 192 && b2 == 168) || (b1 == 172 && b2 >= 16 && b2 <= 31);
}

// Adds a firewall rule in the background (Windows asks for permission first).
static void FirewallAsync(App& a, const std::string& ip, bool block, int64_t unblockId) {
    a.firewallBusy++;
    std::thread([&a, ip, block, unblockId] {
        bool ok = block ? FirewallBlockIp(ip) : FirewallUnblockIp(ip);
        if (ok && block) a.db.SetBlockedFirewall(ip, true);
        if (ok && !block) a.db.UnblockServer(unblockId);
        if (block) AsyncToast(a, ok ? Fmt(T("Firewall rule added: %s can't be reached any more."), ip.c_str())
                                    : std::string(T("No firewall rule (permission refused?). Auto-leave still works.")));
        else AsyncToast(a, ok ? Fmt(T("Unblocked %s."), ip.c_str()) : std::string(T("Couldn't remove the firewall rule (permission refused?).")));
        a.firewallBusy--;
    }).detach();
}

static void BlockServer(App& a, const std::string& address, const std::string& name) {
    std::string ip = IpOnly(address);
    if (ip.empty() && name.empty()) return;
    a.db.BlockServer(ip, name, NowUnix());
    a.blocked = a.db.ListBlocked();
    if (!ip.empty() && !IsPrivateIp(ip)) FirewallAsync(a, ip, true, 0);
    else Toast(a, Fmt(T("Blocked %s (by name: its real ip isn't known)."), (name.empty() ? ip : name).c_str()));
}

static void UnblockServer(App& a, const BlockedServer& b) {
    if (b.firewall && !b.ip.empty()) {
        FirewallAsync(a, b.ip, false, b.id);   // the entry goes once the rule is gone
    } else {
        a.db.UnblockServer(b.id);
        a.blocked = a.db.ListBlocked();
        Toast(a, Fmt(T("Unblocked %s."), (b.name.empty() ? b.ip : b.name).c_str()));
    }
}

// "Block server" button for the server you're on (or joining).
static void BlockButton(App& a, const std::string& address, const std::string& name) {
    if (!ServerTools(a)) return;
    ImGui::SameLine();
    bool blocked = a.db.IsServerBlocked(IpOnly(address), name);
    ImGui::BeginDisabled(blocked);
    if (ImGui::SmallButton(blocked ? T("Blocked") : T("Block server"))) BlockServer(a, address, name);
    ImGui::EndDisabled();
    if (!blocked && ImGui::IsItemHovered())
        ImGui::SetTooltip(T("Never play here again: adds a Windows Firewall rule for %s\n"
                          "(Windows asks for permission) and leaves the server."),
                          IpOnly(address).empty() ? T("this server") : IpOnly(address).c_str());
}

// HUD settings apply live; write the file once the slider has settled.
static void SaveConfigSoon(App& a) { a.saveConfigAt = NowSec() + 0.5; }

static std::string KeyName(unsigned vk, unsigned mods) {
    std::string s;
    if (mods & MOD_CONTROL) s += "Ctrl+";
    if (mods & MOD_SHIFT) s += "Shift+";
    if (mods & MOD_ALT) s += "Alt+";
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    switch (vk) {   // keys that share a scan code with the numpad need the "extended" bit
        case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        case VK_RCONTROL: case VK_RMENU: case VK_SNAPSHOT:
            sc |= 0x100;
            break;
    }
    wchar_t buf[64];
    if (vk == VK_PAUSE) s += "Pause";
    else if (sc && GetKeyNameTextW((LONG)(sc << 16), buf, 64) > 0) s += Narrow(buf);
    else s += "Key " + std::to_string(vk);
    return s;
}

static bool IsModifierKey(int vk) {
    switch (vk) {
        case VK_SHIFT: case VK_CONTROL: case VK_MENU: case VK_LSHIFT: case VK_RSHIFT: case VK_LCONTROL:
        case VK_RCONTROL: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN: case VK_CAPITAL:
            return true;
    }
    return false;
}

static void StartKeyCapture(App& a, int which) {
    a.capturingKey = which;
    for (int vk = 0; vk < 256; ++vk) a.keyHeldAtCapture[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
    UnregisterHotKey(g_hwnd, kHotkeyId);
    UnregisterHotKey(g_hwnd, kHudHotkeyId);
}

// Called every loop while rebinding: the next key pressed (with Ctrl/Shift/Alt) becomes the hotkey.
static void PollKeyCapture(App& a) {
    if (a.capturingKey < 0) return;
    for (int vk = 0x08; vk <= 0xFE; ++vk) {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (!down) { a.keyHeldAtCapture[vk] = false; continue; }
        if (a.keyHeldAtCapture[vk] || IsModifierKey(vk)) continue;

        int which = a.capturingKey;
        a.capturingKey = -1;
        if (vk != VK_ESCAPE) {
            unsigned mods = 0;
            if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
            if (GetAsyncKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
            unsigned otherKey = which == 0 ? a.cfg.hudKey : a.cfg.mainKey;
            unsigned otherMods = which == 0 ? a.cfg.hudKeyMods : a.cfg.mainKeyMods;
            if ((unsigned)vk == otherKey && mods == otherMods) {
                Toast(a, Fmt(T("%s is already used by the other hotkey."), KeyName(vk, mods).c_str()));
            } else {
                (which == 0 ? a.cfg.mainKey : a.cfg.hudKey) = (unsigned)vk;
                (which == 0 ? a.cfg.mainKeyMods : a.cfg.hudKeyMods) = mods;
                SaveConfigSoon(a);
                Toast(a, Fmt(T("Hotkey set to %s."), KeyName(vk, mods).c_str()));
            }
        }
        ApplyWindowOptions(a);
        return;
    }
}

static void LoadEditBuffers(App& a) {
    strncpy_s(a.keyBuf, a.cfg.apiKey.c_str(), _TRUNCATE);
    strncpy_s(a.pwBuf, a.cfg.netconPassword.c_str(), _TRUNCATE);
    a.portEdit = a.cfg.netconPort;
    a.pollEdit = a.cfg.pollSeconds;
    a.topmostEdit = a.cfg.alwaysOnTop;
    strncpy_s(a.gameDirBuf, a.cfg.gameDir.c_str(), _TRUNCATE);
}

static void LoadDetail(App& a, bool resetEditors) {
    a.detailFound = a.selected && a.db.GetPlayer(a.selected, a.detail);
    if (!a.detailFound) return;
    a.detailGames = a.db.GetPlayerGames(a.selected);
    a.detailEncounters = a.db.GetLegacyEncounters(a.selected);
    a.detailNames = a.db.GetNames(a.selected);
    a.detailChat = a.db.GetChat(a.selected, "", 200);
    if (resetEditors) {
        strncpy_s(a.noteBuf, a.detail.note.c_str(), _TRUNCATE);
        strncpy_s(a.tagsBuf, a.detail.tags.c_str(), _TRUNCATE);
    }
}

// Clicking the player whose details are open closes the panel; any other player opens it.
static void Select(App& a, uint64_t sid) {
    if (a.selected == sid && a.cfg.detailOpen) {
        a.cfg.detailOpen = false;
        SaveConfigSoon(a);
        return;
    }
    if (!a.cfg.detailOpen) {
        a.cfg.detailOpen = true;
        SaveConfigSoon(a);
    }
    if (a.selected == sid) return;
    a.selected = sid;
    LoadDetail(a, true);
}

static void LoadGame(App& a) {
    a.gameFound = a.selectedGame && a.db.GetGame(a.selectedGame, a.game);
    a.gameMembers.clear();
    a.gameChat.clear();
    if (!a.gameFound) return;
    for (const GamePlayer& gp : a.db.GetGamePlayers(a.selectedGame)) {
        GameMember m;
        m.gp = gp;
        a.db.GetPlayer(gp.steamId, m.info);
        a.gameMembers.push_back(std::move(m));
    }
    a.gameChat = a.db.GetGameChat(a.selectedGame);
}

static void SelectGame(App& a, int64_t id) {
    a.selectedGame = id;
    LoadGame(a);
}

// ---------------------------------------------------------------- Campaigns and pictures

static bool GameDataReady(const App& a) { return a.gameDataReady && a.gameData.Loaded(); }

static bool HasMap(const std::string& list, const std::string& map) {
    std::stringstream ss(list);
    std::string item;
    while (std::getline(ss, item, ','))
        if (item == map) return true;
    return false;
}

static std::string CampaignTitle(const App& a, const std::string& key) {
    if (GameDataReady(a)) return a.gameData.CampaignTitle(key);
    if (key.rfind("map:", 0) == 0) return key.substr(4);
    if (key.rfind("L4D2C", 0) == 0) return Fmt(T("Campaign %s"), key.substr(5).c_str());
    return key.empty() ? std::string(T("Unknown")) : key;
}

static std::string MapText(const App& a, const std::string& map) {
    return GameDataReady(a) ? a.gameData.DescribeMap(map) : map;
}

static const Campaign* FindCampaign(const App& a, const std::string& key) {
    return GameDataReady(a) ? a.gameData.CampaignByKey(key) : nullptr;
}

// Picture paths (under materials/vgui/) to try for a map, best first.
static std::vector<std::string> MapPictures(const App& a, const std::string& map, const std::string& campaignKey) {
    std::vector<std::string> out;
    int chapter = 0;
    const Campaign* c = GameDataReady(a) ? a.gameData.CampaignForMap(map, &chapter) : nullptr;
    if (c && chapter > 0 && chapter <= (int)c->chapters.size() && !c->chapters[chapter - 1].image.empty())
        out.push_back(c->chapters[chapter - 1].image);
    if (!map.empty()) out.push_back("maps/" + ToLowerAscii(map));
    if (const Campaign* cc = FindCampaign(a, campaignKey))
        if (!cc->image.empty()) out.push_back(cc->image);
    return out;
}

static std::vector<std::string> CampaignPictures(const App& a, const std::string& key, const std::string& maps) {
    std::vector<std::string> out;
    if (const Campaign* c = FindCampaign(a, key))
        if (!c->image.empty()) out.push_back(c->image);
    std::string first = maps.substr(0, maps.find(','));
    for (const std::string& p : MapPictures(a, first, key)) out.push_back(p);
    return out;
}

static ID3D11ShaderResourceView* CreateTexture(const std::vector<uint8_t>& rgba, int w, int h) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{rgba.data(), (UINT)w * 4, 0};
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_device->CreateTexture2D(&d, &init, &tex))) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    g_device->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

// nullptr: not tried yet (out of this frame's budget). Otherwise the entry, srv null if missing.
static const Picture* GetPicture(App& a, const std::string& path) {
    auto it = a.pictures.find(path);
    if (it != a.pictures.end()) return &it->second;
    if (!GameDataReady(a) || a.pictureBudget <= 0) return nullptr;
    --a.pictureBudget;
    Picture pic;
    std::vector<uint8_t> rgba;
    if (a.gameData.LoadVguiImage(path, rgba, pic.w, pic.h)) pic.srv = CreateTexture(rgba, pic.w, pic.h);
    return &(a.pictures[path] = pic);
}

// Draws the first picture that exists, or a dark box while loading / when there is none.
static void DrawPicture(App& a, const std::vector<std::string>& candidates, ImVec2 size) {
    for (const std::string& path : candidates) {
        const Picture* pic = GetPicture(a, path);
        if (!pic) break;
        if (pic->srv) {
            ImGui::Image((ImTextureID)(intptr_t)pic->srv, size);
            return;
        }
    }
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ThemeU32(CurrentTheme().frame));
    ImGui::Dummy(size);
}

// One box per chapter: filled = played in this game, outlined = the current map.
// Returns false (draws nothing) for maps without a known campaign.
static bool DrawChapterBoxes(App& a, const std::string& campaignKey, const std::string& maps,
                             const std::string& currentMap, float h) {
    const Campaign* c = FindCampaign(a, campaignKey);
    if (!c || c->chapters.empty()) return false;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = h * 1.8f, gap = std::max(2.0f, h * 0.3f);
    for (size_t i = 0; i < c->chapters.size(); ++i) {
        const Chapter& ch = c->chapters[i];
        ImVec2 a0(p.x + i * (w + gap), p.y), a1(a0.x + w, a0.y + h);
        bool played = HasMap(maps, ch.map);
        dl->AddRectFilled(a0, a1, played ? ThemeU32(kAccent) : ThemeU32(CurrentTheme().text, 0.16f));
        if (!currentMap.empty() && ch.map == currentMap) dl->AddRect(a0, a1, ThemeU32(CurrentTheme().text), 0, 0, S(1.5f));
        if (ImGui::IsMouseHoveringRect(a0, a1) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
            ImGui::SetTooltip("%d. %s%s", (int)i + 1, ch.name.c_str(), played ? "" : T(" (not played)"));
    }
    ImGui::Dummy(ImVec2(c->chapters.size() * (w + gap) - gap, h));
    return true;
}

// "3/5" chapters played in this game, plus whether the finale was reached.
static void ChapterProgress(App& a, const std::string& campaignKey, const std::string& maps, int& played, int& total,
                            bool& finale) {
    played = total = 0;
    finale = false;
    const Campaign* c = FindCampaign(a, campaignKey);
    if (!c) return;
    total = (int)c->chapters.size();
    for (const Chapter& ch : c->chapters)
        if (HasMap(maps, ch.map)) ++played;
    finale = total > 0 && HasMap(maps, c->chapters.back().map);
}

static std::string ServerName(const GameRow& g) {
    if (!g.hostname.empty()) return g.hostname;
    std::string s = g.server.substr(0, g.server.find(" | "));
    return s.empty() ? std::string(T("Unknown server")) : s;
}

static void RefreshData(App& a, bool force = false) {
    double t = NowSec();
    if (!force && t < a.nextRefresh) return;
    a.nextRefresh = t + 1.0;

    a.lobby = a.tracker->Lobby();
    a.lobbyRows.clear();
    for (const LobbyPlayer& lp : a.lobby.players) {
        LobbyRow r;
        r.lobby = lp;
        a.db.GetPlayer(lp.steamId, r.info);
        r.previousSeen = a.db.PreviousEncounterEnd(lp.steamId, lp.encounterId);
        for (const NameEntry& n : a.db.GetNames(lp.steamId))   // newest first
            if (n.name != lp.name) { r.otherName = n.name; break; }
        a.lobbyRows.push_back(r);
    }
    a.currentGameFound = a.lobby.gameId && a.db.GetGame(a.lobby.gameId, a.currentGame);
    a.history = a.db.ListPlayers();
    a.historyViewDirty = true;
    a.games = a.db.ListGames(1000);
    a.events = a.tracker->Events();
    a.chat = a.db.GetChat(0, Trim(a.chatSearchBuf), a.chatLimit);
    if (a.selected) LoadDetail(a, false);
    if (a.selectedGame) LoadGame(a);
    a.fetchError = a.fetcher.LastError();
    a.friendsStatus = a.fetcher.FriendsStatus();

    a.blocked = a.db.ListBlocked();
    {
        std::lock_guard<std::mutex> lk(a.asyncMu);
        if (!a.asyncToasts.empty()) Toast(a, a.asyncToasts.back());
        a.asyncToasts.clear();
    }
    // On a blocked server anyway (joined before the tracker saw it, or matched by name): leave.
    bool fresh = a.lobby.updated > 0 && NowUnix() - a.lobby.updated <= a.cfg.pollSeconds * 3 + 5;
    a.lobbies = a.lobbyBrowser.Lobbies();
    a.lobbiesAt = a.lobbyBrowser.UpdatedAt();
    a.lobbyError = a.lobbyBrowser.Error();
    if (ServerTools(a) && a.cfg.autoLeaveBlocked && fresh && a.lobby.inGame && a.lobby.gameId && a.lobby.gameId != a.leftGameId &&
        a.db.IsServerBlocked(IpOnly(a.lobby.connectAddress), a.lobby.hostname)) {
        a.leftGameId = a.lobby.gameId;
        LeaveBlockedServer(a, a.lobby.hostname);
    }
}

static void RefreshHudFrame(App& a) {
    double t = NowSec();
    if (t < a.nextHudRefresh) return;
    a.nextHudRefresh = t + 0.25;
    HudFrame& f = a.hudFrame;
    bool fresh = a.lobby.updated > 0 && NowUnix() - a.lobby.updated <= a.cfg.pollSeconds * 3 + 5;
    f.connected = a.netcon.Connected();
    f.inGame = f.connected && fresh && a.lobby.inGame;
    f.map = MapText(a, a.lobby.map);
    f.hostname = a.lobby.hostname;
    f.address = a.lobby.connectAddress.empty() ? a.lobby.address : a.lobby.connectAddress;
    f.joining = f.connected && a.lobby.joiningAt > 0 && NowUnix() - a.lobby.joiningAt <= 90;
    f.joiningName = a.lobby.joiningName;
    f.joiningAddress = a.lobby.joiningAddress;
    f.joiningMap = a.lobby.joiningMap.empty() ? "" : MapText(a, a.lobby.joiningMap);
    f.bots = a.lobby.bots;
    f.players.clear();
    for (const LobbyRow& r : a.lobbyRows) {
        HudPlayer p;
        p.name = r.lobby.name;
        p.sessions = r.info.sessions;
        p.banned = r.info.vacBans > 0 || r.info.gameBans > 0 || r.info.communityBanned;
        p.hasNote = !r.info.note.empty();
        p.tags = r.info.tags;
        p.trust = r.info.trust;
        p.isFriend = r.info.isFriend;
        f.players.push_back(std::move(p));
    }
    f.events = a.tracker->Events();
}

// ---------------------------------------------------------------- UI helpers

static const ImVec4 kGreen(0.40f, 0.85f, 0.45f, 1.0f);
static const ImVec4 kRed(1.00f, 0.38f, 0.35f, 1.0f);
static const ImVec4 kYellow(1.00f, 0.80f, 0.30f, 1.0f);
static const ImVec4 kBlue(0.45f, 0.70f, 1.00f, 1.0f);

static void DrawAvatar(App& a, uint64_t sid, const std::string& url, float size) {
    ID3D11ShaderResourceView* srv = a.avatars.Get(sid, url);
    if (srv) {
        ImGui::Image((ImTextureID)(intptr_t)srv, ImVec2(size, size));
    } else {
        ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + size, p.y + size), ThemeU32(CurrentTheme().frameHover));
        ImGui::Dummy(ImVec2(size, size));
    }
}

static void CenterTextInRow(float rowH) {
    float pad = (rowH - ImGui::GetTextLineHeight()) * 0.5f;
    if (pad > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + pad);
}

static bool IsBanned(const PlayerInfo& p) { return p.vacBans > 0 || p.gameBans > 0 || p.communityBanned; }

static std::string HoursText(const PlayerInfo& p) {
    if (p.l4d2Minutes >= 0) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld h", p.l4d2Minutes / 60);
        return buf;
    }
    if (p.fetchedAt == 0) return "...";
    return T("private");
}

static void DrawBadges(const PlayerInfo& p, bool firstTime) {
    bool any = false;
    auto badge = [&](const ImVec4& col, const char* text) {
        if (any) ImGui::SameLine();
        ImGui::TextColored(col, "%s", text);
        any = true;
    };
    if (firstTime) badge(kGreen, T("NEW"));
    if (p.isFriend) badge(kFriendColor, T("FRIEND"));
    if (p.trust) badge(TrustColor(p.trust), TrustLabel(p.trust));
    if (IsBanned(p)) badge(kRed, p.vacBans > 0 ? T("VAC BAN") : T("BAN"));
    if (!p.tags.empty()) badge(kYellow, p.tags.c_str());
    if (!p.note.empty()) badge(kBlue, T("note"));
    if (!any) ImGui::TextDisabled("-");
}

static const char* kRepoUrl = "https://github.com/fxrkn/l4d2-tracker";

// Combo with labels translated when shown.
static bool ComboT(const char* label, int* value, const char* const* items, int count) {
    std::vector<const char*> shown(count);
    for (int i = 0; i < count; ++i) shown[i] = T(items[i]);
    return ImGui::Combo(label, value, shown.data(), count);
}

static void OpenUrl(const std::string& url) {
    ShellExecuteW(nullptr, L"open", Widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static std::string ProfileUrl(const PlayerInfo& p) {
    return p.profileUrl.empty() ? "https://steamcommunity.com/profiles/" + std::to_string(p.steamId) : p.profileUrl;
}

// ---------------------------------------------------------------- Title bar (borderless window)

static void DrawTitleBar() {
    const float h = S(34);
    const float bw = S(46);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 wp = ImGui::GetWindowPos();
    float ww = ImGui::GetWindowWidth();
    dl->AddRectFilled(wp, ImVec2(wp.x + ww, wp.y + h), ThemeU32(CurrentTheme().titleBar));

    ImGui::SetCursorPos(ImVec2(S(12), (h - ImGui::GetTextLineHeight()) * 0.5f));
    ImGui::TextColored(kAccent, "L4D2");
    ImGui::SameLine(0, S(6));
    ImGui::TextUnformatted(T("Player Tracker"));
    ImGui::SameLine(0, S(12));
    if (g_app && g_app->cfg.mainHotkey) {
        std::string hint = KeyName(g_app->cfg.mainKey, g_app->cfg.mainKeyMods) + T(": show / hide");
        if (g_app->cfg.hudHotkey) hint += "    " + KeyName(g_app->cfg.hudKey, g_app->cfg.hudKeyMods) + ": HUD";
        ImGui::TextDisabled("%s", hint.c_str());
    }

    float x0 = ww - bw * 3;
    bool maximized = IsZoomed(g_hwnd) != 0;
    for (int i = 0; i < 3; ++i) {
        ImGui::SetCursorPos(ImVec2(x0 + bw * i, 0));
        ImGui::PushID(i);
        bool clicked = ImGui::InvisibleButton("##tb", ImVec2(bw, h));
        bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        ImVec2 p0(wp.x + x0 + bw * i, wp.y);
        ImVec2 p1(p0.x + bw, p0.y + h);
        if (hovered) dl->AddRectFilled(p0, p1, i == 2 ? IM_COL32(196, 43, 28, 255) : IM_COL32(255, 255, 255, 24));
        ImVec2 c((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);
        float r = S(5);
        ImU32 col = ThemeU32(CurrentTheme().text);
        float th = S(1.0f);
        if (i == 0) {
            dl->AddLine(ImVec2(c.x - r, c.y), ImVec2(c.x + r, c.y), col, th);
            if (clicked) ShowWindow(g_hwnd, SW_MINIMIZE);
        } else if (i == 1) {
            if (maximized) {
                dl->AddRect(ImVec2(c.x - r + S(2), c.y - r), ImVec2(c.x + r, c.y + r - S(2)), col, 0, 0, th);
                dl->AddRectFilled(ImVec2(c.x - r, c.y - r + S(2)), ImVec2(c.x + r - S(2), c.y + r), ThemeU32(CurrentTheme().titleBar));
                dl->AddRect(ImVec2(c.x - r, c.y - r + S(2)), ImVec2(c.x + r - S(2), c.y + r), col, 0, 0, th);
            } else {
                dl->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 0, 0, th);
            }
            if (clicked) ShowWindow(g_hwnd, maximized ? SW_RESTORE : SW_MAXIMIZE);
        } else {
            dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, th);
            dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), col, th);
            if (clicked) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        }
    }

    // GitHub button, left of the window buttons: the GitHub mark drawn with a few shapes
    float gx = x0 - bw;
    ImGui::SetCursorPos(ImVec2(gx, 0));
    bool ghClicked = ImGui::InvisibleButton("##github", ImVec2(bw, h));
    bool ghHovered = ImGui::IsItemHovered();
    if (ghHovered) {
        dl->AddRectFilled(ImVec2(wp.x + gx, wp.y), ImVec2(wp.x + gx + bw, wp.y + h), IM_COL32(255, 255, 255, 24));
        ImGui::SetTooltip(T("Source code on GitHub\n%s"), kRepoUrl);
    }
    if (ghClicked) OpenUrl(kRepoUrl);
    {
        ImVec2 c(wp.x + gx + bw * 0.5f, wp.y + h * 0.5f);
        ImU32 fg = ThemeU32(ghHovered ? CurrentTheme().text : CurrentTheme().textDim);
        ImU32 bg = ThemeU32(CurrentTheme().titleBar);
        dl->AddCircleFilled(c, S(8.5f), fg, 32);
        dl->AddCircleFilled(ImVec2(c.x, c.y - S(0.6f)), S(4.3f), bg, 24);                      // head
        dl->AddTriangleFilled(ImVec2(c.x - S(4.3f), c.y - S(1.6f)), ImVec2(c.x - S(3.9f), c.y - S(5.8f)),
                              ImVec2(c.x - S(1.3f), c.y - S(4.0f)), bg);                       // ears
        dl->AddTriangleFilled(ImVec2(c.x + S(4.3f), c.y - S(1.6f)), ImVec2(c.x + S(3.9f), c.y - S(5.8f)),
                              ImVec2(c.x + S(1.3f), c.y - S(4.0f)), bg);
        dl->AddRectFilled(ImVec2(c.x - S(1.9f), c.y + S(2.5f)), ImVec2(c.x + S(1.9f), c.y + S(8.5f)), bg);   // neck
        dl->AddLine(ImVec2(c.x - S(1.9f), c.y + S(5.2f)), ImVec2(c.x - S(5.0f), c.y + S(3.4f)), bg, S(1.3f)); // tail
        dl->AddCircle(c, S(8.5f), fg, 32, S(1.0f));   // keep the outer edge round where the neck cuts it
    }

    g_titleBarHeight = h;
    g_titleButtonsX = gx;
    ImGui::SetCursorPos(ImVec2(0, h));
}

// ---------------------------------------------------------------- Panels

static void DrawStatusBar(App& a) {
    bool fresh = a.lobby.updated > 0 && NowUnix() - a.lobby.updated <= a.cfg.pollSeconds * 3 + 5;
    bool joining = a.lobby.joiningAt > 0 && NowUnix() - a.lobby.joiningAt <= 90;
    if (!a.netcon.Connected()) {
        ImGui::TextColored(kYellow, T("Waiting for the game"));
        ImGui::SameLine();
        ImGui::TextDisabled(T("(launch it with -netconport %d)"), a.cfg.netconPort);
    } else if (joining) {
        const std::string& name = a.lobby.joiningName.empty() ? a.lobby.joiningAddress : a.lobby.joiningName;
        bool cjk = HasCjk(a.lobby.joiningName);
        ImGui::TextColored(kYellow, T("Joining"));
        ImGui::SameLine();
        ImGui::TextColored(cjk ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", name.c_str());
        if (cjk) { ImGui::SameLine(); ImGui::TextColored(kRed, T("CJK SERVER")); }
        if (!a.lobby.joiningName.empty()) { ImGui::SameLine(); ImGui::TextDisabled("| %s", a.lobby.joiningAddress.c_str()); }
        BlockButton(a, a.lobby.joiningAddress, IpOnly(a.lobby.joiningAddress).empty() ? a.lobby.joiningName : "");
    } else if (!fresh) {
        ImGui::TextColored(kYellow, T("Console connected, waiting for status..."));
    } else if (!a.lobby.inGame) {
        ImGui::TextColored(kGreen, T("Console connected"));
        ImGui::SameLine();
        ImGui::TextDisabled(T("| Not in a game (main menu)"));
    } else {
        ImGui::TextColored(kGreen, T("In game"));
        ImGui::SameLine();
        const std::string& addr = a.lobby.connectAddress.empty() ? a.lobby.address : a.lobby.connectAddress;
        ImGui::TextDisabled(T("| %s | %s | %s | %d players, %d bots"), a.lobby.hostname.c_str(), addr.c_str(),
                            MapText(a, a.lobby.map).c_str(), (int)a.lobby.players.size(), a.lobby.bots);
        if (HasCjk(a.lobby.hostname)) { ImGui::SameLine(); ImGui::TextColored(kRed, T("CJK SERVER")); }
        BlockButton(a, a.lobby.connectAddress, a.lobby.hostname);
    }

    const char* apiText;
    ImVec4 apiCol;
    if (a.cfg.apiKey.empty()) { apiText = T("Steam API: no key"); apiCol = kYellow; }
    else if (!a.fetchError.empty()) { apiText = a.fetchError.c_str(); apiCol = kRed; }
    else { apiText = T("Steam API: ready"); apiCol = kGreen; }
    float w = ImGui::CalcTextSize(apiText).x;
    ImGui::SameLine(ImGui::GetWindowWidth() - w - ImGui::GetStyle().WindowPadding.x);
    ImGui::TextColored(apiCol, "%s", apiText);
}

static void DrawGameRowCampaign(App& a, const GameRow& g, float boxH) {
    int played, total;
    bool finale;
    ChapterProgress(a, g.campaign, g.maps, played, total, finale);
    ImGui::TextUnformatted(CampaignTitle(a, g.campaign).c_str());
    if (total > 0) {
        ImGui::SameLine();
        if (finale) ImGui::TextColored(kGreen, T("%d/%d finale"), played, total);
        else ImGui::TextDisabled("%d/%d", played, total);
    }
    DrawChapterBoxes(a, g.campaign, g.maps, "", boxH);
}

static void OpenGame(App& a, int64_t id) {
    SelectGame(a, id);
    a.switchTab = 1;
}

static void DrawDetail(App& a) {
    float closeW = ImGui::CalcTextSize(T("Close")).x + ImGui::GetStyle().FramePadding.x * 2;
    float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::TextDisabled(T("PLAYER"));
    ImGui::SameLine(right - closeW);
    if (ImGui::SmallButton(T("Close"))) {
        a.cfg.detailOpen = false;
        SaveConfigSoon(a);
    }
    ImGui::Separator();

    if (!a.selected) {
        ImGui::TextDisabled(T("Click a player to see details."));
        return;
    }
    if (!a.detailFound) {
        ImGui::TextDisabled(T("Player not found."));
        return;
    }
    PlayerInfo& p = a.detail;

    DrawAvatar(a, p.steamId, p.avatarUrl, S(64));
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextColored(p.trust == TrustAvoid || IsBanned(p) ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                       p.name.c_str());
    ImGui::PopFont();
    if (p.isFriend) {
        ImGui::TextColored(kFriendColor, T("Steam friend"));
        ImGui::SameLine();
    }
    if (!p.persona.empty() && p.persona != p.name) ImGui::TextDisabled(T("Steam: %s"), p.persona.c_str());
    else if (p.isFriend) ImGui::NewLine();
    if (a.detailNames.size() > 1) {
        std::string was;
        for (const NameEntry& n : a.detailNames) {
            if (n.name == p.name) continue;
            if (!was.empty()) was += ", ";
            was += n.name;
            if (was.size() > 60) { was += ", ..."; break; }
        }
        ImGui::TextColored(kYellow, T("Previously: %s"), was.c_str());
    }
    if (ImGui::SmallButton(T("Open profile"))) OpenUrl(ProfileUrl(p));
    ImGui::SameLine();
    if (ImGui::SmallButton(T("Copy ID"))) {
        ImGui::SetClipboardText(std::to_string(p.steamId).c_str());
        Toast(a, T("SteamID copied."));
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(T("Refresh profile"))) {
        a.fetcher.Enqueue(p.steamId);
        Toast(a, T("Refreshing Steam profile..."));
    }
    ImGui::EndGroup();

    // Your verdict, one click
    ImGui::Spacing();
    static const char* trustNames[] = {N_("No verdict"), N_("Trusted"), N_("Sus"), N_("Avoid")};
    for (int i = 0; i < 4; ++i) {
        if (i) ImGui::SameLine(0, S(2));
        bool on = p.trust == i;
        ImVec4 col = i ? TrustColor(i) : ImVec4(0.45f, 0.47f, 0.50f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, on ? ImVec4(col.x * 0.55f, col.y * 0.55f, col.z * 0.55f, 1.0f)
                                                  : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(col.x * 0.45f, col.y * 0.45f, col.z * 0.45f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, on ? ImVec4(1, 1, 1, 1) : col);
        ImGui::PushID(i);
        if (ImGui::Button(trustNames[i]) && !on) {
            a.db.SaveTrust(p.steamId, i);
            RefreshData(a, true);
            Toast(a, i ? Fmt(T("Marked as %s."), T(trustNames[i])) : std::string(T("Verdict cleared.")));
        }
        ImGui::PopID();
        ImGui::PopStyleColor(3);
    }

    ImGui::Spacing();
    if (ImGui::BeginTable("info", 2, ImGuiTableFlags_SizingFixedFit)) {
        auto row = [](const char* label) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", label);
            ImGui::TableNextColumn();
        };
        row(T("First met"));
        ImGui::Text("%s", FormatDate(p.firstSeen).c_str());
        row(T("Last met"));
        ImGui::Text("%s (%s)", FormatDate(p.lastSeen).c_str(), FormatAgo(p.lastSeen).c_str());
        row(T("Games together"));
        ImGui::Text("%d", p.sessions);
        row(T("Time together"));
        ImGui::Text("%s", FormatDuration(p.seconds).c_str());
        row(T("L4D2 hours"));
        ImGui::Text("%s", HoursText(p).c_str());
        row(T("Steam account"));
        if (p.timeCreated > 0)
            ImGui::Text(T("%s (%lld years old)"), FormatDay(p.timeCreated).c_str(),
                        (NowUnix() - p.timeCreated) / (365LL * 86400));
        else
            ImGui::TextDisabled("%s", p.fetchedAt ? T("private") : "-");
        row(T("Country"));
        ImGui::Text("%s", p.country.empty() ? "-" : p.country.c_str());
        row(T("Profile"));
        if (p.fetchedAt == 0) ImGui::TextDisabled(T("not fetched yet"));
        else ImGui::Text("%s", p.visibility == 3 ? T("Public") : T("Private"));
        row(T("Bans"));
        if (p.fetchedAt == 0) ImGui::TextDisabled("-");
        else if (!IsBanned(p)) ImGui::TextColored(kGreen, T("Clean"));
        else {
            ImGui::TextColored(kRed, T("%d VAC, %d game ban(s)%s"), p.vacBans, p.gameBans,
                               p.communityBanned ? T(", community ban") : "");
            if (p.daysSinceBan > 0) ImGui::TextDisabled(T("last ban %d days ago"), p.daysSinceBan);
        }
        row(T("Profile data"));
        ImGui::TextDisabled("%s", p.fetchedAt ? FormatAgo(p.fetchedAt).c_str() : "-");
        ImGui::EndTable();
    }

    ImGui::SeparatorText(T("Note and tags"));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##tags", T("tags: good medic, rusher, afk..."), a.tagsBuf, sizeof(a.tagsBuf));
    ImGui::InputTextMultiline("##note", a.noteBuf, sizeof(a.noteBuf), ImVec2(-1, ImGui::GetTextLineHeight() * 4));
    if (ImGui::Button(T("Save"))) {
        a.db.SaveNote(p.steamId, a.noteBuf, Trim(a.tagsBuf));
        RefreshData(a, true);
        Toast(a, T("Note saved."));
    }

    char header[64];
    snprintf(header, sizeof(header), "%s###games", Fmt(T("Games together (%d)"), (int)a.detailGames.size()).c_str());
    if (ImGui::CollapsingHeader(header, ImGuiTreeNodeFlags_DefaultOpen)) {
        if (a.detailGames.empty()) ImGui::TextDisabled(T("Games are recorded from this version on."));
        const float rowH = S(40);
        if (!a.detailGames.empty() &&
            ImGui::BeginTable("pgames", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, rowH * 2);
            ImGui::TableSetupColumn(T("Campaign"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(T("When"));
            for (const GameRow& g : a.detailGames) {
                ImGui::PushID((void*)(intptr_t)g.id);
                ImGui::TableNextRow(0, rowH);
                ImGui::TableNextColumn();
                ImVec2 cursor = ImGui::GetCursorPos();
                if (ImGui::Selectable("##g", false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                      ImVec2(0, rowH)))
                    OpenGame(a, g.id);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("%s\nClick to open this game"), ServerName(g).c_str());
                ImGui::SetCursorPos(cursor);
                DrawPicture(a, CampaignPictures(a, g.campaign, g.maps), ImVec2(rowH * 2, rowH));
                ImGui::TableNextColumn();
                DrawGameRowCampaign(a, g, S(7));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(FormatAgo(g.start).c_str());
                ImGui::TextDisabled("%s", FormatDuration(std::max<int64_t>(0, g.left - g.joined)).c_str());
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
    }

    if (!a.detailEncounters.empty()) {
        snprintf(header, sizeof(header), "%s###enc", Fmt(T("Earlier encounters (%d)"), (int)a.detailEncounters.size()).c_str());
        if (ImGui::CollapsingHeader(header)) {
            ImGui::TextDisabled(T("Recorded before campaigns were tracked."));
            if (ImGui::BeginTable("enc", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn(T("Date"));
                ImGui::TableSetupColumn(T("Duration"));
                ImGui::TableSetupColumn(T("Maps"), ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                for (const Encounter& e : a.detailEncounters) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%s", FormatDate(e.start).c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%s", FormatDuration(e.end - e.start).c_str());
                    ImGui::TableNextColumn();
                    std::string first = e.maps.substr(0, e.maps.find(','));
                    ImGui::TextWrapped("%s", e.maps.empty() ? "-" : MapText(a, first).c_str());
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s", e.server.c_str(), e.maps.c_str());
                }
                ImGui::EndTable();
            }
        }
    }

    snprintf(header, sizeof(header), "%s###names", Fmt(T("Name history (%d)"), (int)a.detailNames.size()).c_str());
    if (ImGui::CollapsingHeader(header)) {
        for (const NameEntry& n : a.detailNames)
            ImGui::BulletText("%s  (%s - %s)", n.name.c_str(), FormatDay(n.firstSeen).c_str(), FormatDay(n.lastSeen).c_str());
    }

    snprintf(header, sizeof(header), "%s###chat", Fmt(T("Chat (%d)"), (int)a.detailChat.size()).c_str());
    if (ImGui::CollapsingHeader(header)) {
        if (a.detailChat.empty()) ImGui::TextDisabled(T("No messages yet."));
        for (const ChatEntry& c : a.detailChat) {
            ImGui::TextDisabled("%s%s", FormatDate(c.time).c_str(), c.team ? (std::string("  ") + T("(team)")).c_str() : "");
            ImGui::SameLine();
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextUnformatted(c.message.c_str());
            ImGui::PopTextWrapPos();
        }
    }
}

static void DrawActivity(App& a) {
    if (a.events.empty()) {
        ImGui::TextDisabled(T("Joins, leaves, map changes and chat will show up here."));
        return;
    }
    for (auto it = a.events.rbegin(); it != a.events.rend(); ++it) DrawEventLine(*it, true);
}

static void DrawChat(App& a) {
    ImGui::SetNextItemWidth(S(260));
    if (ImGui::InputTextWithHint("##chatsearch", T("Search messages or names"), a.chatSearchBuf, sizeof(a.chatSearchBuf)))
        RefreshData(a, true);
    ImGui::SameLine();
    ImGui::TextDisabled(T("%d messages, newest first. Everything is saved, also from past sessions."), (int)a.chat.size());

    if (!ImGui::BeginTable("chat", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                                          ImGuiTableFlags_Resizable))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(T("Time"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Player"), ImGuiTableColumnFlags_WidthFixed, S(150));
    ImGui::TableSetupColumn(T("Message"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(T("Map"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    const ChatEntry* prev = nullptr;
    for (const ChatEntry& c : a.chat) {
        // A header row for each game (older messages: new server or a long pause).
        bool newGroup = !prev || (c.gameId || prev->gameId ? c.gameId != prev->gameId
                                                           : prev->server != c.server || prev->time - c.time > 30 * 60);
        if (newGroup) {
            ImGui::TableNextRow();
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ThemeU32(CurrentTheme().select, 0.6f));
            ImGui::TableNextColumn();
            ImGui::TextColored(kAccent, "%s", FormatDay(c.time).c_str());
            ImGui::TableNextColumn();
            if (!c.map.empty()) {
                const GameData* gd = GameDataReady(a) ? &a.gameData : nullptr;
                ImGui::TextColored(kAccent, "%s", CampaignTitle(a, Tracker::CampaignKey(gd, c.map, nullptr)).c_str());
            }
            ImGui::TableNextColumn();
            std::string server = c.server.substr(0, c.server.find(" | "));
            ImGui::TextColored(kAccent, "%s", server.empty() ? T("Unknown server") : server.c_str());
            ImGui::TableNextColumn();
            if (c.gameId) {
                ImGui::PushID((void*)(intptr_t)(-c.id));
                if (ImGui::SmallButton(T("Open game"))) OpenGame(a, c.gameId);
                ImGui::PopID();
            }
        }
        prev = &c;

        ImGui::PushID((void*)(intptr_t)c.id);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", FormatDate(c.time).c_str());
        ImGui::TableNextColumn();
        bool self = c.steamId == a.selfId;
        if (self) {
            ImGui::TextColored(kAccent, T("You"));
        } else if (ImGui::Selectable(c.name.c_str(), a.selected == c.steamId)) {
            Select(a, c.steamId);
        }
        ImGui::TableNextColumn();
        if (c.team) { ImGui::TextDisabled(T("(team)")); ImGui::SameLine(); }
        ImGui::TextWrapped("%s", c.message.c_str());
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", MapText(a, c.map).c_str());
        ImGui::PopID();
    }
    if ((int)a.chat.size() >= a.chatLimit) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        ImGui::TableNextColumn();
        if (ImGui::Button(T("Load older messages"))) {
            a.chatLimit += 500;
            RefreshData(a, true);
        }
    }
    ImGui::EndTable();
}

// Picture of the current map, campaign and chapter progress.
static void DrawCurrentGameHeader(App& a) {
    bool fresh = a.lobby.updated > 0 && NowUnix() - a.lobby.updated <= a.cfg.pollSeconds * 3 + 5;
    if (!fresh || !a.lobby.inGame) return;
    const float h = S(76);
    const GameData* gd = GameDataReady(a) ? &a.gameData : nullptr;
    std::string key = Tracker::CampaignKey(gd, a.lobby.map, nullptr);
    std::string maps = a.currentGameFound ? a.currentGame.maps : a.lobby.map;

    DrawPicture(a, MapPictures(a, a.lobby.map, key), ImVec2(h * 2, h));
    ImGui::SameLine(0, S(12));
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
    ImGui::TextUnformatted(CampaignTitle(a, key).c_str());
    ImGui::PopFont();
    int chapter = 0;
    const Campaign* c = gd ? gd->CampaignForMap(a.lobby.map, &chapter) : nullptr;
    if (c && chapter > 0 && chapter <= (int)c->chapters.size()) {
        ImGui::Text(T("Chapter %d/%d: %s"), chapter, (int)c->chapters.size(), c->chapters[chapter - 1].name.c_str());
        ImGui::SameLine(0, S(12));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (ImGui::GetTextLineHeight() - S(10)) * 0.5f);
        DrawChapterBoxes(a, key, maps, a.lobby.map, S(10));
    } else {
        ImGui::TextDisabled("%s", a.lobby.map.c_str());
    }
    std::string since = a.lobby.gameStart ? "  |  " + Fmt(T("playing for %s"), FormatDuration(NowUnix() - a.lobby.gameStart).c_str()) : "";
    ImGui::TextDisabled("%s%s", a.lobby.hostname.c_str(), since.c_str());
    ImGui::EndGroup();
    ImGui::Spacing();
}

static void DrawLobby(App& a) {
    if (a.lobbyRows.empty()) {
        ImGui::Spacing();
        if (!a.netcon.Connected()) {
            ImGui::TextWrapped(T("Can't reach the game console. In Steam, open Left 4 Dead 2 > Properties > "
                               "Launch options, add this and restart the game:"));
            ImGui::TextColored(kYellow, T("-netconport %d"), a.cfg.netconPort);
        } else {
            ImGui::TextDisabled(T("No other players in the lobby right now."));
        }
        return;
    }

    const float rowH = S(34);
    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("lobby", 7, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, rowH);
    ImGui::TableSetupColumn(T("Player"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(T("Met"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Previous"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Together"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("L4D2", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Status"), ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableHeadersRow();

    for (const LobbyRow& r : a.lobbyRows) {
        const PlayerInfo& p = r.info;
        bool firstTime = p.sessions <= 1;
        ImGui::PushID((void*)(intptr_t)r.lobby.steamId);
        ImGui::TableNextRow(0, rowH);

        ImGui::TableNextColumn();
        ImVec2 cursor = ImGui::GetCursorPos();
        if (ImGui::Selectable("##row", a.selected == r.lobby.steamId,
                              ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
            Select(a, r.lobby.steamId);
        ImGui::SetCursorPos(cursor);
        DrawAvatar(a, r.lobby.steamId, p.avatarUrl, rowH);

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        if (IsBanned(p) || p.trust == TrustAvoid) ImGui::TextColored(kRed, "%s", r.lobby.name.c_str());
        else ImGui::TextUnformatted(r.lobby.name.c_str());
        if (!r.otherName.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(kYellow, T("(was %s)"), r.otherName.c_str());
        }

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        if (firstTime) ImGui::TextColored(kGreen, T("First game"));
        else ImGui::Text(T("%d games"), p.sessions);

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        ImGui::Text("%s", r.previousSeen > 0 ? FormatAgo(r.previousSeen).c_str() : "-");

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        ImGui::Text("%s", FormatDuration(p.seconds).c_str());

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        ImGui::Text("%s", HoursText(p).c_str());

        ImGui::TableNextColumn();
        CenterTextInRow(rowH);
        DrawBadges(p, firstTime);

        ImGui::PopID();
    }
    ImGui::EndTable();
}

static bool MatchesSearch(const PlayerInfo& p, const std::string& q) {
    if (q.empty()) return true;
    for (const std::string* field : {&p.name, &p.persona, &p.tags, &p.note})
        if (ToLowerAscii(*field).find(q) != std::string::npos) return true;
    return std::to_string(p.steamId).find(q) != std::string::npos;
}

static void SortHistory(App& a, const ImGuiTableSortSpecs* specs) {
    std::string q = ToLowerAscii(Trim(a.searchBuf));
    a.historyView.clear();
    for (int i = 0; i < (int)a.history.size(); ++i)
        if (MatchesSearch(a.history[i], q)) a.historyView.push_back(i);
    if (!specs || specs->SpecsCount == 0) return;

    const ImGuiTableColumnSortSpecs& s = specs->Specs[0];
    bool asc = s.SortDirection == ImGuiSortDirection_Ascending;
    auto key = [&](const PlayerInfo& p) -> int64_t {
        switch (s.ColumnUserID) {
            case 1: return p.sessions;
            case 2: return p.seconds;
            case 3: return p.lastSeen;
            case 4: return p.firstSeen;
            case 5: return p.l4d2Minutes;
            case 6: return (int64_t)p.vacBans * 100 + p.gameBans;
            default: return 0;
        }
    };
    std::stable_sort(a.historyView.begin(), a.historyView.end(), [&](int ia, int ib) {
        const PlayerInfo& x = a.history[ia];
        const PlayerInfo& y = a.history[ib];
        if (s.ColumnUserID == 0) {
            int c = _stricmp(x.name.c_str(), y.name.c_str());
            return asc ? c < 0 : c > 0;
        }
        return asc ? key(x) < key(y) : key(x) > key(y);
    });
}

static void ExportCsv(App& a) {
    std::string path = a.dataDir + "\\players.csv";
    if (a.db.ExportCsv(path)) {
        Toast(a, T("Exported: players.csv"));
        ShellExecuteW(nullptr, L"open", L"explorer.exe", Widen("/select,\"" + path + "\"").c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        Toast(a, T("Couldn't write the CSV (is it open in Excel?)."));
    }
}

static void DrawHistory(App& a) {
    ImGui::SetNextItemWidth(S(260));
    if (ImGui::InputTextWithHint("##search", T("Search: name, SteamID, tag, note"), a.searchBuf, sizeof(a.searchBuf)))
        a.historyViewDirty = true;
    ImGui::SameLine();
    ImGui::TextDisabled(T("%d / %d players"), (int)a.historyView.size(), (int)a.history.size());
    ImGui::SameLine();
    if (ImGui::Button(T("Export CSV"))) ExportCsv(a);

    const float rowH = S(28);
    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable("history", 8, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn(T("Player"), ImGuiTableColumnFlags_WidthStretch, 0, 0);
    ImGui::TableSetupColumn(T("Games"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 0, 1);
    ImGui::TableSetupColumn(T("Together"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 0, 2);
    ImGui::TableSetupColumn(T("Last met"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort |
                                            ImGuiTableColumnFlags_PreferSortDescending, 0, 3);
    ImGui::TableSetupColumn(T("First met"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 0, 4);
    ImGui::TableSetupColumn("L4D2", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 0, 5);
    ImGui::TableSetupColumn(T("Bans"), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, 0, 6);
    ImGui::TableSetupColumn(T("Tags / note"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoSort, 0.6f, 7);
    ImGui::TableHeadersRow();

    ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (a.historyViewDirty || (specs && specs->SpecsDirty)) {
        SortHistory(a, specs);
        if (specs) specs->SpecsDirty = false;
        a.historyViewDirty = false;
    }

    ImGuiListClipper clipper;
    clipper.Begin((int)a.historyView.size(), rowH);
    while (clipper.Step()) {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const PlayerInfo& p = a.history[a.historyView[row]];
            ImGui::PushID((void*)(intptr_t)p.steamId);
            ImGui::TableNextRow(0, rowH);

            ImGui::TableNextColumn();
            ImVec2 cursor = ImGui::GetCursorPos();
            if (ImGui::Selectable("##row", a.selected == p.steamId,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
                Select(a, p.steamId);
            ImGui::SetCursorPos(cursor);
            DrawAvatar(a, p.steamId, p.avatarUrl, rowH);
            ImGui::SameLine();
            CenterTextInRow(rowH);
            if (IsBanned(p) || p.trust == TrustAvoid) ImGui::TextColored(kRed, "%s", p.name.c_str());
            else ImGui::TextUnformatted(p.name.c_str());

            ImGui::TableNextColumn(); CenterTextInRow(rowH); ImGui::Text("%d", p.sessions);
            ImGui::TableNextColumn(); CenterTextInRow(rowH); ImGui::Text("%s", FormatDuration(p.seconds).c_str());
            ImGui::TableNextColumn(); CenterTextInRow(rowH); ImGui::Text("%s", FormatAgo(p.lastSeen).c_str());
            ImGui::TableNextColumn(); CenterTextInRow(rowH); ImGui::Text("%s", FormatDay(p.firstSeen).c_str());
            ImGui::TableNextColumn(); CenterTextInRow(rowH); ImGui::Text("%s", HoursText(p).c_str());
            ImGui::TableNextColumn(); CenterTextInRow(rowH);
            if (p.fetchedAt == 0) ImGui::TextDisabled("-");
            else if (IsBanned(p)) ImGui::TextColored(kRed, T("%d VAC / %d"), p.vacBans, p.gameBans);
            else ImGui::TextColored(kGreen, T("none"));
            ImGui::TableNextColumn(); CenterTextInRow(rowH);
            if (p.isFriend) { ImGui::TextColored(kFriendColor, T("FRIEND")); ImGui::SameLine(); }
            if (p.trust) { ImGui::TextColored(TrustColor(p.trust), "%s", TrustLabel(p.trust)); ImGui::SameLine(); }
            if (!p.tags.empty()) { ImGui::TextColored(kYellow, "%s", p.tags.c_str()); ImGui::SameLine(); }
            if (!p.note.empty()) ImGui::TextDisabled("%s", p.note.c_str());
            else if (p.tags.empty() && !p.trust && !p.isFriend) ImGui::TextDisabled("-");
            else ImGui::NewLine();

            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

// ---------------------------------------------------------------- Games tab

static void DrawGameList(App& a) {
    ImGui::TextDisabled(T("%d games. A game is one campaign on one server; it ends when the campaign, the server "
                        "or the run changes."), (int)a.games.size());
    const float rowH = S(40);
    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                            ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("games", 6, flags)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, rowH * 2);
    ImGui::TableSetupColumn(T("Campaign"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(T("Server"), ImGuiTableColumnFlags_WidthStretch, 0.8f);
    ImGui::TableSetupColumn(T("When"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Length"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn(T("Players"), ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();

    ImGuiListClipper clipper;
    clipper.Begin((int)a.games.size(), rowH);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const GameRow& g = a.games[i];
            bool live = g.id == a.lobby.gameId && a.lobby.inGame;
            ImGui::PushID((void*)(intptr_t)g.id);
            ImGui::TableNextRow(0, rowH);
            ImGui::TableNextColumn();
            ImVec2 cursor = ImGui::GetCursorPos();
            if (ImGui::Selectable("##g", a.selectedGame == g.id,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
                SelectGame(a, a.selectedGame == g.id ? 0 : g.id);
            ImGui::SetCursorPos(cursor);
            DrawPicture(a, CampaignPictures(a, g.campaign, g.maps), ImVec2(rowH * 2, rowH));
            ImGui::TableNextColumn();
            DrawGameRowCampaign(a, g, S(7));
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            ImGui::TextDisabled("%s", ServerName(g).c_str());
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            if (live) ImGui::TextColored(kGreen, T("playing now"));
            else ImGui::TextUnformatted(FormatAgo(g.start).c_str());
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", FormatDate(g.start).c_str());
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            ImGui::TextUnformatted(FormatDuration(g.end - g.start).c_str());
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            ImGui::Text("%d", g.players);
            if (g.chats) {
                ImGui::SameLine();
                ImGui::TextDisabled(T("| %d msg"), g.chats);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

static void DrawGameDetail(App& a) {
    if (!a.gameFound) {
        ImGui::TextDisabled(T("Select a game to see who played and what was said."));
        return;
    }
    const GameRow& g = a.game;
    const float h = S(84);
    DrawPicture(a, CampaignPictures(a, g.campaign, g.maps), ImVec2(h * 2, h));
    ImGui::SameLine(0, S(12));
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.35f);
    ImGui::TextUnformatted(CampaignTitle(a, g.campaign).c_str());
    ImGui::PopFont();
    int played, total;
    bool finale;
    ChapterProgress(a, g.campaign, g.maps, played, total, finale);
    if (DrawChapterBoxes(a, g.campaign, g.maps, "", S(12))) {
        ImGui::SameLine();
        if (finale) ImGui::TextColored(kGreen, T("%d/%d chapters, reached the finale"), played, total);
        else ImGui::TextDisabled(T("%d/%d chapters"), played, total);
    } else {
        ImGui::TextDisabled("%s", g.maps.c_str());
    }
    ImGui::TextDisabled("%s  |  %s  |  %s", ServerName(g).c_str(), FormatDate(g.start).c_str(),
                        FormatDuration(g.end - g.start).c_str());
    ImGui::EndGroup();
    ImGui::Spacing();

    float avail = ImGui::GetContentRegionAvail().x;
    ImGui::BeginChild("gplayers", ImVec2(avail * 0.48f, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled(T("PLAYERS (%d)"), (int)a.gameMembers.size());
    const float rowH = S(28);
    if (ImGui::BeginTable("gp", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn(T("Player"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(T("Time"));
        ImGui::TableSetupColumn(T("Games"));
        for (const GameMember& m : a.gameMembers) {
            const PlayerInfo& p = m.info;
            ImGui::PushID((void*)(intptr_t)m.gp.steamId);
            ImGui::TableNextRow(0, rowH);
            ImGui::TableNextColumn();
            ImVec2 cursor = ImGui::GetCursorPos();
            if (ImGui::Selectable("##p", a.selected == m.gp.steamId && a.cfg.detailOpen,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap, ImVec2(0, rowH)))
                Select(a, m.gp.steamId);
            ImGui::SetCursorPos(cursor);
            DrawAvatar(a, m.gp.steamId, p.avatarUrl, rowH);
            ImGui::SameLine();
            CenterTextInRow(rowH);
            float textY = ImGui::GetCursorPosY();
            ImGui::TextColored(IsBanned(p) || p.trust == TrustAvoid ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                               "%s", m.gp.name.c_str());
            // SameLine would go back to the avatar's top; keep the badges on the name's line.
            auto badge = [&](const ImVec4& col, const char* text) {
                ImGui::SameLine();
                ImGui::SetCursorPosY(textY);
                ImGui::TextColored(col, "%s", text);
            };
            if (p.isFriend) badge(kFriendColor, T("FRIEND"));
            if (p.trust) badge(TrustColor(p.trust), TrustLabel(p.trust));
            if (IsBanned(p)) badge(kRed, T("BAN"));
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            ImGui::TextDisabled("%s", FormatDuration(m.gp.last - m.gp.first).c_str());
            ImGui::TableNextColumn();
            CenterTextInRow(rowH);
            ImGui::Text("%d", p.sessions);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("Games played together in total"));
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("gchat", ImVec2(0, 0), ImGuiChildFlags_Borders);
    ImGui::TextDisabled(T("CHAT (%d)"), (int)a.gameChat.size());
    if (a.gameChat.empty()) ImGui::TextDisabled(T("No messages in this game."));
    for (const ChatEntry& c : a.gameChat) {
        time_t tt = (time_t)c.time;
        tm lt{};
        localtime_s(&lt, &tt);
        char clock[16];
        strftime(clock, sizeof(clock), "%H:%M", &lt);
        ImGui::TextDisabled("%s", clock);
        ImGui::SameLine();
        bool self = c.steamId == a.selfId;
        ImGui::TextColored(self ? kAccent : kBlue, "%s%s:", c.team ? (std::string(T("(team)")) + " ").c_str() : "", self ? T("You") : c.name.c_str());
        ImGui::SameLine();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(c.message.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::EndChild();
}

static void DrawGames(App& a) {
    if (!a.selectedGame) {
        DrawGameList(a);
        return;
    }
    float listH = ImGui::GetContentRegionAvail().y * 0.42f;
    ImGui::BeginChild("gamelist", ImVec2(0, listH));
    DrawGameList(a);
    ImGui::EndChild();
    ImGui::BeginChild("gamedetail", ImVec2(0, 0));
    DrawGameDetail(a);
    ImGui::EndChild();
}

static void ExportBackup(App& a) {
    time_t now = time(nullptr);
    tm lt{};
    localtime_s(&lt, &now);
    char name[64];
    strftime(name, sizeof(name), "backup-%Y%m%d-%H%M.json", &lt);
    std::string path = a.dataDir + "\\" + name;
    int count = 0;
    if (a.db.ExportBackup(path, count)) {
        Toast(a, Fmt(T("Backed up %d players: %s"), (int)count, name));
        ShellExecuteW(nullptr, L"open", L"explorer.exe", Widen("/select,\"" + path + "\"").c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        Toast(a, T("Couldn't write the backup."));
    }
}

static void ImportBackup(App& a) {
    wchar_t file[MAX_PATH] = {};
    std::wstring dir = Widen(a.dataDir);
    OPENFILENAMEW ofn{sizeof(ofn)};
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Tracker backup (*.json)\0*.json\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = dir.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;
    int count = 0;
    std::string error;
    if (a.db.ImportBackup(Narrow(file), count, error)) {
        RefreshData(a, true);
        if (a.selected) LoadDetail(a, true);
        Toast(a, Fmt(T("Restored notes for %d players."), (int)count));
    } else {
        Toast(a, error);
    }
}

// ---------------------------------------------------------------- Lobbies (server tools)

static const char* kLobbyModes[] = {N_("All modes"), N_("Campaign"), N_("Realism"), N_("Versus"), N_("Survival"), N_("Scavenge"), N_("Other")};
static const char* kLobbyModeKeys[] = {"", "coop", "realism", "versus", "survival", "scavenge", "*"};
static const char* kLobbyDifficulties[] = {N_("Any difficulty"), N_("Easy"), N_("Normal"), N_("Advanced"), N_("Expert")};
static const char* kLobbyDifficultyKeys[] = {"", "easy", "normal", "hard", "impossible"};

static std::string GameBinDir(const App& a) {
    std::string dir = GameDataReady(a) ? a.gameData.GameDir() : (!a.cfg.gameDir.empty() ? a.cfg.gameDir : FindL4D2Dir());
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return dir.empty() ? "" : dir + "\\bin";
}

static void RefreshLobbies(App& a) {
    a.lobbyLastTry = NowSec();
    a.lobbyBrowser.Refresh(a.serverToolsDir + "\\l4d2-lobbies.exe", GameBinDir(a), a.cfg.lobbyDistance);
}

static const char* LobbyModeName(const std::string& mode) {
    for (int i = 1; i < 6; ++i)
        if (mode == kLobbyModeKeys[i]) return T(kLobbyModes[i]);
    return mode.rfind("mutation", 0) == 0 ? T("Mutation") : T("Other");
}

static const char* LobbyDifficultyName(const std::string& d) {
    for (int i = 1; i < 5; ++i)
        if (d == kLobbyDifficultyKeys[i]) return T(kLobbyDifficulties[i]);
    return d.empty() ? "-" : "?";
}

static std::string LobbyCampaignText(const App& a, const LobbyInfo& l) {
    std::string title;
    if (l.campaign.rfind("L4D2C", 0) == 0 || FindCampaign(a, l.campaign)) title = CampaignTitle(a, l.campaign);
    else if (!l.displayTitle.empty() && l.displayTitle[0] != '#') title = l.displayTitle;
    else title = l.campaign.empty() ? std::string(T("Unknown campaign")) : l.campaign;
    if (l.chapter > 0) {
        const Campaign* c = FindCampaign(a, l.campaign);
        title += "  -  " + Fmt(T("chapter %d"), l.chapter);
        if (c && !c->chapters.empty()) title += "/" + std::to_string(c->chapters.size());
    }
    return title;
}

static void JoinLobby(App& a, const LobbyInfo& l) {
    // The game's own way in: Steam hands the lobby to the running game (or starts it).
    OpenUrl("steam://joinlobby/550/" + std::to_string(l.id));
    Toast(a, T("Joining the lobby through Steam..."));
}

static void DrawLobbies(App& a) {
    bool busy = a.lobbyBrowser.Busy();
    if (!busy && NowSec() - a.lobbyLastTry > 90) RefreshLobbies(a);   // on opening, then every 1.5 min

    ImGui::BeginDisabled(busy);
    if (ImGui::Button(T("Refresh"))) RefreshLobbies(a);
    ImGui::EndDisabled();
    ImGui::SameLine();
    const char* ranges[] = {T("Nearby"), T("Far"), T("Worldwide")};
    int range = a.cfg.lobbyDistance - 1;
    ImGui::SetNextItemWidth(S(120));
    if (ImGui::Combo("##range", &range, ranges, 3)) {
        a.cfg.lobbyDistance = range + 1;
        SaveConfigSoon(a);
        if (!busy) RefreshLobbies(a);
    }
    ImGui::SameLine();
    if (busy) ImGui::TextColored(kYellow, T("Searching..."));
    else if (a.lobbiesAt) ImGui::TextDisabled(T("%d public lobbies, %s"), (int)a.lobbies.size(), FormatAgo(a.lobbiesAt).c_str());
    if (!a.lobbyError.empty()) ImGui::TextColored(kRed, "%s", a.lobbyError.c_str());

    if (ImGui::Checkbox(T("Official servers only"), &a.cfg.lobbyOfficialOnly)) SaveConfigSoon(a);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(T("Valve's own servers. Off: also community (dedicated) servers and games hosted on a player's PC."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(130));
    ComboT("##mode", &a.lobbyMode, kLobbyModes, IM_ARRAYSIZE(kLobbyModes));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(130));
    ComboT("##difficulty", &a.lobbyDifficulty, kLobbyDifficulties, IM_ARRAYSIZE(kLobbyDifficulties));
    ImGui::SameLine();
    ImGui::Checkbox(T("Hide full"), &a.lobbyHideFull);
    ImGui::SameLine();
    ImGui::Checkbox(T("Hide not started"), &a.lobbyHideMenu);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(180));
    ImGui::InputTextWithHint("##lobbysearch", T("campaign..."), a.lobbySearch, sizeof(a.lobbySearch));

    std::string search = ToLowerAscii(Trim(a.lobbySearch));
    std::vector<std::pair<const LobbyInfo*, std::string>> rows;   // lobby, campaign text
    for (const LobbyInfo& l : a.lobbies) {
        if (a.cfg.lobbyOfficialOnly && l.server != "official") continue;
        if (a.lobbyMode == 6) {
            bool known = false;
            for (int i = 1; i < 6; ++i) known |= l.mode == kLobbyModeKeys[i];
            if (known) continue;
        } else if (a.lobbyMode > 0 && l.mode != kLobbyModeKeys[a.lobbyMode]) continue;
        if (a.lobbyDifficulty > 0 && l.difficulty != kLobbyDifficultyKeys[a.lobbyDifficulty]) continue;
        if (a.lobbyHideFull && l.limit > 0 && l.members >= l.limit) continue;
        if (a.lobbyHideMenu && l.state == "lobby") continue;
        std::string text = LobbyCampaignText(a, l);
        if (!search.empty() && ToLowerAscii(text).find(search) == std::string::npos) continue;
        rows.push_back({&l, text});
    }
    // Games you can get into first, then the fuller ones
    std::stable_sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) {
        bool xo = x.first->members < x.first->limit, yo = y.first->members < y.first->limit;
        if (xo != yo) return xo;
        return x.first->members > y.first->members;
    });

    ImGui::Spacing();
    bool openConfirm = false;
    if (rows.empty()) {
        if (!busy && a.lobbiesAt) ImGui::TextDisabled(T("No public lobby matches. Try another range or fewer filters."));
    } else if (ImGui::BeginTable("lobbies", 6,
                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(T("Campaign"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(T("Mode"), ImGuiTableColumnFlags_WidthFixed, S(90));
        ImGui::TableSetupColumn(T("Difficulty"), ImGuiTableColumnFlags_WidthFixed, S(90));
        ImGui::TableSetupColumn(T("Players"), ImGuiTableColumnFlags_WidthFixed, S(70));
        ImGui::TableSetupColumn(T("Server"), ImGuiTableColumnFlags_WidthFixed, S(150));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, S(60));
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin((int)rows.size());
        while (clipper.Step())
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const LobbyInfo* l = rows[row].first;
            const std::string& text = rows[row].second;
            ImGui::PushID((const void*)l);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(text.c_str());
            if (l->state == "lobby") { ImGui::SameLine(); ImGui::TextDisabled(T("(not started)")); }
            else if (l->state == "finale") { ImGui::SameLine(); ImGui::TextColored(kYellow, T("finale")); }
            if (l->addon) {
                ImGui::SameLine();
                ImGui::TextColored(kYellow, T("addon"));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("A custom campaign: you need the same addon to join."));
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(LobbyModeName(l->mode));
            ImGui::TableNextColumn();
            ImGui::TextColored(l->difficulty == "impossible" ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                               LobbyDifficultyName(l->difficulty));
            ImGui::TableNextColumn();
            bool full = l->limit > 0 && l->members >= l->limit;
            ImGui::TextColored(full ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%d/%d", l->members, l->limit);
            ImGui::TableNextColumn();
            if (l->server == "official") ImGui::TextColored(kGreen, T("Official"));
            else if (l->server == "dedicated") ImGui::TextColored(kYellow, T("Community"));
            else if (l->server == "listen") ImGui::TextDisabled(T("Player's PC"));
            else ImGui::TextDisabled("%s", l->server.empty() ? "-" : l->server.c_str());
            if (l->gateway) {
                ImGui::SameLine();
                ImGui::TextColored(kRed, T("REDIRECT"));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(T("Not a players' lobby: it sends everyone to one community server%s%s."),
                                      l->gatewayAddress.empty() ? "" : " - ", l->gatewayAddress.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(full);
            if (ImGui::SmallButton(T("Join"))) {
                if (l->gateway || l->server != "official") {
                    a.gatewayConfirm = *l;
                    openConfirm = true;
                } else {
                    JoinLobby(a, *l);
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Not a Valve server: one more step before joining.
    if (openConfirm) ImGui::OpenPopup(T("Join this lobby?"));
    if (ImGui::BeginPopupModal(T("Join this lobby?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const LobbyInfo& g = a.gatewayConfirm;
        if (g.gateway)
            ImGui::Text(T("This lobby sends you to a community server%s%s,\nnot to a Valve server."),
                        g.gatewayAddress.empty() ? "" : ": ", g.gatewayAddress.c_str());
        else if (g.server == "listen")
            ImGui::TextUnformatted(T("This game runs on a player's own PC, not on a Valve server."));
        else
            ImGui::TextUnformatted(T("This game runs on a community server, not on a Valve server.\n"
                                   "It may have mods or plugins."));
        if (ImGui::Button(T("Join anyway"))) {
            JoinLobby(a, g);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

static void DrawBlockedServers(App& a) {
    ImGui::SeparatorText(T("Blocked servers"));
    if (ImGui::Checkbox(T("Leave blocked servers right away"), &a.cfg.autoLeaveBlocked)) SaveConfigSoon(a);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped(T("Use \"Block server\" at the top while you're on (or joining) one. A Windows Firewall rule then "
                       "stops the game from reaching that machine, so Quick Match picks another server."));
    ImGui::PopStyleColor();
    if (a.firewallBusy > 0) ImGui::TextColored(kYellow, T("Waiting for Windows to allow the firewall change..."));
    if (a.blocked.empty()) {
        ImGui::TextDisabled(T("No blocked servers."));
    } else if (ImGui::BeginTable("blocked", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn(T("Server"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(T("IP"), ImGuiTableColumnFlags_WidthFixed, S(130));
        ImGui::TableSetupColumn(T("Added"), ImGuiTableColumnFlags_WidthFixed, S(130));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, S(190));
        ImGui::TableHeadersRow();
        for (const BlockedServer& b : a.blocked) {
            ImGui::PushID((int)b.id);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(b.name.empty() ? "-" : b.name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(b.ip.empty() ? "-" : b.ip.c_str());
            if (b.firewall) {
                ImGui::SameLine();
                ImGui::TextColored(kGreen, T("FW"));
                if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("Blocked in Windows Firewall"));
            }
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", FormatDate(b.added).c_str());
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(a.firewallBusy > 0);
            if (ImGui::SmallButton(T("Unblock"))) UnblockServer(a, b);
            if (!b.firewall && !b.ip.empty() && !IsPrivateIp(b.ip)) {
                ImGui::SameLine();
                if (ImGui::SmallButton(T("Add firewall rule"))) FirewallAsync(a, b.ip, true, 0);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}

// ---------------------------------------------------------------- Settings

enum SettingsPage { PageGame, PageSteam, PageAppearance, PageHud, PageHotkeys, PageFeatures, PageData, PageAbout, PageCount };
static const char* kSettingsPages[PageCount] = {N_("Game & console"), N_("Steam"), N_("Appearance"), N_("Mini HUD"),
                                                N_("Hotkeys"), N_("Features"), N_("Data"), N_("About")};

// Applies the fields edited in text boxes (API key, console connection).
static void SaveAndApply(App& a) {
    Config old = a.cfg;
    a.cfg.apiKey = Trim(a.keyBuf);
    a.cfg.netconPort = std::clamp(a.portEdit, 1, 65535);
    a.cfg.netconPassword = a.pwBuf;
    a.cfg.pollSeconds = std::clamp(a.pollEdit, 2, 60);
    SaveConfig(a.cfgPath, a.cfg);
    LoadEditBuffers(a);
    a.fetcher.SetKey(a.cfg.apiKey);
    if (a.netconStarted && (old.netconPort != a.cfg.netconPort || old.netconPassword != a.cfg.netconPassword ||
                            old.pollSeconds != a.cfg.pollSeconds))
        StartNetcon(a);
    Toast(a, T("Settings saved."));
}

static void PageTitle(const char* title, const char* hint = nullptr) {
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.3f);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (hint) ImGui::TextDisabled("%s", hint);
    ImGui::Spacing();
}

static void UseTheme(App& a, int index) {
    SetTheme(index);
    a.cfg.theme = CurrentTheme().name;
    ApplyThemeColors(ImGui::GetStyle());
    UseThemeFont(g_fonts);
    SaveConfigSoon(a);
}

static void DrawSettingsGame(App& a) {
    PageTitle(T("Game & console"), T("The tracker reads the game's own console; it never touches the game's memory."));
    ImGui::SeparatorText(T("Setup"));
    std::string launch = "-netconport " + std::to_string(a.cfg.netconPort);
    if (!a.cfg.netconPassword.empty()) launch += " -netconpassword " + a.cfg.netconPassword;
    ImGui::TextWrapped(T("Add this in Steam > Left 4 Dead 2 > Properties > Launch options:"));
    ImGui::TextColored(kYellow, "%s", launch.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(T("Copy"))) {
        ImGui::SetClipboardText(launch.c_str());
        Toast(a, T("Launch option copied."));
    }
    ImGui::TextDisabled(T("If Windows Firewall asks about the game, choose Cancel: the tracker connects from this PC,\n"
                        "so the console stays closed to your network."));

    ImGui::SeparatorText(T("Console connection"));
    ImGui::SetNextItemWidth(S(140));
    ImGui::InputInt(T("Port"), &a.portEdit);
    ImGui::SetNextItemWidth(S(200));
    ImGui::InputText(T("Password (optional)"), a.pwBuf, sizeof(a.pwBuf), ImGuiInputTextFlags_Password);
    ImGui::SetNextItemWidth(S(140));
    ImGui::InputInt(T("Poll interval (s)"), &a.pollEdit);
    if (ImGui::Button(T("Save##console"), ImVec2(S(120), 0))) SaveAndApply(a);

    ImGui::SeparatorText(T("Game files (map names and pictures)"));
    if (!a.gameDataReady) {
        ImGui::TextDisabled(T("Reading the game files..."));
    } else if (a.gameData.Loaded()) {
        ImGui::TextColored(kGreen, T("%d campaigns found"), (int)a.gameData.CampaignCount());
        ImGui::SameLine();
        ImGui::TextDisabled(T("in %s"), a.gameData.GameDir().c_str());
    } else {
        ImGui::TextColored(kYellow, T("Left 4 Dead 2 not found. Campaigns are still grouped, but without names and pictures."));
    }
    ImGui::SetNextItemWidth(S(420));
    ImGui::InputTextWithHint(T("Game folder"), T("empty = find it through Steam"), a.gameDirBuf, sizeof(a.gameDirBuf));
    ImGui::SameLine();
    if (ImGui::Button(T("Save##gamedir"))) {
        a.cfg.gameDir = Trim(a.gameDirBuf);
        SaveConfig(a.cfgPath, a.cfg);
        Toast(a, T("Saved. Restart the tracker to read the new folder."));
    }
    ImGui::TextDisabled(T("Read only: campaign names, chapters and menu pictures come from the game's own files."));
}

static void DrawSettingsSteam(App& a) {
    PageTitle(T("Steam"), T("Profiles (avatar, account age, hours, bans) and your friends list come from the Steam Web API."));
    ImGui::SetNextItemWidth(S(360));
    ImGui::InputText(T("API key"), a.keyBuf, sizeof(a.keyBuf), a.showKey ? 0 : ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::Checkbox(T("Show"), &a.showKey);
    if (ImGui::Button(T("Save##key"), ImVec2(S(120), 0))) SaveAndApply(a);
    ImGui::SameLine();
    ImGui::TextDisabled(T("Get a key at"));
    ImGui::SameLine();
    if (ImGui::SmallButton(T("steamcommunity.com/dev/apikey"))) OpenUrl("https://steamcommunity.com/dev/apikey");
    ImGui::TextDisabled(T("The key stays in config.ini next to the exe and is only sent to Steam."));

    ImGui::SeparatorText(T("Friends"));
    ImGui::TextDisabled("%s", a.selfId == 0             ? T("Steam isn't running")
                              : a.cfg.apiKey.empty()      ? T("Needs the API key")
                              : a.friendsStatus.empty()   ? T("Loading...")
                                                          : a.friendsStatus.c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton(T("Reload friends"))) {
        a.fetcher.RefreshFriendsSoon();
        Toast(a, T("Reloading the friends list..."));
    }
}

static void DrawSettingsAppearance(App& a) {
    PageTitle(T("Appearance"));
    ImGui::SeparatorText(T("Language"));
    const std::vector<LocaleInfo>& locales = Locales();
    std::string current = CurrentLocale();
    std::string preview;
    for (const LocaleInfo& l : locales)
        if (l.code == current) preview = l.name;
    ImGui::SetNextItemWidth(S(220));
    if (ImGui::BeginCombo("##language", preview.c_str())) {
        for (const LocaleInfo& l : locales) {
            std::string label = l.name + (l.code == "en" ? "" : "  (" + l.code + ")");
            if (ImGui::Selectable(label.c_str(), l.code == current) && l.code != current) {
                SetLocale(l.code);
                a.cfg.language = l.code;
                SaveConfigSoon(a);
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Reload languages"))) {
        a.localeProblems = LoadLocales(a.dataDir + "\\locales");
        SetLocale(a.cfg.language);
        Toast(a, Fmt(T("%d languages loaded."), (int)Locales().size()));
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Open locales folder"))) {
        CreateDirectoryW(Widen(a.dataDir + "\\locales").c_str(), nullptr);
        OpenUrl(a.dataDir + "\\locales");
    }
    ImGui::TextDisabled(T("Translate it to your language: copy locales\\template.pot to <code>.po (de.po, es.po...),\n"
                          "fill in the msgstr lines, then Reload. Poedit or any text editor works."));
    if (!a.localeProblems.empty()) ImGui::TextColored(kRed, "%s", a.localeProblems.c_str());

    ImGui::SeparatorText(T("Theme"));
    for (int i = 0; i < ThemeCount(); ++i) {
        const Theme& t = GetTheme(i);
        ImGui::PushID(i);
        // A small swatch of the theme's colours
        ImVec2 p = ImGui::GetCursorScreenPos();
        float sw = S(14), lh = ImGui::GetFrameHeight();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec4* swatch[] = {&t.bg, &t.panel, &t.button, &t.accent};
        for (int k = 0; k < 4; ++k)
            dl->AddRectFilled(ImVec2(p.x + k * sw, p.y + S(3)), ImVec2(p.x + (k + 1) * sw, p.y + lh - S(3)), ThemeU32(*swatch[k]));
        dl->AddRect(ImVec2(p.x, p.y + S(3)), ImVec2(p.x + 4 * sw, p.y + lh - S(3)), ThemeU32(CurrentTheme().border));
        ImGui::Dummy(ImVec2(4 * sw + S(8), lh));
        ImGui::SameLine();
        if (ImGui::RadioButton(t.name.c_str(), CurrentThemeIndex() == i) && CurrentThemeIndex() != i) UseTheme(a, i);
        ImGui::SameLine();
        ImGui::TextDisabled("%s%s", ThemeDescription(t).c_str(), i == 0 ? T("  (built in)") : "");
        ImGui::PopID();
    }
    if (ImGui::Button(T("Reload themes"))) {
        a.themeProblems = LoadThemes(a.dataDir + "\\themes");
        UseTheme(a, FindTheme(a.cfg.theme));
        Toast(a, Fmt(T("%d themes loaded."), ThemeCount()));
    }
    ImGui::SameLine();
    if (ImGui::Button(T("Open themes folder"))) {
        CreateDirectoryW(Widen(a.dataDir + "\\themes").c_str(), nullptr);
        OpenUrl(a.dataDir + "\\themes");
    }
    ImGui::TextDisabled(T("Add your own: copy themes\\_template.ini to a new .ini, change its name and colours, then Reload."));
    if (!a.themeProblems.empty()) ImGui::TextColored(kRed, "%s", a.themeProblems.c_str());

    ImGui::SeparatorText(T("Window"));
    if (ImGui::Checkbox(T("Always on top (stays above the borderless game)"), &a.cfg.alwaysOnTop)) {
        a.topmostEdit = a.cfg.alwaysOnTop;
        ApplyWindowOptions(a);
        SaveConfigSoon(a);
    }
}

static void DrawSettingsHud(App& a) {
    PageTitle(T("Mini HUD"), T("A see-through panel in a corner of the game; clicks go through it. "
                          "It is shown here as a preview while this page is open."));
    bool hudChanged = false;
    hudChanged |= ImGui::Checkbox(T("Show the mini HUD over the game"), &a.cfg.hudEnabled);
    const char* modes[] = {T("Always visible"), T("Pop up on events")};
    ImGui::SetNextItemWidth(S(200));
    hudChanged |= ImGui::Combo(T("Mode"), &a.cfg.hudMode, modes, 2);
    if (a.cfg.hudMode == 1) {
        ImGui::SameLine();
        ImGui::TextDisabled(T("appears when something happens, stays for the event duration, then hides"));
    }
    const char* corners[] = {T("Top left"), T("Top right"), T("Bottom left"), T("Bottom right")};
    ImGui::SetNextItemWidth(S(200));
    hudChanged |= ImGui::Combo(T("Corner"), &a.cfg.hudCorner, corners, 4);
    ImGui::SetNextItemWidth(S(200));
    hudChanged |= ImGui::SliderFloat(T("Background opacity"), &a.cfg.hudOpacity, 0.0f, 1.0f, "%.2f");
    ImGui::SetNextItemWidth(S(200));
    hudChanged |= ImGui::SliderInt(T("Event duration (s)"), &a.cfg.hudEventSeconds, 5, 120);
    ImGui::SetNextItemWidth(S(200));
    hudChanged |= ImGui::SliderInt(T("Max events"), &a.cfg.hudMaxEvents, 3, 20);
    hudChanged |= ImGui::Checkbox(T("Show the player list"), &a.cfg.hudShowPlayers);
    ImGui::SameLine();
    hudChanged |= ImGui::Checkbox(T("Show chat"), &a.cfg.hudShowChat);
    if (hudChanged) SaveConfigSoon(a);
}

static void DrawSettingsHotkeys(App& a) {
    PageTitle(T("Hotkeys"), T("Click a key, then press the new one. Ctrl, Shift and Alt combinations work."));
    auto hotkeyRow = [&](int which, const char* label, bool& enabled, unsigned key, unsigned mods) {
        ImGui::PushID(which);
        if (ImGui::Checkbox("##on", &enabled)) {
            ApplyWindowOptions(a);
            SaveConfigSoon(a);
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::SameLine(S(230));
        bool capturing = a.capturingKey == which;
        std::string text = capturing ? std::string(T("Press a key...  (Esc cancels)")) : KeyName(key, mods);
        if (capturing) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (ImGui::Button((text + "###key").c_str(), ImVec2(S(240), 0)) && !capturing) StartKeyCapture(a, which);
        if (capturing) ImGui::PopStyleColor();
        if (a.hotkeyFailed[which] && enabled) {
            ImGui::SameLine();
            ImGui::TextColored(kRed, T("taken by another program, pick another key"));
        }
        ImGui::PopID();
    };
    hotkeyRow(0, T("Show / hide this window"), a.cfg.mainHotkey, a.cfg.mainKey, a.cfg.mainKeyMods);
    hotkeyRow(1, T("Show / hide the mini HUD"), a.cfg.hudHotkey, a.cfg.hudKey, a.cfg.hudKeyMods);
}

static void DrawSettingsFeatures(App& a) {
    PageTitle(T("Features"), T("Optional parts, each a folder in the features folder. Off, the tracker only tracks "
                               "the players you meet."));
    if (a.features.empty()) ImGui::TextDisabled(T("No features installed."));
    for (const FeatureInfo& f : a.features) {
        ImGui::PushID(f.id.c_str());
        std::string name = f.Name();
        if (f.id == "server-tools") {
            if (ImGui::Checkbox(name.c_str(), &a.cfg.serverTools)) SaveConfigSoon(a);
        } else {
            bool off = false;
            ImGui::BeginDisabled();
            ImGui::Checkbox(name.c_str(), &off);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextColored(kYellow, T("needs a newer tracker"));
        }
        ImGui::Indent();
        std::string desc = f.Description();
        if (!desc.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", desc.c_str());
            ImGui::PopStyleColor();
        }
        if (f.id == "server-tools")
            ImGui::TextDisabled(T("The lobby search goes through the game's own steam_api.dll; while it runs (a few seconds)\n"
                                  "Steam sees it as Left 4 Dead 2."));
        ImGui::TextDisabled("features\\%s", f.dir.substr(f.dir.find_last_of('\\') + 1).c_str());
        ImGui::Unindent();
        ImGui::PopID();
        ImGui::Spacing();
    }
    if (!a.featureProblems.empty()) ImGui::TextColored(kRed, "%s", a.featureProblems.c_str());
    if (ImGui::Button(T("Open features folder"))) {
        CreateDirectoryW(Widen(a.dataDir + "\\features").c_str(), nullptr);
        OpenUrl(a.dataDir + "\\features");
    }
    ImGui::SameLine();
    ImGui::TextDisabled(T("Features are read when the tracker starts."));
    if (ServerTools(a)) DrawBlockedServers(a);
}

static void DrawSettingsData(App& a) {
    PageTitle(T("Data"), T("Everything stays next to the exe: tracker.db, avatars and config.ini."));
    ImGui::TextDisabled(T("Database: %s"), a.dbPath.c_str());
    if (ImGui::Button(T("Open folder"))) OpenUrl(a.dataDir);
    ImGui::SameLine();
    if (ImGui::Button(T("Export CSV"))) ExportCsv(a);
    ImGui::SameLine();
    if (ImGui::Button(T("Back up notes (JSON)"))) ExportBackup(a);
    ImGui::SameLine();
    if (ImGui::Button(T("Restore backup..."))) ImportBackup(a);
    ImGui::TextDisabled(T("The backup holds your notes, tags and verdicts. Restoring merges them into this database."));
}

static void DrawSettingsAbout(App&) {
    PageTitle(T("L4D2 Player Tracker"));
    ImGui::TextUnformatted(T("Remembers the players you meet in Left 4 Dead 2."));
    ImGui::TextDisabled(T("Open source under the MIT license. Not affiliated with or endorsed by Valve."));
    ImGui::Spacing();
    if (ImGui::Button(T("Source code, issues and releases on GitHub"))) OpenUrl(kRepoUrl);
    ImGui::TextDisabled("%s", kRepoUrl);
    ImGui::Spacing();
    ImGui::TextDisabled(T("Uses Dear ImGui and nlohmann/json (MIT), SQLite (public domain, Windows' own copy)."));
}

static void DrawSettings(App& a) {
    ImGui::BeginChild("pages", ImVec2(S(170), 0), ImGuiChildFlags_Borders);
    for (int i = 0; i < PageCount; ++i) {
        if (i == PageCount - 1) ImGui::Separator();
        if (ImGui::Selectable(T(kSettingsPages[i]), a.settingsPage == i)) a.settingsPage = i;
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("page", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    switch (a.settingsPage) {
        case PageGame: DrawSettingsGame(a); break;
        case PageSteam: DrawSettingsSteam(a); break;
        case PageAppearance: DrawSettingsAppearance(a); break;
        case PageHud: DrawSettingsHud(a); break;
        case PageHotkeys: DrawSettingsHotkeys(a); break;
        case PageFeatures: DrawSettingsFeatures(a); break;
        case PageData: DrawSettingsData(a); break;
        default: DrawSettingsAbout(a); break;
    }
    ImGui::EndChild();
}

static void DrawUi(App& a) {
    RefreshData(a);
#ifdef UI_TEST
    // Test builds only: pick a tab / game / player from the environment for screenshots.
    static bool testInit = false;
    if (!testInit) {
        testInit = true;
        char buf[64];
        if (GetEnvironmentVariableA("TRACKER_TEST_TAB", buf, sizeof(buf))) a.switchTab = atoi(buf);
        if (GetEnvironmentVariableA("TRACKER_TEST_PAGE", buf, sizeof(buf))) a.settingsPage = atoi(buf);
        if (GetEnvironmentVariableA("TRACKER_TEST_GAME", buf, sizeof(buf))) SelectGame(a, _atoi64(buf));
        if (GetEnvironmentVariableA("TRACKER_TEST_PLAYER", buf, sizeof(buf))) Select(a, _strtoui64(buf, nullptr, 10));
        if (GetEnvironmentVariableA("TRACKER_TEST_THEME", buf, sizeof(buf))) {
            a.cfg.theme = buf;
            SetTheme(FindTheme(a.cfg.theme));
            ApplyThemeColors(ImGui::GetStyle());
            UseThemeFont(g_fonts);
        }
    }
#endif

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                      ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                      ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);

    DrawTitleBar();

    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    ImGui::BeginChild("body", ImVec2(0, 0), ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleColor();

    DrawStatusBar(a);
    ImGui::Separator();

    if (ImGui::BeginTabBar("tabs")) {
        // Leading button: show / hide the player panel on the left
        if (ImGui::TabItemButton(a.cfg.detailOpen ? T("<< Player###detail") : T(">> Player###detail"), ImGuiTabItemFlags_Leading)) {
            a.cfg.detailOpen = !a.cfg.detailOpen;
            SaveConfigSoon(a);
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(T("Show / hide the player panel"));
        char lobbyLabel[64];
        snprintf(lobbyLabel, sizeof(lobbyLabel), "%s###lobby", Fmt(T("Current game (%d)"), (int)a.lobbyRows.size()).c_str());
        bool lobbyTab = ImGui::BeginTabItem(lobbyLabel);
        if (lobbyTab) ImGui::EndTabItem();
        auto tabFlags = [&](int tab) { return a.switchTab == tab ? ImGuiTabItemFlags_SetSelected : 0; };
        bool gamesTab = ImGui::BeginTabItem(T("Games###games"), nullptr, tabFlags(1));
        if (gamesTab) ImGui::EndTabItem();
        bool historyTab = ImGui::BeginTabItem(T("Players###players"), nullptr, tabFlags(2));
        if (historyTab) ImGui::EndTabItem();
        bool chatTab = ImGui::BeginTabItem(T("Chat log###chatlog"), nullptr, tabFlags(3));
        if (chatTab) ImGui::EndTabItem();
        bool lobbiesTab = ServerTools(a) && ImGui::BeginTabItem(T("Lobbies###lobbies"), nullptr, tabFlags(5));
        if (lobbiesTab) ImGui::EndTabItem();
        bool settingsTab = ImGui::BeginTabItem(T("Settings###settings"), nullptr, tabFlags(4));
        if (settingsTab) ImGui::EndTabItem();
        ImGui::EndTabBar();
        a.switchTab = 0;
        a.settingsTabOpen = settingsTab && a.settingsPage == PageHud;   // HUD preview

        if (settingsTab) {
            ImGui::BeginChild("settings");
            DrawSettings(a);
            ImGui::EndChild();
        } else if (lobbiesTab) {
            ImGui::BeginChild("lobbies");
            DrawLobbies(a);
            ImGui::EndChild();
        } else {
            if (a.cfg.detailOpen) {
                // Drag its right edge to resize.
                ImGui::BeginChild("detail", ImVec2(S(400), 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
                DrawDetail(a);
                ImGui::EndChild();
                ImGui::SameLine();
            }
            ImGui::BeginChild("list", ImVec2(0, 0));
            if (lobbyTab) {
                DrawCurrentGameHeader(a);
                float activityH = ImGui::GetContentRegionAvail().y * 0.38f;
                ImGui::BeginChild("lobbytable", ImVec2(0, -activityH));
                DrawLobby(a);
                ImGui::EndChild();
                ImGui::SeparatorText(T("Activity"));
                ImGui::BeginChild("activity");
                DrawActivity(a);
                ImGui::EndChild();
            } else if (gamesTab) {
                DrawGames(a);
            } else if (chatTab) {
                DrawChat(a);
            } else {
                DrawHistory(a);
            }
            ImGui::EndChild();
        }
    }
    ImGui::EndChild();

    // Thin outline so the borderless window stands out over the game
    ImGui::GetForegroundDrawList()->AddRect(vp->WorkPos, ImVec2(vp->WorkPos.x + vp->WorkSize.x, vp->WorkPos.y + vp->WorkSize.y),
                                            ThemeU32(CurrentTheme().border));

    if (!a.toast.empty() && NowSec() < a.toastUntil) {
        ImVec2 size = ImGui::CalcTextSize(a.toast.c_str());
        ImVec2 pos(vp->WorkPos.x + vp->WorkSize.x - size.x - S(30), vp->WorkPos.y + vp->WorkSize.y - size.y - S(30));
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(pos.x - S(12), pos.y - S(8)), ImVec2(pos.x + size.x + S(12), pos.y + size.y + S(8)),
                          ThemeU32(CurrentTheme().panel, 0.96f));
        dl->AddText(pos, ThemeU32(CurrentTheme().text), a.toast.c_str());
    }
    ImGui::End();
}

// ---------------------------------------------------------------- Window

static void ShowMainWindow() {
    ShowWindow(g_hwnd, IsIconic(g_hwnd) ? SW_RESTORE : SW_SHOW);
    if (g_app) ApplyWindowOptions(*g_app);
    SetForegroundWindow(g_hwnd);
}

static void ToggleWindow() {
    bool visible = IsWindowVisible(g_hwnd) && !IsIconic(g_hwnd);
    if (visible && GetForegroundWindow() == g_hwnd) {
        ShowWindow(g_hwnd, SW_HIDE);
        if (HWND game = FindWindowW(nullptr, L"Left 4 Dead 2 - Direct3D 9")) SetForegroundWindow(game);
    } else {
        ShowMainWindow();
    }
}

// ---------------------------------------------------------------- Tray icon (always there, even while hidden)

static const UINT WM_TRAY = WM_APP + 1;
static UINT g_taskbarCreated = 0;
enum { kTrayShow = 1, kTrayHud, kTrayExit };

static void AddTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wcscpy_s(nid.szTip, L"L4D2 Player Tracker");
    Shell_NotifyIconW(NIM_ADD, &nid);
}

static void RemoveTrayIcon() {
    NOTIFYICONDATAW nid{sizeof(nid)};
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

static void ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kTrayShow, L"Show window");
    if (g_app)
        AppendMenuW(menu, MF_STRING | (g_app->cfg.hudEnabled ? MF_CHECKED : 0), kTrayHud, L"Mini HUD");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayExit, L"Exit");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);   // so the menu closes when clicking elsewhere
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd == kTrayShow) ShowMainWindow();
    else if (cmd == kTrayHud && g_app) {
        g_app->cfg.hudEnabled = !g_app->cfg.hudEnabled;
        SaveConfigSoon(*g_app);
    } else if (cmd == kTrayExit) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

static LRESULT HitTest(HWND hwnd, LPARAM lParam) {
    POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    ScreenToClient(hwnd, &pt);
    RECT rc;
    GetClientRect(hwnd, &rc);
    if (!IsZoomed(hwnd)) {
        const int b = (int)S(6);
        bool left = pt.x < b, right = pt.x >= rc.right - b, top = pt.y < b, bottom = pt.y >= rc.bottom - b;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
    }
    if (pt.y < g_titleBarHeight && pt.x < g_titleButtonsX) return HTCAPTION;
    return HTCLIENT;
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCCALCSIZE:
            // Remove the standard frame: the whole window is client area.
            if (wParam == TRUE) {
                if (IsZoomed(hwnd)) {   // a maximized window hangs over the screen edge by its frame size
                    UINT dpi = GetDpiForWindow(hwnd);
                    int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    RECT& r = ((NCCALCSIZE_PARAMS*)lParam)->rgrc[0];
                    r.left += fx;
                    r.right -= fx;
                    r.top += fy;
                    r.bottom -= fy;
                }
                return 0;
            }
            break;
        case WM_NCHITTEST:
            return HitTest(hwnd, lParam);
    }

    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) return true;

    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) return 0;
            g_resizeW = LOWORD(lParam);
            g_resizeH = HIWORD(lParam);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = (MINMAXINFO*)lParam;
            mm->ptMinTrackSize.x = (LONG)S(900);
            mm->ptMinTrackSize.y = (LONG)S(500);
            return 0;
        }
        case WM_HOTKEY:
            if (wParam == kHotkeyId) ToggleWindow();
            if (wParam == kHudHotkeyId && g_app) {
                g_app->cfg.hudEnabled = !g_app->cfg.hudEnabled;
                SaveConfigSoon(*g_app);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
            break;
        case WM_TRAY:
            if (LOWORD(lParam) == WM_LBUTTONUP || LOWORD(lParam) == WM_LBUTTONDBLCLK) ShowMainWindow();
            else if (LOWORD(lParam) == WM_RBUTTONUP) ShowTrayMenu();
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    if (msg == g_taskbarCreated && g_taskbarCreated) {   // Explorer restarted: put the icon back
        AddTrayIcon();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

#ifdef UI_TEST
#include <wincodec.h>
// Test builds only: writes the current back buffer to a PNG.
static void SaveBackBuffer(const char* path) {
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    D3D11_TEXTURE2D_DESC d;
    back->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    d.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    g_device->CreateTexture2D(&d, nullptr, &staging);
    g_context->CopyResource(staging, back);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &m))) {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IWICImagingFactory* wic = nullptr;
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* enc = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        if (wic && SUCCEEDED(wic->CreateStream(&stream)) &&
            SUCCEEDED(stream->InitializeFromFilename(Widen(path).c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
            SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr))) {
            frame->SetSize(d.Width, d.Height);
            // The PNG encoder takes BGRA; the back buffer is RGBA.
            std::vector<BYTE> px((size_t)m.RowPitch * d.Height);
            memcpy(px.data(), m.pData, px.size());
            for (UINT y = 0; y < d.Height; ++y)
                for (UINT x = 0; x < d.Width; ++x) {
                    BYTE* p = &px[(size_t)y * m.RowPitch + x * 4];
                    std::swap(p[0], p[2]);
                    p[3] = 255;
                }
            WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
            frame->SetPixelFormat(&fmt);
            frame->WritePixels(d.Height, m.RowPitch, (UINT)px.size(), px.data());
            frame->Commit();
            enc->Commit();
        }
        if (frame) frame->Release();
        if (enc) enc->Release();
        if (stream) stream->Release();
        if (wic) wic->Release();
        g_context->Unmap(staging, 0);
    }
    staging->Release();
    back->Release();
}
#endif

static void SetupStyle(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 0;
    s.ChildRounding = 0;   // square look everywhere
    s.FrameRounding = 0;
    s.GrabRounding = 0;
    s.TabRounding = 0;
    s.PopupRounding = 0;
    s.ScrollbarRounding = 0;
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 6);
    s.CellPadding = ImVec2(6, 3);
    s.WindowPadding = ImVec2(12, 10);
    ApplyThemeColors(s);
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
}

int main() {
    // One tracker per data folder (two would write the same database).
    std::wstring mutexName = L"L4D2PlayerTracker_" + std::to_wstring(std::hash<std::string>{}(ToLowerAscii(ExeDir())));
    HANDLE mutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"L4D2PlayerTracker", nullptr)) {
            ShowWindow(other, SW_SHOW);
            SetForegroundWindow(other);
        }
        return 0;
    }

    auto app = std::make_unique<App>();
    App& a = *app;
    g_app = &a;
    a.dataDir = ExeDir();
    a.cfgPath = a.dataDir + "\\config.ini";
    a.dbPath = a.dataDir + "\\tracker.db";
    if (!LoadConfig(a.cfgPath, a.cfg)) SaveConfig(a.cfgPath, a.cfg);
    LoadEditBuffers(a);

    if (!a.db.Open(a.dbPath)) {
        MessageBoxW(nullptr, L"Couldn't open the database (tracker.db).", L"L4D2 Player Tracker", MB_ICONERROR);
        return 1;
    }

    ImGui_ImplWin32_EnableDpiAwareness();
    g_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, GetModuleHandleW(nullptr), nullptr,
                      LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"L4D2PlayerTracker", nullptr};
    wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExW(&wc);
    // Caption/thick-frame styles keep snapping, minimize animation and the shadow;
    // WM_NCCALCSIZE removes the visible frame.
    DWORD style = WS_POPUP | WS_THICKFRAME | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
    int w = (int)S(1180), h = (int)S(720);
    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"L4D2 Player Tracker", style,
                             work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
                             w, h, nullptr, nullptr, wc.hInstance, nullptr);
    MARGINS shadow = {0, 0, 0, 1};
    DwmExtendFrameIntoClientArea(g_hwnd, &shadow);
    DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;   // Windows 11 rounds windows by default
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    SetWindowPos(g_hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);

    if (!CreateDeviceD3D(g_hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    a.themeProblems = LoadThemes(a.dataDir + "\\themes");
    a.localeProblems = LoadLocales(a.dataDir + "\\locales");
    SetLocale(a.cfg.language);
    a.featureProblems = LoadFeatures(a.dataDir + "\\features", a.features);
    if (const FeatureInfo* f = FindFeature(a.features, "server-tools")) a.serverToolsDir = f->dir;
    SetTheme(FindTheme(a.cfg.theme));   // unknown name: the built-in Source theme
    SetupStyle(g_scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);
    g_fonts = LoadUiFonts(17.0f);
    UseThemeFont(g_fonts);
    ImGuiContext* mainContext = ImGui::GetCurrentContext();

    a.selfId = GetSelfSteamId();
    a.fetcher.Start(&a.db, a.cfg.apiKey, a.selfId);
    a.avatars.Start(a.dataDir + "\\avatars");
    a.tracker = std::make_unique<Tracker>(a.db, a.fetcher, &a.gameData, a.selfId);
    a.hud.Create(g_device, g_context, g_scale);
    // Campaign names come from the game files; the console connection starts once they are read
    // (well under a second), so the first game is already grouped by campaign.
    a.gameDataThread = std::thread([&a, dir = a.cfg.gameDir] {
        a.gameData.Load(dir);
        a.gameDataReady = true;
    });
    ApplyWindowOptions(a);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    AddTrayIcon();

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;

        if (!a.netconStarted && a.gameDataReady) StartNetcon(a);
        RefreshData(a);
        PollKeyCapture(a);
        if (a.saveConfigAt > 0 && NowSec() >= a.saveConfigAt) {
            SaveConfig(a.cfgPath, a.cfg);
            a.saveConfigAt = 0;
        }

        // Main window: skipped while hidden (Insert), minimized or fully covered.
#ifdef UI_TEST
        static char shotPath[MAX_PATH] = {};
        static const bool shotMode = GetEnvironmentVariableA("TRACKER_TEST_SHOT", shotPath, MAX_PATH) > 0;
        static const double shotAt = NowSec() + 3.0;
        bool mainVisible = shotMode || (IsWindowVisible(g_hwnd) && !IsIconic(g_hwnd) &&
                           !(g_occluded && g_swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED));
#else
        bool mainVisible = IsWindowVisible(g_hwnd) && !IsIconic(g_hwnd) &&
                           !(g_occluded && g_swapChain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED);
#endif
        if (mainVisible) {
            g_occluded = false;
            if (g_resizeW != 0 && g_resizeH != 0) {
                CleanupRenderTarget();
                g_swapChain->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
                g_resizeW = g_resizeH = 0;
                CreateRenderTarget();
            }

            a.avatars.Upload(g_device);
            a.pictureBudget = 4;   // map pictures decoded per frame, so a long list doesn't stall

            ImGui::SetCurrentContext(mainContext);
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGui::NewFrame();
            DrawUi(a);
            ImGui::Render();

            const ImVec4& bg = CurrentTheme().bg;
            const float clear[4] = {bg.x, bg.y, bg.z, 1.0f};
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            g_context->ClearRenderTargetView(g_rtv, clear);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
#ifdef UI_TEST
            if (shotMode && NowSec() >= shotAt) {   // hidden window: save the back buffer and quit
                SaveBackBuffer(shotPath);
                PostQuitMessage(0);
            }
            if (shotMode) { g_swapChain->Present(0, 0); Sleep(15); } else
#endif
            g_occluded = g_swapChain->Present(1, 0) == DXGI_STATUS_OCCLUDED;
        }

        // Mini HUD: paces the loop with vsync when the main window isn't drawing.
        RefreshHudFrame(a);
        bool preview = a.settingsTabOpen && mainVisible && GetForegroundWindow() == g_hwnd;
        bool hudDrawn = a.hud.Update(a.cfg, a.hudFrame, g_hwnd, preview, !mainVisible);

        if (!mainVisible && !hudDrawn) MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
    }

    if (a.saveConfigAt > 0) SaveConfig(a.cfgPath, a.cfg);
    UnregisterHotKey(g_hwnd, kHotkeyId);
    UnregisterHotKey(g_hwnd, kHudHotkeyId);
    RemoveTrayIcon();
    a.netcon.Stop();
    a.fetcher.Stop();
    a.avatars.Stop();
    if (a.gameDataThread.joinable()) a.gameDataThread.join();
    a.hud.Destroy();
    ImGui::SetCurrentContext(mainContext);
    g_app = nullptr;
    app.reset();   // releases avatar textures before the device goes away

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(g_hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
