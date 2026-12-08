#pragma once
#include "imgui.h"

#include <map>
#include <string>

// Colours of the UI. "Source" is built in; more themes are read from themes\*.ini next to the exe
// (see themes\_template.ini for the format; files starting with "_" are skipped).
struct Theme {
    std::string name;
    std::string description;
    std::map<std::string, std::string> descriptions;   // "description.tr = ..." by language code
    ImVec4 bg;            // window background
    ImVec4 panel;         // child panels
    ImVec4 titleBar;
    ImVec4 border;
    ImVec4 frame;         // inputs, placeholders
    ImVec4 frameHover;
    ImVec4 text;
    ImVec4 textDim;
    ImVec4 button, buttonHover, buttonActive;
    ImVec4 select, selectHover, selectActive;   // selected rows, headers
    ImVec4 tab, tabHover, tabSelected;
    ImVec4 tableHeader;
    ImVec4 accent;        // highlights: title, your own chat, played chapters
    ImVec4 hudBg;
    bool classic = false; // VGUI look: Tahoma, bevelled frames
};

// Built-in Source theme plus every themes\*.ini in `dir`. Returns the problems found (empty: none).
std::string LoadThemes(const std::string& dir);
int ThemeCount();
const Theme& GetTheme(int index);
int FindTheme(const std::string& name);   // case-insensitive; -1 if there is none
const Theme& CurrentTheme();
int CurrentThemeIndex();
void SetTheme(int index);                 // also updates kAccent
int ThemeGeneration();                    // changes whenever the theme does (for the HUD)
std::string ThemeDescription(const Theme& t);   // in the current language if the file has it

// Writes the current theme's colours (and border sizes) into a style.
void ApplyThemeColors(ImGuiStyle& s);
ImU32 ThemeU32(const ImVec4& c, float alphaMul = 1.0f);

extern ImVec4 kAccent;                    // follows the current theme
