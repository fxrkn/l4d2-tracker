#include "hud.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"

#include "imgui.h"
#include "imgui_impl_dx11.h"

#include <d3d11.h>
#include <dwmapi.h>

#include <algorithm>
#include <ctime>

static const ImVec4 kGreen(0.40f, 0.85f, 0.45f, 1.0f);
static const ImVec4 kRed(1.00f, 0.38f, 0.35f, 1.0f);
static const ImVec4 kYellow(1.00f, 0.80f, 0.30f, 1.0f);
static const ImVec4 kBlue(0.45f, 0.70f, 1.00f, 1.0f);
static const wchar_t* kGameWindow = L"Left 4 Dead 2 - Direct3D 9";
const ImVec4 kFriendColor(0.35f, 0.85f, 0.85f, 1.0f);

static ImVec4 Grey() { return CurrentTheme().textDim; }

ImVec4 TrustColor(int trust) {
    switch (trust) {
        case 1: return ImVec4(0.40f, 0.85f, 0.45f, 1.0f);   // trusted
        case 2: return ImVec4(1.00f, 0.62f, 0.20f, 1.0f);   // sus
        case 3: return ImVec4(1.00f, 0.30f, 0.30f, 1.0f);   // avoid
        default: return Grey();
    }
}

const char* TrustLabel(int trust) {
    switch (trust) {
        case 1: return T("TRUSTED");
        case 2: return T("SUS");
        case 3: return T("AVOID");
        default: return "";
    }
}

// ---------------------------------------------------------------- shared helpers

// One font family plus merged fallbacks; nullptr if the main file is missing.
static ImFont* LoadFontFamily(const std::string& fonts, const char* mainFile, float size) {
    ImGuiIO& io = ImGui::GetIO();
    auto exists = [](const std::string& p) { return GetFileAttributesW(Widen(p).c_str()) != INVALID_FILE_ATTRIBUTES; };
    if (!exists(fonts + mainFile)) return nullptr;
    ImFont* font = io.Fonts->AddFontFromFileTTF((fonts + mainFile).c_str(), size);
    if (!font) return nullptr;
    // The merged fonts cover Cyrillic, CJK, Korean and symbols in names.
    ImFontConfig merge;
    merge.MergeMode = true;
    for (const char* f : {"seguisym.ttf", "msyh.ttc", "malgun.ttf", "YuGothM.ttc"})
        if (exists(fonts + f)) io.Fonts->AddFontFromFileTTF((fonts + f).c_str(), size, &merge);
    return font;
}

UiFonts LoadUiFonts(float size) {
    wchar_t winDir[MAX_PATH];
    GetWindowsDirectoryW(winDir, MAX_PATH);
    std::string fonts = Narrow(winDir) + "\\Fonts\\";
    UiFonts out;
    // Segoe UI for the default theme, Tahoma for the classic VGUI themes; both cover Turkish.
    out.modern = LoadFontFamily(fonts, "segoeui.ttf", size);
    if (!out.modern) out.modern = ImGui::GetIO().Fonts->AddFontDefault();
    out.classic = LoadFontFamily(fonts, "tahoma.ttf", size);
    if (!out.classic) out.classic = out.modern;
    return out;
}

void UseThemeFont(const UiFonts& fonts) {
    ImGui::GetIO().FontDefault = CurrentTheme().classic ? fonts.classic : fonts.modern;
}

static std::string MetText(const TrackerEvent& e) {
    if (e.sessions <= 1) return T("first time");
    std::string s = Fmt(T("met %dx"), e.sessions);
    if (e.previousSeen > 0) s += Fmt(T(", last %s"), FormatAgo(e.previousSeen).c_str());
    return s;
}

static std::string ClockTime(int64_t t) {
    time_t tt = (time_t)t;
    tm lt{};
    localtime_s(&lt, &tt);
    char buf[16];
    strftime(buf, sizeof(buf), "%H:%M:%S", &lt);
    return buf;
}

// Pieces of one line, drawn back to back.
static void Part(const ImVec4& col, const std::string& text, bool first = false) {
    if (!first) ImGui::SameLine(0, 0);
    ImGui::TextColored(col, "%s", text.c_str());
}

void DrawEventLine(const TrackerEvent& e, bool withTime) {
    bool first = true;
    if (withTime) {
        Part(Grey(), ClockTime(e.time) + "  ", true);
        first = false;
    }
    const ImVec4 white = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    switch (e.type) {
        case EventType::Join:
        case EventType::Present: {
            bool flagged = e.banned || !e.tags.empty() || e.hasNote || e.trust >= 2;
            Part(flagged ? kYellow : kGreen, flagged ? "! " : "+ ", first);
            Part(e.banned || e.trust == 3 ? kRed : white, e.name);
            if (!e.previousName.empty()) Part(kYellow, " " + Fmt(T("(was %s)"), e.previousName.c_str()));
            Part(Grey(), e.type == EventType::Join ? T(" joined") : T(" is here"));
            Part(Grey(), "  " + MetText(e));
            if (e.isFriend) Part(kFriendColor, std::string("  ") + T("FRIEND"));
            if (e.trust) Part(TrustColor(e.trust), std::string("  ") + TrustLabel(e.trust));
            if (e.banned) Part(kRed, std::string("  ") + T("BAN"));
            if (!e.tags.empty()) Part(kYellow, "  [" + e.tags + "]");
            if (e.hasNote) Part(kBlue, std::string("  ") + T("note"));
            break;
        }
        case EventType::Rename:
            Part(kYellow, "~ " + e.previousName, first);
            Part(Grey(), T(" is now "));
            Part(white, e.name);
            break;
        case EventType::Game:
            Part(kAccent, T("New game: "), first);
            Part(kBlue, e.text);
            break;
        case EventType::Leave:
            Part(Grey(), "- " + Fmt(T("%s left"), e.name.c_str()), first);
            break;
        case EventType::Map:
            Part(kBlue, T("Map: ") + e.text, first);
            break;
        case EventType::Info:
            Part(Grey(), e.text, first);
            break;
        case EventType::Server:
            Part(e.connecting ? kYellow : kGreen, e.connecting ? T("> Joining ") : T("Joined "), first);
            Part(e.cjk ? kRed : white, e.text.empty() ? (e.address.empty() ? T("a server") : e.address) : e.text);
            if (!e.map.empty()) Part(Grey(), " | " + e.map);
            if (!e.address.empty() && !e.text.empty()) Part(Grey(), "  " + e.address);
            if (e.cjk) Part(kRed, "  " + std::string(T("CJK SERVER")));
            break;
        case EventType::Chat: {
            std::string who = (e.team ? std::string(T("(team)")) + " " : std::string()) + (e.self ? std::string(T("You")) : e.name);
            Part(e.self ? kAccent : kBlue, who, first);
            ImGui::SameLine(0, 0);
            ImGui::PushTextWrapPos(0.0f);
            if (e.cut && e.text.empty()) {
                ImGui::TextColored(Grey(), T(": (wrote something the game can't show: letters like ş ğ ı)"));
            } else {
                ImGui::TextUnformatted((": " + e.text).c_str());
                if (e.cut) Part(Grey(), " [...]");
            }
            ImGui::PopTextWrapPos();
            break;
        }
    }
}

// ---------------------------------------------------------------- Hud window

// Events still on screen, newest first.
static std::vector<const TrackerEvent*> RecentEvents(const Config& cfg, const HudFrame& f) {
    int64_t now = NowUnix();
    std::vector<const TrackerEvent*> recent;
    for (auto it = f.events.rbegin(); it != f.events.rend() && (int)recent.size() < cfg.hudMaxEvents; ++it) {
        if (now - it->time > cfg.hudEventSeconds) continue;   // updated events can be out of order
        if (it->type == EventType::Chat && !cfg.hudShowChat) continue;
        recent.push_back(&*it);
    }
    return recent;
}

bool Hud::Create(ID3D11Device* device, ID3D11DeviceContext* context, float scale) {
    device_ = device;
    context_ = context;
    scale_ = scale;
    w_ = (int)(380 * scale);
    h_ = (int)(620 * scale);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"L4D2TrackerHud";
    RegisterClassExW(&wc);

    // Layered + transparent: clicks go to the game below; no activation, no taskbar button.
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            wc.lpszClassName, L"L4D2 Tracker HUD", WS_POPUP, 0, 0, w_, h_, nullptr, nullptr,
                            wc.hInstance, nullptr);
    if (!hwnd_) return false;
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    MARGINS glass = {-1, -1, -1, -1};   // per-pixel alpha from the swap chain
    DwmExtendFrameIntoClientArea(hwnd_, &glass);

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    device_->QueryInterface(IID_PPV_ARGS(&dxgiDevice));
    if (dxgiDevice) dxgiDevice->GetAdapter(&adapter);
    if (adapter) adapter->GetParent(IID_PPV_ARGS(&factory));
    if (factory) {
        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferCount = 2;
        sd.BufferDesc.Width = w_;
        sd.BufferDesc.Height = h_;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd_;
        sd.SampleDesc.Count = 1;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        factory->CreateSwapChain(device_, &sd, &swapChain_);
        factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);
        factory->Release();
    }
    if (adapter) adapter->Release();
    if (dxgiDevice) dxgiDevice->Release();
    if (!swapChain_) return false;
    CreateTarget();

    // Own ImGui context: the HUD has no input and its own display size.
    ImGuiContext* prev = ImGui::GetCurrentContext();
    imgui_ = ImGui::CreateContext();
    ImGui::SetCurrentContext(imgui_);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;
    ImGuiStyle& s = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    s.WindowRounding = 0;
    s.WindowBorderSize = 0;
    s.WindowPadding = ImVec2(12, 10);
    s.ItemSpacing = ImVec2(6, 4);
    s.ScaleAllSizes(scale);
    s.FontScaleDpi = scale;
    ImGui_ImplDX11_Init(device_, context_);
    fonts_ = LoadUiFonts(16.0f);
    ImGui::SetCurrentContext(prev);

    QueryPerformanceCounter(&lastTime_);
    return true;
}

void Hud::CreateTarget() {
    ID3D11Texture2D* back = nullptr;
    swapChain_->GetBuffer(0, IID_PPV_ARGS(&back));
    device_->CreateRenderTargetView(back, nullptr, &rtv_);
    back->Release();
}

void Hud::Destroy() {
    if (imgui_) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(imgui_);
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext(imgui_);
        ImGui::SetCurrentContext(prev == imgui_ ? nullptr : prev);
        imgui_ = nullptr;
    }
    if (rtv_) { rtv_->Release(); rtv_ = nullptr; }
    if (swapChain_) { swapChain_->Release(); swapChain_ = nullptr; }
    if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
}

bool Hud::Update(const Config& cfg, const HudFrame& frame, HWND mainWindow, bool preview, bool vsync) {
    if (!hwnd_ || !swapChain_) return false;

    // Where to show it: over the game's client area, or (settings preview) over this monitor.
    HWND fg = GetForegroundWindow();
    HWND game = FindWindowW(nullptr, kGameWindow);
    RECT area{};
    bool show = false;
    if (cfg.hudEnabled && game && fg == game && IsWindowVisible(game) && !IsIconic(game)) {
        RECT rc;
        GetClientRect(game, &rc);
        POINT tl{0, 0};
        ClientToScreen(game, &tl);
        area = {tl.x, tl.y, tl.x + rc.right, tl.y + rc.bottom};
        // Pop-up mode: only while something is happening (recent events or a server being joined).
        show = cfg.hudMode == 0 || frame.joining || !RecentEvents(cfg, frame).empty();
    } else if (cfg.hudEnabled && preview) {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromWindow(game ? game : mainWindow, MONITOR_DEFAULTTONEAREST), &mi);
        area = mi.rcWork;
        show = true;
    }

    if (!show) {
        if (visible_) {
            ShowWindow(hwnd_, SW_HIDE);
            visible_ = false;
        }
        return false;
    }

    int m = (int)(14 * scale_);
    bool right = (cfg.hudCorner & 1) != 0;
    bool bottom = cfg.hudCorner >= 2;
    int x = right ? area.right - w_ - m : area.left + m;
    int y = bottom ? area.bottom - h_ - m : area.top + m;
    RECT want{x, y, x + w_, y + h_};
    ULONGLONG now = GetTickCount64();
    if (!visible_ || !EqualRect(&want, &lastRect_) || now - lastTopmost_ > 1000) {
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w_, h_, SWP_NOACTIVATE | (visible_ ? 0 : SWP_SHOWWINDOW));
        lastRect_ = want;
        lastTopmost_ = now;
        visible_ = true;
    }

    LARGE_INTEGER t, freq;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&freq);
    float dt = (float)(t.QuadPart - lastTime_.QuadPart) / (float)freq.QuadPart;
    lastTime_ = t;

    ImGuiContext* prev = ImGui::GetCurrentContext();
    ImGui::SetCurrentContext(imgui_);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w_, (float)h_);
    io.DeltaTime = dt > 0 ? dt : 1.0f / 60.0f;
    if (themeGeneration_ != ThemeGeneration()) {   // follow the main window's theme
        themeGeneration_ = ThemeGeneration();
        ImGuiStyle& s = ImGui::GetStyle();
        ApplyThemeColors(s);
        s.FrameBorderSize = 0;
        s.Colors[ImGuiCol_WindowBg] = CurrentTheme().hudBg;
        s.Colors[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.12f);
        UseThemeFont(fonts_);
    }
    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    Draw(cfg, frame);
    ImGui::Render();
    const float clear[4] = {0, 0, 0, 0};
    context_->OMSetRenderTargets(1, &rtv_, nullptr);
    context_->ClearRenderTargetView(rtv_, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ImGui::SetCurrentContext(prev);

    swapChain_->Present(vsync ? 1 : 0, 0);
    return true;
}

void Hud::Draw(const Config& cfg, const HudFrame& f) {
    ImGuiIO& io = ImGui::GetIO();
    bool right = (cfg.hudCorner & 1) != 0;
    bool bottom = cfg.hudCorner >= 2;
    float w = io.DisplaySize.x;
    ImGui::SetNextWindowPos(ImVec2(right ? w : 0, bottom ? io.DisplaySize.y : 0), ImGuiCond_Always,
                            ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, io.DisplaySize.y));
    ImGui::SetNextWindowBgAlpha(cfg.hudOpacity);
    ImGui::Begin("##hud", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing);

    // Header
    ImGui::TextColored(kAccent, T("L4D2 Tracker"));
    ImGui::SameLine();
    if (!f.connected) ImGui::TextColored(Grey(), T("waiting for the game"));
    else if (!f.inGame) ImGui::TextColored(Grey(), T("main menu"));
    else ImGui::TextColored(Grey(), T("%s  |  %d players, %d bots"), f.map.c_str(), (int)f.players.size(), f.bots);

    // Server: the one being joined (before the map loads), else the one you're on
    if (f.joining) {
        std::string name = f.joiningName.empty() ? f.joiningAddress : f.joiningName;
        bool cjk = HasCjk(f.joiningName);
        Part(kYellow, T("Joining: "), true);
        Part(cjk ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), name.empty() ? "..." : name);
        if (cjk) Part(kRed, "  " + std::string(T("CJK SERVER")));
        std::string more = f.joiningMap;
        if (!f.joiningName.empty() && !f.joiningAddress.empty())
            more += (more.empty() ? "" : "  |  ") + f.joiningAddress;
        if (!more.empty()) ImGui::TextColored(Grey(), "%s", more.c_str());
    } else if (f.inGame && !f.hostname.empty()) {
        bool cjk = HasCjk(f.hostname);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(cjk ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s", f.hostname.c_str());
        ImGui::PopTextWrapPos();
        if (cjk) Part(kRed, "  " + std::string(T("CJK SERVER")));
        if (!f.address.empty()) ImGui::TextColored(Grey(), "%s", f.address.c_str());
    }

    // Lobby
    if (cfg.hudShowPlayers && f.inGame && !f.players.empty()) {
        ImGui::Separator();
        float contentRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        for (const HudPlayer& p : f.players) {
            ImGui::TextColored(p.banned || p.trust == 3 ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                               p.name.c_str());
            std::string badge;
            ImVec4 col = Grey();
            if (p.banned) { badge = T("BAN"); col = kRed; }
            else if (p.trust >= 2) { badge = TrustLabel(p.trust); col = TrustColor(p.trust); }
            else if (p.isFriend) { badge = T("FRIEND"); col = kFriendColor; }
            else if (p.trust == 1) { badge = TrustLabel(p.trust); col = TrustColor(p.trust); }
            else if (!p.tags.empty()) { badge = p.tags; col = kYellow; }
            else if (p.sessions <= 1) { badge = T("NEW"); col = kGreen; }
            else badge = std::to_string(p.sessions) + "x";
            if (p.hasNote && !p.banned) badge += " *";
            float bw = ImGui::CalcTextSize(badge.c_str()).x;
            ImGui::SameLine(std::max(contentRight - bw, ImGui::GetCursorPosX() + 8));
            ImGui::TextColored(col, "%s", badge.c_str());
        }
    }

    // Recent events, fading out
    int64_t now = NowUnix();
    std::vector<const TrackerEvent*> recent = RecentEvents(cfg, f);
    if (!recent.empty()) {
        ImGui::Separator();
        for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
            float left = (float)(cfg.hudEventSeconds - (now - (*it)->time));
            float alpha = std::clamp(left / 3.0f, 0.15f, 1.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            DrawEventLine(**it, false);
            ImGui::PopStyleVar();
        }
    }
    ImGui::End();
}
