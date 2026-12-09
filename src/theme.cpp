#include "theme.h"
#include "i18n.h"
#include "util.h"

#include <windows.h>
#include <fstream>
#include <vector>

static ImVec4 Rgb(int r, int g, int b, float a = 1.0f) { return ImVec4(r / 255.0f, g / 255.0f, b / 255.0f, a); }

// The built-in theme: grey VGUI panels and white text, like the CS:S / L4D2 menus.
static Theme SourceTheme() {
    Theme t;
    t.name = "Source";
    t.bg = Rgb(62, 62, 62);
    t.panel = Rgb(54, 54, 54);
    t.titleBar = Rgb(40, 40, 40);
    t.border = Rgb(120, 120, 120);
    t.frame = Rgb(36, 36, 36);
    t.frameHover = Rgb(46, 46, 46);
    t.text = Rgb(235, 235, 235);
    t.textDim = Rgb(155, 155, 155);
    t.button = Rgb(82, 82, 82);
    t.buttonHover = Rgb(104, 104, 104);
    t.buttonActive = Rgb(128, 128, 128);
    t.select = Rgb(110, 110, 110, 0.70f);
    t.selectHover = Rgb(125, 125, 125, 0.80f);
    t.selectActive = Rgb(140, 140, 140, 0.90f);
    t.tab = Rgb(70, 70, 70);
    t.tabHover = Rgb(104, 104, 104);
    t.tabSelected = Rgb(96, 96, 96);
    t.tableHeader = Rgb(74, 74, 74);
    t.accent = Rgb(255, 176, 0);
    t.hudBg = Rgb(30, 30, 30);
    t.classic = true;
    return t;
}

// The default theme, after the logo: dark slate-navy panels, white text, the cap's blue for highlights.
// Kept quiet on purpose: the blue is only in what you act on (selection, tabs, check marks).
static Theme TrackerTheme() {
    Theme t;
    t.name = "Tracker";
    t.bg = Rgb(30, 36, 45);
    t.panel = Rgb(25, 31, 39);
    t.titleBar = Rgb(20, 25, 32);
    t.border = Rgb(52, 63, 78);
    t.frame = Rgb(17, 22, 29);
    t.frameHover = Rgb(27, 35, 46);
    t.text = Rgb(228, 234, 241);
    t.textDim = Rgb(128, 143, 161);
    t.button = Rgb(42, 56, 75);
    t.buttonHover = Rgb(50, 72, 102);
    t.buttonActive = Rgb(60, 88, 128);
    t.select = Rgb(46, 86, 140, 0.60f);
    t.selectHover = Rgb(54, 98, 158, 0.70f);
    t.selectActive = Rgb(62, 110, 176, 0.80f);
    t.tab = Rgb(35, 43, 54);
    t.tabHover = Rgb(50, 72, 102);
    t.tabSelected = Rgb(41, 64, 98);
    t.tableHeader = Rgb(36, 45, 57);
    t.accent = Rgb(92, 156, 230);
    t.hudBg = Rgb(18, 23, 30);
    t.classic = false;
    return t;
}

static std::vector<Theme> BuiltInThemes() { return {TrackerTheme(), SourceTheme()}; }

static std::vector<Theme> g_themes = BuiltInThemes();
static int g_theme = 0;
static int g_generation = 0;
ImVec4 kAccent = g_themes[0].accent;

// "#RRGGBB" or "#RRGGBBAA"
static bool ParseColor(const std::string& s, ImVec4& out) {
    std::string h = s[0] == '#' ? s.substr(1) : s;
    if (h.size() != 6 && h.size() != 8) return false;
    for (char c : h)
        if (!isxdigit((unsigned char)c)) return false;
    unsigned v = (unsigned)strtoul(h.c_str(), nullptr, 16);
    if (h.size() == 6) v = (v << 8) | 0xFF;
    out = ImVec4(((v >> 24) & 255) / 255.0f, ((v >> 16) & 255) / 255.0f, ((v >> 8) & 255) / 255.0f, (v & 255) / 255.0f);
    return true;
}

// Reads one theme file; missing colours keep the Source theme's. Returns an error, empty if fine.
static std::string ReadThemeFile(const std::wstring& path, Theme& t) {
    std::ifstream in(path);
    if (!in) return "can't open";
    t = SourceTheme();
    t.name.clear();
    struct Field { const char* key; ImVec4 Theme::*color; };
    static const Field fields[] = {
        {"bg", &Theme::bg}, {"panel", &Theme::panel}, {"title_bar", &Theme::titleBar}, {"border", &Theme::border},
        {"frame", &Theme::frame}, {"frame_hover", &Theme::frameHover}, {"text", &Theme::text},
        {"text_dim", &Theme::textDim}, {"button", &Theme::button}, {"button_hover", &Theme::buttonHover},
        {"button_active", &Theme::buttonActive}, {"select", &Theme::select}, {"select_hover", &Theme::selectHover},
        {"select_active", &Theme::selectActive}, {"tab", &Theme::tab}, {"tab_hover", &Theme::tabHover},
        {"tab_selected", &Theme::tabSelected}, {"table_header", &Theme::tableHeader}, {"accent", &Theme::accent},
        {"hud_bg", &Theme::hudBg},
    };
    std::string line;
    int lineNo = 0;
    while (std::getline(in, line)) {
        ++lineNo;
        if (lineNo == 1 && line.rfind("\xEF\xBB\xBF", 0) == 0) line = line.substr(3);   // UTF-8 BOM
        line = Trim(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) return "line " + std::to_string(lineNo) + ": expected key = value";
        std::string key = ToLowerAscii(Trim(line.substr(0, eq)));
        std::string val = Trim(line.substr(eq + 1));
        if (key == "name") { t.name = val; continue; }
        if (key.rfind("description", 0) == 0) continue;   // older theme files had one; no longer shown
        val = Trim(val.substr(0, val.find(';')));   // "#171A1C   ; comment"
        if (key == "classic") { t.classic = val == "1" || ToLowerAscii(val) == "true"; continue; }
        bool known = false;
        for (const Field& f : fields) {
            if (key != f.key) continue;
            known = true;
            if (val.empty() || !ParseColor(val, t.*(f.color)))
                return "line " + std::to_string(lineNo) + ": " + key + " is not a colour like #RRGGBB or #RRGGBBAA";
        }
        if (!known) return "line " + std::to_string(lineNo) + ": unknown key \"" + key + "\"";
    }
    if (t.name.empty()) return "no name = ...";
    return {};
}

std::string LoadThemes(const std::string& dir) {
    std::string current = g_themes[g_theme].name;
    g_themes = BuiltInThemes();
    std::string problems;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\*.ini").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            Theme t;
            std::string file = Narrow(fd.cFileName);
            if (file[0] == '_') continue;   // _template.ini
            std::string err = ReadThemeFile(Widen(dir) + L"\\" + fd.cFileName, t);
            if (err.empty() && FindTheme(t.name) >= 0) err = "a theme called \"" + t.name + "\" is already loaded";
            if (!err.empty()) problems += (problems.empty() ? "" : "\n") + file + ": " + err;
            else g_themes.push_back(std::move(t));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    int keep = FindTheme(current);
    SetTheme(keep >= 0 ? keep : 0);
    return problems;
}

int ThemeCount() { return (int)g_themes.size(); }
const Theme& GetTheme(int index) { return g_themes[(index >= 0 && index < ThemeCount()) ? index : 0]; }

int FindTheme(const std::string& name) {
    for (int i = 0; i < ThemeCount(); ++i)
        if (ToLowerAscii(g_themes[i].name) == ToLowerAscii(name)) return i;
    return -1;
}

const Theme& CurrentTheme() { return g_themes[g_theme]; }
int CurrentThemeIndex() { return g_theme; }
int ThemeGeneration() { return g_generation; }

void SetTheme(int index) {
    g_theme = (index >= 0 && index < ThemeCount()) ? index : 0;
    kAccent = g_themes[g_theme].accent;
    ++g_generation;
}

ImU32 ThemeU32(const ImVec4& c, float alphaMul) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * alphaMul));
}

void ApplyThemeColors(ImGuiStyle& s) {
    const Theme& t = CurrentTheme();
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = t.text;
    c[ImGuiCol_TextDisabled] = t.textDim;
    c[ImGuiCol_WindowBg] = t.bg;
    c[ImGuiCol_ChildBg] = t.panel;
    c[ImGuiCol_PopupBg] = ImVec4(t.panel.x, t.panel.y, t.panel.z, 0.97f);
    c[ImGuiCol_Border] = t.border;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, t.classic ? 0.35f : 0.0f);
    c[ImGuiCol_FrameBg] = t.frame;
    c[ImGuiCol_FrameBgHovered] = t.frameHover;
    c[ImGuiCol_FrameBgActive] = t.frameHover;
    c[ImGuiCol_TitleBg] = t.titleBar;
    c[ImGuiCol_TitleBgActive] = t.titleBar;
    c[ImGuiCol_ScrollbarBg] = ImVec4(t.frame.x, t.frame.y, t.frame.z, 0.6f);
    c[ImGuiCol_ScrollbarGrab] = t.button;
    c[ImGuiCol_ScrollbarGrabHovered] = t.buttonHover;
    c[ImGuiCol_ScrollbarGrabActive] = t.buttonActive;
    c[ImGuiCol_CheckMark] = t.accent;
    c[ImGuiCol_SliderGrab] = t.buttonHover;
    c[ImGuiCol_SliderGrabActive] = t.buttonActive;
    c[ImGuiCol_Button] = t.button;
    c[ImGuiCol_ButtonHovered] = t.buttonHover;
    c[ImGuiCol_ButtonActive] = t.buttonActive;
    c[ImGuiCol_Header] = t.select;
    c[ImGuiCol_HeaderHovered] = t.selectHover;
    c[ImGuiCol_HeaderActive] = t.selectActive;
    c[ImGuiCol_Separator] = t.border;
    c[ImGuiCol_SeparatorHovered] = t.buttonHover;
    c[ImGuiCol_SeparatorActive] = t.buttonActive;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ResizeGripHovered] = t.buttonHover;
    c[ImGuiCol_ResizeGripActive] = t.buttonActive;
    c[ImGuiCol_Tab] = t.tab;
    c[ImGuiCol_TabHovered] = t.tabHover;
    c[ImGuiCol_TabSelected] = t.tabSelected;
    c[ImGuiCol_TabSelectedOverline] = t.accent;
    c[ImGuiCol_TabDimmed] = t.tab;
    c[ImGuiCol_TabDimmedSelected] = t.tabSelected;
    c[ImGuiCol_TableHeaderBg] = t.tableHeader;
    c[ImGuiCol_TableBorderStrong] = t.border;
    c[ImGuiCol_TableBorderLight] = ImVec4(t.border.x, t.border.y, t.border.z, 0.55f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, t.classic ? 0.035f : 0.025f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(t.accent.x, t.accent.y, t.accent.z, 0.35f);
    c[ImGuiCol_NavCursor] = t.accent;
    c[ImGuiCol_PlotHistogram] = t.accent;
    // Classic VGUI: thin bevel lines around inputs and buttons
    s.FrameBorderSize = t.classic ? 1.0f : 0.0f;
    s.TabBorderSize = t.classic ? 1.0f : 0.0f;
}
