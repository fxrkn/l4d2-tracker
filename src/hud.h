#pragma once
#include "config.h"
#include "tracker.h"
#include "imgui.h"

#include <windows.h>
#include <string>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct IDXGISwapChain;
struct ID3D11RenderTargetView;
struct ImGuiContext;

struct HudPlayer {
    std::string name;
    int sessions = 0;
    bool banned = false;
    bool hasNote = false;
    std::string tags;
    int trust = 0;
    bool isFriend = false;
};

struct HudFrame {
    bool connected = false;   // netcon connected
    bool inGame = false;
    std::string hostname;
    std::string address;
    std::string map;
    // A server being joined, before the map has loaded
    bool joining = false;
    std::string joiningName;
    std::string joiningAddress;
    std::string joiningMap;
    int bots = 0;
    std::vector<HudPlayer> players;
    std::vector<TrackerEvent> events;
};

// Fonts of one ImGui context: Segoe UI, and Tahoma for the classic themes; each with fallbacks for non-Latin names.
struct UiFonts {
    ImFont* modern = nullptr;
    ImFont* classic = nullptr;
};
UiFonts LoadUiFonts(float size);
// Makes the current theme's font the default of the current context (takes effect next frame).
void UseThemeFont(const UiFonts& fonts);
// Colour and short label for a trust level (label empty for none).
ImVec4 TrustColor(int trust);
const char* TrustLabel(int trust);
extern const ImVec4 kFriendColor;
// One event as a line of text (shared by the HUD and the main window's activity list).
void DrawEventLine(const TrackerEvent& e, bool withTime);

// Small click-through overlay drawn over the game's corner. A separate transparent window,
// not injected: it is only shown while the game (or the HUD settings preview) is in front.
class Hud {
public:
    bool Create(ID3D11Device* device, ID3D11DeviceContext* context, float scale);
    void Destroy();
    // Returns true if it presented a frame.
    bool Update(const Config& cfg, const HudFrame& frame, HWND mainWindow, bool preview, bool vsync);

private:
    void Draw(const Config& cfg, const HudFrame& f);
    void CreateTarget();

    HWND hwnd_ = nullptr;
    ID3D11Device* device_ = nullptr;
    ID3D11DeviceContext* context_ = nullptr;
    IDXGISwapChain* swapChain_ = nullptr;
    ID3D11RenderTargetView* rtv_ = nullptr;
    ImGuiContext* imgui_ = nullptr;
    float scale_ = 1.0f;
    int w_ = 0, h_ = 0;
    bool visible_ = false;
    RECT lastRect_{};
    ULONGLONG lastTopmost_ = 0;
    LARGE_INTEGER lastTime_{};
    UiFonts fonts_;
    int themeGeneration_ = -1;   // theme applied to the HUD's style
};
