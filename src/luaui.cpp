// ui.*: the part of Dear ImGui that feature scripts can use (see docs\features.md).
//
// A script can't break the tracker's window: everything it opens (child, table, disabled, id ...) is
// tracked here, a wrong end_*() is an error instead of an ImGui assert, and whatever is still open when
// draw() returns or fails is closed for it. Sizes are in pixels at 100% scale; the screen's DPI is applied here.

#include "luaui.h"
#include "app.h"

#include "imgui_internal.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace {

enum class Open { Child, Table, Disabled, Tooltip, Popup, Id, Indent, Wrap };

App* g_app = nullptr;
bool g_active = false;   // inside draw() / settings()
std::vector<Open> g_stack;

const char* Name(Open o) {
    switch (o) {
        case Open::Child: return "begin_child";
        case Open::Table: return "begin_table";
        case Open::Disabled: return "begin_disabled";
        case Open::Tooltip: return "begin_tooltip";
        case Open::Popup: return "begin_popup_modal";
        case Open::Id: return "push_id";
        case Open::Indent: return "indent";
        case Open::Wrap: return "push_wrap";
    }
    return "?";
}

void Close(Open o) {
    switch (o) {
        case Open::Child: ImGui::EndChild(); break;
        case Open::Table: ImGui::EndTable(); break;
        case Open::Disabled: ImGui::EndDisabled(); break;
        case Open::Tooltip: ImGui::EndTooltip(); break;
        case Open::Popup: ImGui::EndPopup(); break;
        case Open::Id: ImGui::PopID(); break;
        case Open::Indent: ImGui::Unindent(); break;
        case Open::Wrap: ImGui::PopTextWrapPos(); break;
    }
}

void Active(lua_State* L) {
    if (!g_active) luaL_error(L, "ui functions work only inside draw() and settings()");
}

void Pop(lua_State* L, Open o) {
    Active(L);
    if (g_stack.empty() || g_stack.back() != o)
        luaL_error(L, "nothing to end: the last thing opened is %s", g_stack.empty() ? "nothing" : Name(g_stack.back()));
    g_stack.pop_back();
    Close(o);
}

float Px(lua_State* L, int i, float def = 0) { return S((float)luaL_optnumber(L, i, def)); }
void PushPx(lua_State* L, float v) { lua_pushnumber(L, v / S(1)); }

std::string Str(lua_State* L, int i) {
    size_t n;
    const char* s = luaL_tolstring(L, i, &n);
    std::string out(s, n);
    lua_pop(L, 1);
    return out;
}

const char* Label(lua_State* L, int i) {
    const char* s = luaL_checkstring(L, i);
    if (!*s) luaL_argerror(L, i, "can't be empty");
    return s;
}

bool Opt(lua_State* L, int table, const char* key) {
    if (!lua_istable(L, table)) return false;
    lua_getfield(L, table, key);
    bool v = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return v;
}

int Hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// "green", "red", "yellow", "blue", "dim", "text" or "#RRGGBB" / "#RRGGBBAA"
ImVec4 Color(lua_State* L, int i) {
    const char* s = luaL_checkstring(L, i);
    if (!strcmp(s, "green")) return kGreen;
    if (!strcmp(s, "red")) return kRed;
    if (!strcmp(s, "yellow")) return kYellow;
    if (!strcmp(s, "blue")) return kBlue;
    if (!strcmp(s, "dim")) return ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    if (!strcmp(s, "text")) return ImGui::GetStyleColorVec4(ImGuiCol_Text);
    size_t n = strlen(s);
    if (s[0] == '#' && (n == 7 || n == 9)) {
        float c[4] = {1, 1, 1, 1};
        bool ok = true;
        for (size_t k = 0; k + 1 < n; k += 2) {
            int hi = Hex(s[k + 1]), lo = Hex(s[k + 2]);
            ok &= hi >= 0 && lo >= 0;
            c[k / 2] = (hi * 16 + lo) / 255.0f;
        }
        if (ok) return ImVec4(c[0], c[1], c[2], c[3]);
    }
    luaL_argerror(L, i, "a color is green, red, yellow, blue, dim, text or #RRGGBB");
    return ImVec4();
}

// ImGui's own table, and only while its columns can still be set up (or rows added).
ImGuiTable* CurrentTable(lua_State* L) {
    ImGuiTable* t = ImGui::GetCurrentTable();
    if (!t || g_stack.empty() || std::find(g_stack.begin(), g_stack.end(), Open::Table) == g_stack.end())
        luaL_error(L, "not inside a table (begin_table)");
    return t;
}

// ---------------------------------------------------------------- text

int text(lua_State* L) { Active(L); ImGui::TextUnformatted(Str(L, 1).c_str()); return 0; }
int text_disabled(lua_State* L) { Active(L); ImGui::TextDisabled("%s", Str(L, 1).c_str()); return 0; }
int text_wrapped(lua_State* L) { Active(L); ImGui::TextWrapped("%s", Str(L, 1).c_str()); return 0; }
int text_colored(lua_State* L) {
    Active(L);
    ImVec4 c = Color(L, 1);
    ImGui::TextColored(c, "%s", Str(L, 2).c_str());
    return 0;
}
int align_text(lua_State* L) { Active(L); ImGui::AlignTextToFramePadding(); return 0; }

// ---------------------------------------------------------------- widgets

int button(lua_State* L) {
    Active(L);
    lua_pushboolean(L, ImGui::Button(luaL_checkstring(L, 1), ImVec2(Px(L, 2), Px(L, 3))));
    return 1;
}

int small_button(lua_State* L) {
    Active(L);
    lua_pushboolean(L, ImGui::SmallButton(luaL_checkstring(L, 1)));
    return 1;
}

// value, changed = ui.checkbox(label, value)
int checkbox(lua_State* L) {
    Active(L);
    bool v = lua_toboolean(L, 2);
    bool changed = ImGui::Checkbox(luaL_checkstring(L, 1), &v);
    lua_pushboolean(L, v);
    lua_pushboolean(L, changed);
    return 2;
}

// index, changed = ui.combo(label, index, {"a", "b"})   (index from 1)
int combo(lua_State* L) {
    Active(L);
    const char* label = luaL_checkstring(L, 1);
    int index = (int)luaL_checkinteger(L, 2) - 1;
    luaL_checktype(L, 3, LUA_TTABLE);
    int n = (int)luaL_len(L, 3);
    if (n > 1000) luaL_argerror(L, 3, "too many items");
    std::vector<std::string> items;
    for (int k = 1; k <= n; ++k) {
        lua_geti(L, 3, k);
        items.push_back(Str(L, -1));
        lua_pop(L, 1);
    }
    std::vector<const char*> ptrs;
    for (const std::string& s : items) ptrs.push_back(s.c_str());
    bool changed = n > 0 && ImGui::Combo(label, &index, ptrs.data(), n);
    lua_pushinteger(L, index + 1);
    lua_pushboolean(L, changed);
    return 2;
}

// text, changed = ui.input_text(label, text, hint, max_length)
int input_text(lua_State* L) {
    Active(L);
    const char* label = luaL_checkstring(L, 1);
    size_t len;
    const char* cur = luaL_optlstring(L, 2, "", &len);
    const char* hint = luaL_optstring(L, 3, "");
    int max = (int)luaL_optinteger(L, 4, 256);
    if (max < 1 || max > 65536) luaL_argerror(L, 4, "between 1 and 65536");
    std::vector<char> buf((size_t)max + 1, 0);
    memcpy(buf.data(), cur, len < (size_t)max ? len : (size_t)max);
    bool changed = ImGui::InputTextWithHint(label, hint, buf.data(), buf.size());
    lua_pushstring(L, buf.data());
    lua_pushboolean(L, changed);
    return 2;
}

// clicked = ui.selectable(label, selected, {span_all, allow_overlap, double_click})
int selectable(lua_State* L) {
    Active(L);
    ImGuiSelectableFlags flags = 0;
    if (Opt(L, 3, "span_all")) flags |= ImGuiSelectableFlags_SpanAllColumns;
    if (Opt(L, 3, "allow_overlap")) flags |= ImGuiSelectableFlags_AllowOverlap;
    if (Opt(L, 3, "double_click")) flags |= ImGuiSelectableFlags_AllowDoubleClick;
    lua_pushboolean(L, ImGui::Selectable(luaL_checkstring(L, 1), lua_toboolean(L, 2), flags));
    return 1;
}

int double_clicked(lua_State* L) { Active(L); lua_pushboolean(L, ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)); return 1; }
int hovered(lua_State* L) { Active(L); lua_pushboolean(L, ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)); return 1; }
int clicked(lua_State* L) { Active(L); lua_pushboolean(L, ImGui::IsItemClicked()); return 1; }

// Shown while the last item is hovered
int tooltip(lua_State* L) {
    Active(L);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", Str(L, 1).c_str());
    return 0;
}

int begin_tooltip(lua_State* L) {
    Active(L);
    bool open = ImGui::BeginTooltip();
    if (open) g_stack.push_back(Open::Tooltip);
    lua_pushboolean(L, open);
    return 1;
}
int end_tooltip(lua_State* L) { Pop(L, Open::Tooltip); return 0; }

// ---------------------------------------------------------------- layout

int same_line(lua_State* L) { Active(L); ImGui::SameLine(Px(L, 1), lua_isnoneornil(L, 2) ? -1.0f : Px(L, 2)); return 0; }
int separator(lua_State* L) { Active(L); ImGui::Separator(); return 0; }
int separator_text(lua_State* L) { Active(L); ImGui::SeparatorText(Str(L, 1).c_str()); return 0; }
int spacing(lua_State* L) { Active(L); ImGui::Spacing(); return 0; }
int next_width(lua_State* L) { Active(L); ImGui::SetNextItemWidth(Px(L, 1)); return 0; }
int width(lua_State* L) { Active(L); PushPx(L, ImGui::GetContentRegionAvail().x); return 1; }
int height(lua_State* L) { Active(L); PushPx(L, ImGui::GetContentRegionAvail().y); return 1; }

int indent(lua_State* L) { Active(L); ImGui::Indent(); g_stack.push_back(Open::Indent); return 0; }
int unindent(lua_State* L) { Pop(L, Open::Indent); return 0; }

int push_wrap(lua_State* L) { Active(L); ImGui::PushTextWrapPos(0); g_stack.push_back(Open::Wrap); return 0; }
int pop_wrap(lua_State* L) { Pop(L, Open::Wrap); return 0; }

// Position inside the window (x, y), and on the screen
int cursor(lua_State* L) { Active(L); ImVec2 p = ImGui::GetCursorPos(); PushPx(L, p.x); PushPx(L, p.y); return 2; }
int set_cursor(lua_State* L) { Active(L); ImGui::SetCursorPos(ImVec2(Px(L, 1), Px(L, 2))); return 0; }
int screen_cursor(lua_State* L) { Active(L); ImVec2 p = ImGui::GetCursorScreenPos(); PushPx(L, p.x); PushPx(L, p.y); return 2; }
int set_screen_cursor(lua_State* L) { Active(L); ImGui::SetCursorScreenPos(ImVec2(Px(L, 1), Px(L, 2))); return 0; }

int begin_disabled(lua_State* L) {
    Active(L);
    ImGui::BeginDisabled(lua_isnoneornil(L, 1) ? true : lua_toboolean(L, 1));
    g_stack.push_back(Open::Disabled);
    return 0;
}
int end_disabled(lua_State* L) { Pop(L, Open::Disabled); return 0; }

int push_id(lua_State* L) {
    Active(L);
    ImGui::PushID(Str(L, 1).c_str());
    g_stack.push_back(Open::Id);
    return 0;
}
int pop_id(lua_State* L) { Pop(L, Open::Id); return 0; }

// ui.begin_child(id, width, height, {border, resize_x}); 0 = the rest of the space
int begin_child(lua_State* L) {
    Active(L);
    ImGuiChildFlags flags = 0;
    if (Opt(L, 4, "border")) flags |= ImGuiChildFlags_Borders;
    if (Opt(L, 4, "resize_x")) flags |= ImGuiChildFlags_ResizeX;
    ImGui::BeginChild(Label(L, 1), ImVec2(Px(L, 2), Px(L, 3)), flags);
    g_stack.push_back(Open::Child);   // EndChild is needed whatever BeginChild returned
    return 0;
}
int end_child(lua_State* L) { Pop(L, Open::Child); return 0; }

// ---------------------------------------------------------------- tables

// shown = ui.begin_table(id, columns, {row_bg, scroll_y, borders})
int begin_table(lua_State* L) {
    Active(L);
    const char* id = Label(L, 1);
    int columns = (int)luaL_checkinteger(L, 2);
    if (columns < 1 || columns > 64) luaL_argerror(L, 2, "between 1 and 64");
    ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp;
    if (Opt(L, 3, "row_bg")) flags |= ImGuiTableFlags_RowBg;
    if (Opt(L, 3, "scroll_y")) flags |= ImGuiTableFlags_ScrollY;
    if (Opt(L, 3, "borders")) flags |= ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerH;
    bool shown = ImGui::BeginTable(id, columns, flags);
    if (shown) g_stack.push_back(Open::Table);
    lua_pushboolean(L, shown);
    return 1;
}
int end_table(lua_State* L) { Pop(L, Open::Table); return 0; }

// ui.table_column(label, width): a fixed width, or none to share the rest
int table_column(lua_State* L) {
    Active(L);
    ImGuiTable* t = CurrentTable(L);
    if (t->IsLayoutLocked) luaL_error(L, "table_column must come before the first row");
    if (t->DeclColumnsCount >= t->ColumnsCount) luaL_error(L, "more table_column calls than the table has columns");
    if (lua_isnoneornil(L, 2)) ImGui::TableSetupColumn(luaL_checkstring(L, 1), ImGuiTableColumnFlags_WidthStretch);
    else ImGui::TableSetupColumn(luaL_checkstring(L, 1), ImGuiTableColumnFlags_WidthFixed, Px(L, 2));
    return 0;
}

// Keeps the header row in view while the table scrolls
int table_freeze(lua_State* L) {
    Active(L);
    ImGuiTable* t = CurrentTable(L);
    if (t->IsLayoutLocked) luaL_error(L, "table_freeze must come before the first row");
    int cols = (int)luaL_optinteger(L, 1, 0), rows = (int)luaL_optinteger(L, 2, 1);
    if (cols < 0 || cols >= t->ColumnsCount || rows < 0 || rows > 16) luaL_error(L, "table_freeze: no such columns / rows");
    ImGui::TableSetupScrollFreeze(cols, rows);
    return 0;
}

int table_headers(lua_State* L) { Active(L); CurrentTable(L); ImGui::TableHeadersRow(); return 0; }
int next_row(lua_State* L) { Active(L); CurrentTable(L); ImGui::TableNextRow(); return 0; }
int next_column(lua_State* L) { Active(L); CurrentTable(L); lua_pushboolean(L, ImGui::TableNextColumn()); return 1; }

// ui.clipper(count, function(i) ... end): calls it only for the rows that are in view (i from 1)
int clipper(lua_State* L) {
    Active(L);
    int count = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    if (count <= 0) return 0;
    ImGuiListClipper c;
    c.Begin(count);
    while (c.Step())
        for (int i = c.DisplayStart; i < c.DisplayEnd; ++i) {
            lua_pushvalue(L, 2);
            lua_pushinteger(L, i + 1);
            lua_call(L, 1, 0);   // an error here is the script's; the clipper ends with this function
        }
    return 0;
}

// ---------------------------------------------------------------- popups

int open_popup(lua_State* L) { Active(L); ImGui::OpenPopup(Label(L, 1)); return 0; }

int begin_popup_modal(lua_State* L) {
    Active(L);
    bool open = ImGui::BeginPopupModal(Label(L, 1), nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    if (open) g_stack.push_back(Open::Popup);
    lua_pushboolean(L, open);
    return 1;
}
int close_popup(lua_State* L) {
    Active(L);
    if (std::find(g_stack.begin(), g_stack.end(), Open::Popup) == g_stack.end()) luaL_error(L, "not inside a popup");
    ImGui::CloseCurrentPopup();
    return 0;
}
int end_popup(lua_State* L) { Pop(L, Open::Popup); return 0; }

// ---------------------------------------------------------------- the game's pictures

// ui.map_picture(campaign, map, width, height): the chapter's picture from the game files
int map_picture(lua_State* L) {
    Active(L);
    std::string campaign = luaL_checkstring(L, 1), map = luaL_optstring(L, 2, "");
    DrawPicture(*g_app, MapPictures(*g_app, map, campaign), ImVec2(Px(L, 3), Px(L, 4)));
    return 0;
}

// ui.chapter_boxes(campaign, map, height): one box per chapter, the current one filled
int chapter_boxes(lua_State* L) {
    Active(L);
    DrawChapterBoxes(*g_app, luaL_checkstring(L, 1), "", luaL_optstring(L, 2, ""), Px(L, 3, 10));
    return 0;
}

const luaL_Reg kFunctions[] = {
    {"text", text}, {"text_disabled", text_disabled}, {"text_wrapped", text_wrapped}, {"text_colored", text_colored},
    {"align_text", align_text}, {"button", button}, {"small_button", small_button}, {"checkbox", checkbox},
    {"combo", combo}, {"input_text", input_text}, {"selectable", selectable}, {"double_clicked", double_clicked},
    {"hovered", hovered}, {"clicked", clicked}, {"tooltip", tooltip}, {"begin_tooltip", begin_tooltip},
    {"end_tooltip", end_tooltip}, {"same_line", same_line}, {"separator", separator},
    {"separator_text", separator_text}, {"spacing", spacing}, {"next_width", next_width}, {"width", width},
    {"height", height}, {"indent", indent}, {"unindent", unindent}, {"push_wrap", push_wrap}, {"pop_wrap", pop_wrap},
    {"cursor", cursor}, {"set_cursor", set_cursor}, {"screen_cursor", screen_cursor},
    {"set_screen_cursor", set_screen_cursor}, {"begin_disabled", begin_disabled}, {"end_disabled", end_disabled},
    {"push_id", push_id}, {"pop_id", pop_id}, {"begin_child", begin_child}, {"end_child", end_child},
    {"begin_table", begin_table}, {"end_table", end_table}, {"table_column", table_column},
    {"table_freeze", table_freeze}, {"table_headers", table_headers}, {"next_row", next_row},
    {"next_column", next_column}, {"clipper", clipper}, {"open_popup", open_popup},
    {"begin_popup_modal", begin_popup_modal}, {"close_popup", close_popup}, {"end_popup", end_popup},
    {"map_picture", map_picture}, {"chapter_boxes", chapter_boxes}, {nullptr, nullptr}};

} // namespace

void OpenLuaUi(lua_State* L, App* app) {
    g_app = app;
    luaL_newlib(L, kFunctions);
    lua_setglobal(L, "ui");
}

void LuaUiBegin() {
    g_stack.clear();
    g_active = true;
}

void LuaUiEnd() {
    while (!g_stack.empty()) {   // left open by the script, or by an error half way
        Close(g_stack.back());
        g_stack.pop_back();
    }
    g_active = false;
}
