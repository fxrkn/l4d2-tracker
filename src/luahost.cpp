// Runs feature packages: one Lua state per package, in a sandbox.
//
// What a script gets (docs\features.md has the details):
//   Lua's base library without dofile / loadfile (load reads text only), string, table, math, utf8,
//   coroutine; os.time / os.clock; require for .lua files in its own folder; print (to its log).
//   ui        ImGui (luaui.cpp)
//   tracker   the tracker: settings, translations, the game you're in, campaigns, toasts, links
//   json      decode / encode
//   http      GET from the https sites feature.ini lists ("network"); {steam_key} in a Steam Web API
//             address is filled in here, the script never sees the key
//   servers   A2S queries to game servers ("servers = yes")
//   discord   your Discord status ("discord = <application id>"), through the Discord app on this PC
//   program   runs a program from its folder that feature.ini lists ("programs"), after you allowed it
// Not there: files, io, os.execute, loading native code, debug. Each call into the script has a time
// limit and the whole state a memory limit; a script that breaks stops only its own package.
//
// Background work (http, servers, programs) runs on threads and hands its results to the main thread
// through an inbox; callbacks run there, between frames, never at the same time as anything else.

#include "a2s.h"
#include "app.h"
#include "features.h"
#include "i18n.h"
#include "luaui.h"
#include "childprocess.h"
#include "discord.h"
#include "steam.h"
#include "util.h"

#include <winhttp.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>

#include "json.hpp"
using json = nlohmann::json;

namespace {

const size_t kMemoryLimit = 256u << 20;   // per package
const double kDrawSeconds = 1.0;          // one draw() / settings() call
const double kCallSeconds = 3.0;          // load, update(), a callback
const int kMaxRequests = 8;               // http / servers requests running at once
const int kMaxPrograms = 4;
const size_t kMaxInbox = 20000;           // results waiting for the main thread
const size_t kLogLines = 200;

struct Inbox {
    std::mutex mu;
    std::vector<std::function<void(lua_State*)>> items;
    std::atomic<bool> open{true};
    std::atomic<int> requests{0};
    void Post(std::function<void(lua_State*)> fn) {
        if (!open) return;
        std::lock_guard<std::mutex> lk(mu);
        if (items.size() < kMaxInbox) items.push_back(std::move(fn));
    }
};

std::string GameBinDir(const App& a) {
    std::string dir = GameDataReady(a) ? a.gameData.GameDir() : (!a.cfg.gameDir.empty() ? a.cfg.gameDir : FindL4D2Dir());
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return dir.empty() ? "" : dir + "\\bin";
}

bool SettingName(const std::string& s) {
    if (s.empty() || s.size() > 64 || s == "enabled" || s == "allowed") return false;
    for (char c : s)
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_') return false;
    return true;
}

// "https://host/..." -> "host" (lower case), "" if it isn't a plain https address. The host is read by
// WinHTTP's own parser, the one HttpGet connects with, so this check and the connection can't disagree
// about where a request goes (and so where a filled-in {steam_key} goes).
std::string HttpsHost(const std::string& url) {
    if (url.rfind("https://", 0) != 0 || url.size() > 4000) return {};
    for (char c : url)   // no user:pass@, fragments, backslashes, spaces or control characters
        if ((unsigned char)c <= 32 || c == '@' || c == '#' || c == '\\' || c == 127) return {};
    std::wstring w = Widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.dwUserNameLength = 1;   // asked for, so a user name would show up
    uc.dwPasswordLength = 1;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) return {};
    if (uc.nScheme != INTERNET_SCHEME_HTTPS || uc.nPort != INTERNET_DEFAULT_HTTPS_PORT || uc.dwUserNameLength ||
        uc.dwPasswordLength || uc.dwHostNameLength == 0)
        return {};
    return ToLowerAscii(Narrow(std::wstring(host, uc.dwHostNameLength)));
}

std::string UrlEscape(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
    }
    return out;
}

// ---------------------------------------------------------------- json <-> Lua

void PushJson(lua_State* L, const json& j, int depth) {
    if (depth > 100) luaL_error(L, "json is nested too deep");
    luaL_checkstack(L, 4, "json");
    switch (j.type()) {
        case json::value_t::object:
            lua_createtable(L, 0, (int)j.size());
            for (auto it = j.begin(); it != j.end(); ++it) {
                lua_pushlstring(L, it.key().data(), it.key().size());
                PushJson(L, it.value(), depth + 1);
                lua_rawset(L, -3);
            }
            break;
        case json::value_t::array: {
            lua_createtable(L, (int)j.size(), 0);
            lua_Integer i = 1;
            for (const json& v : j) {
                PushJson(L, v, depth + 1);
                lua_rawseti(L, -2, i++);
            }
            break;
        }
        case json::value_t::string: {
            const std::string& s = j.get_ref<const std::string&>();
            lua_pushlstring(L, s.data(), s.size());
            break;
        }
        case json::value_t::boolean: lua_pushboolean(L, j.get<bool>()); break;
        case json::value_t::number_integer: lua_pushinteger(L, (lua_Integer)j.get<int64_t>()); break;
        case json::value_t::number_unsigned: {
            uint64_t v = j.get<uint64_t>();
            if (v <= (uint64_t)INT64_MAX) lua_pushinteger(L, (lua_Integer)v);
            else lua_pushnumber(L, (lua_Number)v);
            break;
        }
        case json::value_t::number_float: lua_pushnumber(L, j.get<double>()); break;
        default: lua_pushnil(L); break;   // null
    }
}

json ToJson(lua_State* L, int i, int depth) {
    if (depth > 100) luaL_error(L, "json.encode: nested too deep (a table inside itself?)");
    i = lua_absindex(L, i);
    switch (lua_type(L, i)) {
        case LUA_TNIL: return nullptr;
        case LUA_TBOOLEAN: return (bool)lua_toboolean(L, i);
        case LUA_TNUMBER:
            if (lua_isinteger(L, i)) return (int64_t)lua_tointeger(L, i);
            return lua_tonumber(L, i);
        case LUA_TSTRING: {
            size_t n;
            const char* s = lua_tolstring(L, i, &n);
            return std::string(s, n);
        }
        case LUA_TTABLE: {
            lua_Integer n = luaL_len(L, i);
            if (n > 0) {   // a list
                json arr = json::array();
                for (lua_Integer k = 1; k <= n; ++k) {
                    lua_geti(L, i, k);
                    arr.push_back(ToJson(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return arr;
            }
            json obj = json::object();
            lua_pushnil(L);
            while (lua_next(L, i)) {
                if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "json.encode: an object's keys must be strings");
                obj[lua_tostring(L, -2)] = ToJson(L, -1, depth + 1);
                lua_pop(L, 1);
            }
            return obj;
        }
        default: luaL_error(L, "json.encode: can't encode a %s", luaL_typename(L, i));
    }
    return nullptr;
}

// ---------------------------------------------------------------- the package

class LuaFeature : public Feature {
public:
    explicit LuaFeature(const FeatureInfo& f)
        : id_(f.id), dir_(f.dir), network_(f.network), servers_(f.servers), discordId_(f.discord),
          programNames_(f.programs) {}
    ~LuaFeature() override { Shutdown(); }

    void Start(App& a) override {
        if (L_) return;
        app_ = &a;
        error_.clear();
        mem_ = 0;
        L_ = lua_newstate(Alloc, this);
        if (!L_) { error_ = "not enough memory"; return; }
        *(LuaFeature**)lua_getextraspace(L_) = this;
        lua_sethook(L_, Hook, LUA_MASKCOUNT, 10000);
        inbox_ = std::make_shared<Inbox>();
        bool ok = Protected("main.lua", kCallSeconds, [&](lua_State* L) {
            OpenLibraries(L);
            std::string code;
            if (!ReadFile(dir_ + "\\main.lua", code)) luaL_error(L, "can't read main.lua");
            if (luaL_loadbufferx(L, code.data(), code.size(), "@main.lua", "t") != LUA_OK) lua_error(L);
            lua_call(L, 0, 1);
            if (!lua_istable(L, -1)) luaL_error(L, "main.lua has to end with  return feature  (a table)");
            lua_getfield(L, -1, "tab");
            tab_ = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
            lua_pop(L, 1);
            featureRef_ = luaL_ref(L, LUA_REGISTRYINDEX);
        });
        if (!ok) return;
        CallMethod("start", kCallSeconds, false);
    }

    void Stop(App&) override { Shutdown(); }

    void Update(App& a) override {
        app_ = &a;
        Drain();
        CallMethod("update", kCallSeconds, false);
    }

    std::string TabTitle() override { return L_ && !tab_.empty() ? Translate(tab_) : ""; }

    void DrawTab(App& a) override {
        app_ = &a;
        Drain();
        if (!L_) {
            DrawStopped(a);
            return;
        }
        CallMethod("draw", kDrawSeconds, true);
    }

    void DrawSettings(App& a) override {
        app_ = &a;
        if (L_) CallMethod("settings", kDrawSeconds, true);
    }

    std::string Error() override { return error_; }
    std::vector<std::string> Log() override { return std::vector<std::string>(log_.begin(), log_.end()); }

private:
    // ------------------------------------------------------------ running the script

    static LuaFeature* Self(lua_State* L) { return *(LuaFeature**)lua_getextraspace(L); }

    static void* Alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
        LuaFeature* f = (LuaFeature*)ud;
        size_t old = ptr ? osize : 0;
        if (nsize == 0) {
            f->mem_ -= old;
            free(ptr);
            return nullptr;
        }
        if (nsize > old && f->mem_ - old + nsize > kMemoryLimit) return nullptr;   // Lua reports "not enough memory"
        void* p = realloc(ptr, nsize);
        if (p) f->mem_ = f->mem_ - old + nsize;
        return p;
    }

    static void Hook(lua_State* L, lua_Debug*) {
        LuaFeature* f = Self(L);
        if (NowSec() <= f->deadline_) return;
        // From now on every instruction fails, so a pcall in the script can't catch this and carry on
        lua_sethook(L, Hook, LUA_MASKCOUNT, 1);
        luaL_error(L, "took too long (an endless loop?)");
    }

    static int Traceback(lua_State* L) {
        const char* msg = lua_tostring(L, 1);
        luaL_traceback(L, L, msg ? msg : "error", 1);
        return 1;
    }

    static int RunBody(lua_State* L) {
        auto* body = (std::function<void(lua_State*)>*)lua_touserdata(L, 1);
        lua_remove(L, 1);
        (*body)(L);
        return 0;
    }

    // Runs body inside a protected call: a Lua error (or a C++ exception) stops the package, not the tracker.
    bool Protected(const char* what, double seconds, std::function<void(lua_State*)> body) {
        if (!L_) return false;
        lua_State* L = L_;
        int top = lua_gettop(L);
        double prevDeadline = deadline_;
        bool nested = calls_ > 0;
        if (!nested) {
            deadline_ = NowSec() + seconds;
            lua_sethook(L, Hook, LUA_MASKCOUNT, 10000);
        }
        ++calls_;
        lua_pushcfunction(L, Traceback);
        lua_pushcfunction(L, RunBody);
        lua_pushlightuserdata(L, &body);
        int status = lua_pcall(L, 1, 0, top + 1);
        --calls_;
        if (!nested) deadline_ = prevDeadline;
        if (status != LUA_OK) {
            std::string msg = lua_tostring(L, -1) ? lua_tostring(L, -1) : "error";
            lua_settop(L, top);
            Fail(std::string(what) + ": " + msg);
            return false;
        }
        lua_settop(L, top);
        return true;
    }

    // feature.<name>() if the script has it
    void CallMethod(const char* name, double seconds, bool ui) {
        if (!L_ || featureRef_ == LUA_NOREF) return;
        if (ui) LuaUiBegin();
        Protected(name, seconds, [&](lua_State* L) {
            lua_rawgeti(L, LUA_REGISTRYINDEX, featureRef_);
            lua_getfield(L, -1, name);
            if (!lua_isfunction(L, -1)) return;
            lua_call(L, 0, 0);
        });
        if (ui) LuaUiEnd();
    }

    void Fail(const std::string& msg) {
        error_ = msg;
        AddLog("ERROR " + msg);
        // Can't close the state from inside a call; it is closed when that returns
        if (calls_ == 0) Shutdown();
        else failed_ = true;
    }

    void Shutdown() {
        if (inbox_) inbox_->open = false;
        for (auto& [id, p] : programs_) p.process->Kill();
        programs_.clear();
        discord_.reset();   // closes the connection: the status goes away from Discord
        if (L_) lua_close(L_);
        L_ = nullptr;
        featureRef_ = LUA_NOREF;
        inbox_.reset();
        tab_.clear();
        failed_ = false;
    }

    // Results from background threads: their callbacks run now
    void Drain() {
        if (!L_ || !inbox_) return;
        std::vector<std::function<void(lua_State*)>> items;
        {
            std::lock_guard<std::mutex> lk(inbox_->mu);
            items.swap(inbox_->items);
        }
        for (auto& item : items) {
            if (!L_) break;
            Protected("callback", kCallSeconds, item);
        }
        if (failed_) Shutdown();
    }

    // Calls a function kept in the registry with what push() puts on the stack. keep: it is called again later.
    static void CallRef(lua_State* L, int ref, bool keep, const std::function<int(lua_State*)>& push) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        if (!keep) luaL_unref(L, LUA_REGISTRYINDEX, ref);
        if (!lua_isfunction(L, -1)) { lua_pop(L, 1); return; }
        int n = push(L);
        lua_call(L, n, 0);
    }

    void AddLog(const std::string& line) {
        log_.push_back(line.size() > 2000 ? line.substr(0, 2000) + "..." : line);
        while (log_.size() > kLogLines) log_.pop_front();
    }

    void DrawStopped(App&) {
        ImGui::TextColored(kRed, "%s", T("This feature stopped because of an error in its script:"));
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(error_.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        if (ImGui::Button(T("Start it again"))) Start(*app_);
    }

    static bool ReadFile(const std::string& path, std::string& out) {
        std::ifstream in(Widen(path), std::ios::binary);
        if (!in) return false;
        std::stringstream ss;
        ss << in.rdbuf();
        out = ss.str();
        if (out.rfind("\xEF\xBB\xBF", 0) == 0) out.erase(0, 3);
        return true;
    }

    // ------------------------------------------------------------ translations

    // The package's own locales\<code>.po first, then the tracker's
    std::string Translate(const std::string& english) {
        if (stringsGeneration_ != LocaleGeneration()) {
            stringsGeneration_ = LocaleGeneration();
            std::string problem =
                ReadTranslations(dir_ + "\\locales\\" + CurrentLocale() + ".po", strings_);
            if (!problem.empty()) AddLog("locales\\" + CurrentLocale() + ".po: " + problem);
        }
        size_t hash = english.find("##");
        std::string visible = hash == std::string::npos ? english : english.substr(0, hash);
        auto it = strings_.find(visible);
        if (it != strings_.end()) return hash == std::string::npos ? it->second : it->second + english.substr(hash);
        return Tr(english);
    }

    // ------------------------------------------------------------ the libraries

    void OpenLibraries(lua_State* L) {
        static const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},     {LUA_STRLIBNAME, luaopen_string},
                                        {LUA_TABLIBNAME, luaopen_table}, {LUA_MATHLIBNAME, luaopen_math},
                                        {LUA_UTF8LIBNAME, luaopen_utf8}, {LUA_COLIBNAME, luaopen_coroutine}};
        for (const luaL_Reg& lib : libs) {
            luaL_requiref(L, lib.name, lib.func, 1);
            lua_pop(L, 1);
        }
        // Files and native code are out; load reads source text only (compiled chunks could break the sandbox)
        for (const char* name : {"dofile", "loadfile"}) {
            lua_pushnil(L);
            lua_setglobal(L, name);
        }
        lua_register(L, "load", LoadText);
        lua_register(L, "print", Print);
        lua_register(L, "require", Require);
        lua_getglobal(L, "string");
        lua_pushnil(L);
        lua_setfield(L, -2, "dump");
        lua_pop(L, 1);

        static const luaL_Reg os[] = {{"time", OsTime}, {"clock", OsClock}, {nullptr, nullptr}};
        luaL_newlib(L, os);
        lua_setglobal(L, "os");

        static const luaL_Reg tracker[] = {
            {"T", TrackerT}, {"now", OsTime}, {"clock", Clock}, {"toast", Toast_}, {"open_url", OpenUrl_},
            {"get", Get}, {"set", Set}, {"has_steam_key", HasSteamKey}, {"game", Game},
            {"game_data_ready", GameReady}, {"campaigns", Campaigns}, {"campaign", CampaignOf},
            {"campaign_title", CampaignTitle_}, {"format_ago", FormatAgo_}, {"format_duration", FormatDuration_},
            {"thousands", Thousands}, {nullptr, nullptr}};
        luaL_newlib(L, tracker);
        lua_setglobal(L, "tracker");

        static const luaL_Reg jsonLib[] = {{"decode", JsonDecode}, {"encode", JsonEncode}, {nullptr, nullptr}};
        luaL_newlib(L, jsonLib);
        lua_setglobal(L, "json");

        static const luaL_Reg http[] = {{"get", HttpGet_}, {nullptr, nullptr}};
        luaL_newlib(L, http);
        lua_setglobal(L, "http");

        static const luaL_Reg servers[] = {{"info", ServersInfo}, {"players", ServersPlayers}, {nullptr, nullptr}};
        luaL_newlib(L, servers);
        lua_setglobal(L, "servers");

        static const luaL_Reg discord[] = {{"set", DiscordSet}, {"clear", DiscordClear}, {"status", DiscordStatus_},
                                           {nullptr, nullptr}};
        luaL_newlib(L, discord);
        lua_setglobal(L, "discord");

        static const luaL_Reg program[] = {{"start", ProgramStart}, {"stop", ProgramStop}, {nullptr, nullptr}};
        luaL_newlib(L, program);
        lua_setglobal(L, "program");

        OpenLuaUi(L, app_);
    }

    // load(text [, name [, mode [, env]]]), text only
    static int LoadText(lua_State* L) {
        size_t n;
        const char* s = luaL_checklstring(L, 1, &n);
        const char* name = luaL_optstring(L, 2, "=(load)");
        int status = luaL_loadbufferx(L, s, n, name, "t");
        if (status != LUA_OK) {
            lua_pushnil(L);
            lua_insert(L, -2);
            return 2;
        }
        if (!lua_isnone(L, 4)) {   // env: the chunk's first upvalue
            lua_pushvalue(L, 4);
            if (!lua_setupvalue(L, -2, 1)) lua_pop(L, 1);
        }
        return 1;
    }

    static int Print(lua_State* L) {
        std::string line;
        int n = lua_gettop(L);
        for (int i = 1; i <= n; ++i) {
            size_t len;
            const char* s = luaL_tolstring(L, i, &len);
            if (i > 1) line += "  ";
            line.append(s, len);
            lua_pop(L, 1);
        }
        Self(L)->AddLog(line);
        return 0;
    }

    // require("name"): name.lua from the package's folder, run once
    static int Require(lua_State* L) {
        std::string name = luaL_checkstring(L, 1);
        bool plain = !name.empty() && name.size() <= 64;
        for (char c : name) plain &= isalnum((unsigned char)c) || c == '_';
        if (!plain) luaL_argerror(L, 1, "a file name in the package's folder, without .lua (letters, digits, _)");
        lua_getfield(L, LUA_REGISTRYINDEX, "required");
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, LUA_REGISTRYINDEX, "required");
        }
        lua_getfield(L, -1, name.c_str());
        if (!lua_isnil(L, -1)) return 1;
        lua_pop(L, 1);
        std::string code;
        if (!ReadFile(Self(L)->dir_ + "\\" + name + ".lua", code)) luaL_error(L, "require: %s.lua isn't in the package", name.c_str());
        std::string chunk = "@" + name + ".lua";
        if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK) lua_error(L);
        lua_call(L, 0, 1);
        if (lua_isnil(L, -1)) {
            lua_pop(L, 1);
            lua_pushboolean(L, 1);
        }
        lua_pushvalue(L, -1);
        lua_setfield(L, -3, name.c_str());
        return 1;
    }

    static int OsTime(lua_State* L) { lua_pushinteger(L, NowUnix()); return 1; }
    static int OsClock(lua_State* L) { lua_pushnumber(L, (lua_Number)clock() / CLOCKS_PER_SEC); return 1; }
    static int Clock(lua_State* L) { lua_pushnumber(L, NowSec()); return 1; }

    // ------------------------------------------------------------ tracker

    static App& TheApp(lua_State* L) { return *Self(L)->app_; }

    static int TrackerT(lua_State* L) {
        std::string s = Self(L)->Translate(luaL_checkstring(L, 1));
        lua_pushlstring(L, s.data(), s.size());
        return 1;
    }

    static int Toast_(lua_State* L) { Toast(TheApp(L), luaL_checkstring(L, 1)); return 0; }

    // https:// pages, and Steam's own joinlobby / connect links
    static int OpenUrl_(lua_State* L) {
        std::string url = luaL_checkstring(L, 1);
        bool ok = !HttpsHost(url).empty() || url.rfind("steam://joinlobby/", 0) == 0 || url.rfind("steam://connect/", 0) == 0;
        for (char c : url) ok &= (unsigned char)c > 32 && c != '"' && c != '\\';
        if (!ok) luaL_argerror(L, 1, "only https:// pages and steam://joinlobby/ or steam://connect/ links");
        OpenUrl(url);
        return 0;
    }

    static std::string Key(lua_State* L) {
        std::string name = luaL_checkstring(L, 1);
        if (!SettingName(name)) luaL_argerror(L, 1, "a setting name is a-z, 0-9 and _ (not enabled / allowed)");
        return Self(L)->id_ + "." + name;
    }

    // tracker.get(name, default): the type of default decides what comes back
    static int Get(lua_State* L) {
        std::string key = Key(L);
        const Config& cfg = TheApp(L).cfg;
        bool has = cfg.features.count(key) > 0;
        switch (lua_type(L, 2)) {
            case LUA_TBOOLEAN: lua_pushboolean(L, cfg.GetBool(key, lua_toboolean(L, 2))); break;
            case LUA_TNUMBER: {
                if (!has) { lua_pushvalue(L, 2); break; }
                lua_pushstring(L, cfg.Get(key).c_str());
                if (!lua_stringtonumber(L, lua_tostring(L, -1))) lua_pushvalue(L, 2);
                break;
            }
            default:
                if (has) lua_pushstring(L, cfg.Get(key).c_str());
                else lua_pushvalue(L, 2);
        }
        return 1;
    }

    static int Set(lua_State* L) {
        std::string key = Key(L);
        App& a = TheApp(L);
        switch (lua_type(L, 2)) {
            case LUA_TBOOLEAN: a.cfg.SetBool(key, lua_toboolean(L, 2)); break;
            case LUA_TNUMBER: a.cfg.SetStr(key, lua_tostring(L, 2)); break;
            case LUA_TSTRING: {
                std::string v = lua_tostring(L, 2);
                if (v.size() > 4000 || v.find_first_of("\r\n") != std::string::npos)
                    luaL_argerror(L, 2, "one line, at most 4000 characters");
                a.cfg.SetStr(key, v);
                break;
            }
            case LUA_TNIL: a.cfg.features.erase(key); break;
            default: luaL_argerror(L, 2, "a boolean, number or string");
        }
        SaveConfigSoon(a);
        return 0;
    }

    static int HasSteamKey(lua_State* L) { lua_pushboolean(L, !TheApp(L).cfg.apiKey.empty()); return 1; }

    static void SetStr(lua_State* L, const char* k, const std::string& v) {
        lua_pushlstring(L, v.data(), v.size());
        lua_setfield(L, -2, k);
    }
    static void SetInt(lua_State* L, const char* k, int64_t v) {
        lua_pushinteger(L, v);
        lua_setfield(L, -2, k);
    }

    // The game you're in, from the console
    static int Game(lua_State* L) {
        const LobbyState& g = TheApp(L).lobby;
        lua_newtable(L);
        lua_pushboolean(L, g.inGame);
        lua_setfield(L, -2, "in_game");
        SetStr(L, "server_name", g.hostname);
        SetStr(L, "address", g.address);
        SetStr(L, "connect_address", g.connectAddress);
        SetStr(L, "map", g.map);
        SetInt(L, "players", (int64_t)g.players.size());
        SetInt(L, "updated", g.updated);
        SetInt(L, "started", g.inGame ? g.gameStart : 0);
        SetInt(L, "bots", g.bots);
        lua_pushboolean(L, TheApp(L).netcon.Connected());
        lua_setfield(L, -2, "console");
        return 1;
    }

    static int GameReady(lua_State* L) { lua_pushboolean(L, GameDataReady(TheApp(L))); return 1; }

    static void PushCampaign(lua_State* L, const Campaign& c) {
        lua_newtable(L);
        SetStr(L, "key", c.key);
        SetStr(L, "title", c.title);
        lua_pushboolean(L, c.official);
        lua_setfield(L, -2, "official");
        lua_createtable(L, (int)c.chapters.size(), 0);
        for (size_t i = 0; i < c.chapters.size(); ++i) {
            lua_newtable(L);
            SetStr(L, "map", c.chapters[i].map);
            SetStr(L, "name", c.chapters[i].name);
            lua_rawseti(L, -2, (lua_Integer)i + 1);
        }
        lua_setfield(L, -2, "chapters");
    }

    static int Campaigns(lua_State* L) {
        const App& a = TheApp(L);
        lua_newtable(L);
        if (!GameDataReady(a)) return 1;
        lua_Integer i = 1;
        for (const Campaign& c : a.gameData.Campaigns()) {
            PushCampaign(L, c);
            lua_rawseti(L, -2, i++);
        }
        return 1;
    }

    static int CampaignOf(lua_State* L) {
        const Campaign* c = FindCampaign(TheApp(L), luaL_checkstring(L, 1));
        if (c) PushCampaign(L, *c);
        else lua_pushnil(L);
        return 1;
    }

    static int CampaignTitle_(lua_State* L) {
        std::string s = CampaignTitle(TheApp(L), luaL_checkstring(L, 1));
        lua_pushlstring(L, s.data(), s.size());
        return 1;
    }

    static int FormatAgo_(lua_State* L) { lua_pushstring(L, FormatAgo(luaL_checkinteger(L, 1)).c_str()); return 1; }
    static int FormatDuration_(lua_State* L) { lua_pushstring(L, FormatDuration((int64_t)luaL_checknumber(L, 1)).c_str()); return 1; }
    static int Thousands(lua_State* L) { lua_pushstring(L, ThousandsText((int)luaL_checkinteger(L, 1)).c_str()); return 1; }

    // ------------------------------------------------------------ json

    static int JsonDecode(lua_State* L) {
        size_t n;
        const char* s = luaL_checklstring(L, 1, &n);
        json j = json::parse(s, s + n, nullptr, false);
        if (j.is_discarded()) {
            lua_pushnil(L);
            lua_pushstring(L, "not valid json");
            return 2;
        }
        PushJson(L, j, 0);
        return 1;
    }

    static int JsonEncode(lua_State* L) {
        std::string s = ToJson(L, 1, 0).dump(-1, ' ', false, json::error_handler_t::replace);
        lua_pushlstring(L, s.data(), s.size());
        return 1;
    }

    // ------------------------------------------------------------ discord

    DiscordPresence& Discord(lua_State* L) {
        if (discordId_.empty()) luaL_error(L, "discord: feature.ini needs  discord = <application id>");
        if (!discord_) discord_ = std::make_unique<DiscordPresence>(discordId_);
        return *discord_;
    }

    // A text Discord takes: 2 to 128 bytes, cut at a whole character. Shorter ones are left out.
    static bool DiscordText(const std::string& in, size_t max, std::string& out) {
        out = in;
        if (out.size() > max) {
            size_t n = max;
            while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) --n;
            out.resize(n);
        }
        return out.size() >= 2;
    }

    // An image: an art asset's name (Discord Developer Portal > Rich Presence) or an https:// picture
    static std::string DiscordImage(lua_State* L, const std::string& s) {
        bool asset = !s.empty() && s.size() <= 128;
        for (char c : s) asset &= (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!asset && (HttpsHost(s).empty() || s.size() > 256))
            luaL_error(L, "discord.set: an image is an art asset's name (a-z, 0-9, _ -) or an https:// address");
        return s;
    }

    // discord.set{details, state, start_time, end_time, large_image, large_text, small_image, small_text,
    //             party_size, party_max, buttons = {{label, url}, ...}}
    static int DiscordSet(lua_State* L) {
        LuaFeature* f = Self(L);
        DiscordPresence& d = f->Discord(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        json activity = json::object(), assets = json::object();
        lua_Integer partySize = 0, partyMax = 0;
        lua_pushnil(L);
        while (lua_next(L, 1)) {
            std::string k = lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : "?";
            int t = lua_type(L, -1);
            std::string text;
            auto str = [&]() -> std::string {
                if (t != LUA_TSTRING) luaL_error(L, "discord.set: %s is text", k.c_str());
                return lua_tostring(L, -1);
            };
            auto num = [&]() -> lua_Integer {
                if (!lua_isinteger(L, -1)) luaL_error(L, "discord.set: %s is a whole number", k.c_str());
                return lua_tointeger(L, -1);
            };
            if (k == "details" || k == "state") {
                if (DiscordText(str(), 128, text)) activity[k] = text;
            } else if (k == "large_text" || k == "small_text") {
                if (DiscordText(str(), 128, text)) assets[k] = text;
            } else if (k == "large_image" || k == "small_image") {
                assets[k] = DiscordImage(L, str());
            } else if (k == "start_time" || k == "end_time") {
                lua_Integer v = num();   // unix seconds; Discord wants milliseconds
                if (v > 0) activity["timestamps"][k == "start_time" ? "start" : "end"] = (int64_t)v * 1000;
            } else if (k == "party_size") {
                partySize = num();
            } else if (k == "party_max") {
                partyMax = num();
            } else if (k == "buttons") {
                if (t != LUA_TTABLE) luaL_error(L, "discord.set: buttons is a list of {label, url}");
                json buttons = json::array();
                lua_Integer n = luaL_len(L, -1);
                if (n > 2) luaL_error(L, "discord.set: at most 2 buttons");
                for (lua_Integer i = 1; i <= n; ++i) {
                    lua_geti(L, -1, i);
                    if (!lua_istable(L, -1)) luaL_error(L, "discord.set: a button is {label, url}");
                    lua_getfield(L, -1, "label");
                    lua_getfield(L, -2, "url");
                    std::string label = lua_isstring(L, -2) ? lua_tostring(L, -2) : "";
                    std::string url = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
                    lua_pop(L, 3);
                    if (label.empty()) luaL_error(L, "discord.set: a button needs a label");
                    DiscordText(label, 32, label);
                    if (HttpsHost(url).empty() || url.size() > 512) luaL_error(L, "discord.set: a button's url is an https:// address");
                    buttons.push_back({{"label", label}, {"url", url}});
                }
                if (!buttons.empty()) activity["buttons"] = buttons;
            } else {
                luaL_error(L, "discord.set: there is no %s", k.c_str());
            }
            lua_pop(L, 1);
        }
        if (!assets.empty()) activity["assets"] = assets;
        if (partySize > 0 && partyMax >= partySize && partyMax <= 1000)
            activity["party"] = {{"id", f->id_ + "-party"}, {"size", {partySize, partyMax}}};
        if (activity.empty()) luaL_error(L, "discord.set: nothing to show (details and state need 2 characters or more)");
        d.Set(activity.dump());
        return 0;
    }

    static int DiscordClear(lua_State* L) {
        Self(L)->Discord(L).Set("");
        return 0;
    }

    // "connected", "not_running" (no Discord app), "refused" (wrong application id), "connecting" or
    // "idle" (nothing shown), and a message: why Discord refused or what it didn't like
    static int DiscordStatus_(lua_State* L) {
        std::string msg;
        DiscordPresence::Status s = Self(L)->Discord(L).GetStatus(&msg);
        const char* names[] = {"idle", "connecting", "not_running", "connected", "refused"};
        lua_pushstring(L, names[(int)s]);
        lua_pushlstring(L, msg.data(), msg.size());
        return 2;
    }

    // ------------------------------------------------------------ background work

    // The callback at index i, kept in the registry until its answer comes
    static int Callback(lua_State* L, int i) {
        luaL_checktype(L, i, LUA_TFUNCTION);
        lua_pushvalue(L, i);
        return luaL_ref(L, LUA_REGISTRYINDEX);
    }

    void StartRequest(lua_State* L) {
        if (inbox_->requests >= kMaxRequests) luaL_error(L, "too many requests at once (at most %d)", kMaxRequests);
        ++inbox_->requests;
    }

    // http.get(url, function(status, body) ... end): status nil and body the reason when it didn't work
    static int HttpGet_(lua_State* L) {
        LuaFeature* f = Self(L);
        std::string url = luaL_checkstring(L, 1);
        std::string host = HttpsHost(url);
        if (host.empty()) luaL_argerror(L, 1, "an https:// address");
        if (std::find(f->network_.begin(), f->network_.end(), host) == f->network_.end())
            luaL_error(L, "http: %s isn't in feature.ini's network list", host.c_str());
        bool needsKey = url.find("{steam_key}") != std::string::npos;
        if (needsKey && host != "api.steampowered.com") luaL_error(L, "http: {steam_key} goes only to api.steampowered.com");
        int ref = Callback(L, 2);
        auto inbox = f->inbox_;
        const std::string& key = f->app_->cfg.apiKey;
        if (needsKey && key.empty()) {
            inbox->Post([ref](lua_State* L) { CallRef(L, ref, false, [](lua_State* L) {
                lua_pushnil(L);
                lua_pushstring(L, "no Steam API key (Settings > Steam)");
                return 2;
            }); });
            return 0;
        }
        if (needsKey) {
            std::string k = UrlEscape(key);
            size_t p;
            while ((p = url.find("{steam_key}")) != std::string::npos) url.replace(p, 11, k);
        }
        f->StartRequest(L);
        std::thread([inbox, ref, url] {
            std::string body;
            unsigned long status = 0;
            bool ok = HttpGet(url, body, status);
            --inbox->requests;
            inbox->Post([=](lua_State* L) { CallRef(L, ref, false, [&](lua_State* L) {
                if (!ok) {
                    lua_pushnil(L);
                    lua_pushstring(L, "couldn't connect");
                    return 2;
                }
                lua_pushinteger(L, (lua_Integer)status);
                lua_pushlstring(L, body.data(), body.size());
                return 2;
            }); });
        }).detach();
        return 0;
    }

    void NeedServers(lua_State* L) {
        if (!servers_) luaL_error(L, "servers: feature.ini needs  servers = yes");
    }

    // servers.info({"ip:port", ...}, function(found) ... end): found["ip:port"] = {name, map, players, ping}.
    // Anything that isn't an "ip:port" address is skipped.
    static int ServersInfo(lua_State* L) {
        LuaFeature* f = Self(L);
        f->NeedServers(L);
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_Integer n = luaL_len(L, 1);
        if (n > 5000) luaL_argerror(L, 1, "at most 5000 servers at once");
        std::vector<std::string> addrs;
        for (lua_Integer i = 1; i <= n; ++i) {
            lua_geti(L, 1, i);
            const char* s = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : nullptr;
            if (s && IsServerAddress(s)) addrs.push_back(s);
            lua_pop(L, 1);
        }
        int ref = Callback(L, 2);
        f->StartRequest(L);
        auto inbox = f->inbox_;
        std::thread([inbox, ref, addrs] {
            std::map<std::string, ServerInfo> found = QueryServers(addrs, 2000);
            --inbox->requests;
            inbox->Post([=](lua_State* L) { CallRef(L, ref, false, [&](lua_State* L) {
                lua_newtable(L);
                for (const auto& [addr, s] : found) {
                    lua_newtable(L);
                    SetStr(L, "name", s.name);
                    SetStr(L, "map", s.map);
                    SetInt(L, "players", s.players);
                    SetInt(L, "ping", s.ping);
                    lua_setfield(L, -2, addr.c_str());
                }
                return 1;
            }); });
        }).detach();
        return 0;
    }

    // servers.players("ip:port", function(players) ... end): players nil if the server didn't list them,
    // else {{name, score, seconds}, ...}
    static int ServersPlayers(lua_State* L) {
        LuaFeature* f = Self(L);
        f->NeedServers(L);
        std::string addr = luaL_checkstring(L, 1);
        if (!IsServerAddress(addr)) luaL_argerror(L, 1, "an \"ip:port\" address");
        int ref = Callback(L, 2);
        f->StartRequest(L);
        auto inbox = f->inbox_;
        std::thread([inbox, ref, addr] {
            std::vector<ServerPlayer> players;
            bool ok = QueryPlayers(addr, players);
            --inbox->requests;
            inbox->Post([=](lua_State* L) { CallRef(L, ref, false, [&](lua_State* L) {
                if (!ok) {
                    lua_pushnil(L);
                    return 1;
                }
                lua_createtable(L, (int)players.size(), 0);
                for (size_t i = 0; i < players.size(); ++i) {
                    lua_newtable(L);
                    SetStr(L, "name", players[i].name);
                    SetInt(L, "score", players[i].score);
                    lua_pushnumber(L, players[i].seconds);
                    lua_setfield(L, -2, "seconds");
                    lua_rawseti(L, -2, (lua_Integer)i + 1);
                }
                return 1;
            }); });
        }).detach();
        return 0;
    }

    struct Running {
        std::unique_ptr<ChildProcess> process;
        int lineRef = LUA_NOREF, exitRef = LUA_NOREF;
    };

    // id = program.start(name, {args}, function(line) ... end, function(exit_code) ... end)
    // name: a program feature.ini lists, unchanged since you allowed it. In args, {game_bin} is the game's
    // bin folder and {tracker_pid} the tracker's process id. Returns nil and the reason if it can't start.
    static int ProgramStart(lua_State* L) {
        LuaFeature* f = Self(L);
        std::string name = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TTABLE);
        luaL_checktype(L, 3, LUA_TFUNCTION);
        if (!lua_isnoneornil(L, 4)) luaL_checktype(L, 4, LUA_TFUNCTION);
        std::string listed;
        for (const std::string& p : f->programNames_)
            if (ToLowerAscii(p) == ToLowerAscii(name)) listed = p;
        if (listed.empty()) luaL_error(L, "program: %s isn't in feature.ini's programs list", name.c_str());
        if (f->programs_.size() >= (size_t)kMaxPrograms) luaL_error(L, "program: at most %d running at once", kMaxPrograms);

        auto fail = [&](const char* why) {
            lua_pushnil(L);
            lua_pushstring(L, why);
            return 2;
        };
        // Allowed as it is now: the same file you said yes to
        std::string allowed = f->app_->cfg.Get(f->id_ + ".allowed");
        std::string path = f->dir_ + "\\" + listed;
        if (("," + allowed + ",").find("," + listed + ":" + FileSha256(path) + ",") == std::string::npos)
            return fail("this program changed since you allowed it: turn the feature off and on again");

        std::vector<std::string> args;
        lua_Integer n = luaL_len(L, 2);
        for (lua_Integer i = 1; i <= n && i <= 32; ++i) {
            lua_geti(L, 2, i);
            std::string a = luaL_tolstring(L, -1, nullptr);
            lua_pop(L, 2);
            if (a == "{game_bin}") {
                a = GameBinDir(*f->app_);
                if (a.empty()) return fail("game folder not found (Settings > Game files)");
            } else if (a == "{tracker_pid}") {
                a = std::to_string(GetCurrentProcessId());
            }
            if (a.find('"') != std::string::npos || a.size() > 1000) luaL_error(L, "program: an argument can't have \"");
            args.push_back(a);
        }

        Running r;
        r.process = std::make_unique<ChildProcess>();
        r.lineRef = Callback(L, 3);
        if (!lua_isnoneornil(L, 4)) r.exitRef = Callback(L, 4);
        int id = ++f->nextProgram_;
        auto inbox = f->inbox_;
        int lineRef = r.lineRef, exitRef = r.exitRef;
        bool started = r.process->Start(
            path, args,
            [inbox, lineRef](const std::string& line) {
                inbox->Post([=](lua_State* L) { CallRef(L, lineRef, true, [&](lua_State* L) {
                    lua_pushlstring(L, line.data(), line.size());
                    return 1;
                }); });
            },
            [inbox, id](int code) {
                inbox->Post([=](lua_State* L) { Self(L)->ProgramEnded(L, id, code); });
            });
        if (!started) {
            luaL_unref(L, LUA_REGISTRYINDEX, r.lineRef);
            if (r.exitRef != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, r.exitRef);
            return fail("couldn't start the program");
        }
        f->programs_[id] = std::move(r);
        lua_pushinteger(L, id);
        return 1;
    }

    void ProgramEnded(lua_State* L, int id, int code) {
        auto it = programs_.find(id);
        if (it == programs_.end()) return;
        int exitRef = it->second.exitRef;
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.lineRef);
        it->second.process->Kill();   // only joins its reader now
        programs_.erase(it);
        if (exitRef != LUA_NOREF) CallRef(L, exitRef, false, [&](lua_State* L) {
            lua_pushinteger(L, code);
            return 1;
        });
    }

    static int ProgramStop(lua_State* L) {
        LuaFeature* f = Self(L);
        int id = (int)luaL_checkinteger(L, 1);
        auto it = f->programs_.find(id);
        if (it == f->programs_.end()) return 0;
        it->second.process->Kill();
        luaL_unref(L, LUA_REGISTRYINDEX, it->second.lineRef);
        if (it->second.exitRef != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, it->second.exitRef);
        f->programs_.erase(it);
        return 0;
    }

    // ------------------------------------------------------------ state

    std::string id_, dir_;
    std::vector<std::string> network_;
    bool servers_ = false;
    std::string discordId_;
    std::vector<std::string> programNames_;
    std::unique_ptr<DiscordPresence> discord_;

    App* app_ = nullptr;
    lua_State* L_ = nullptr;
    size_t mem_ = 0;
    double deadline_ = 0;
    int calls_ = 0;           // protected calls in progress (callbacks can't close the state under them)
    bool failed_ = false;
    int featureRef_ = LUA_NOREF;
    std::shared_ptr<Inbox> inbox_;
    std::map<int, Running> programs_;
    int nextProgram_ = 0;
    std::string tab_;
    std::string error_;
    std::deque<std::string> log_;
    std::unordered_map<std::string, std::string> strings_;
    int stringsGeneration_ = -1;
};

} // namespace

std::shared_ptr<Feature> MakeLuaFeature(const FeatureInfo& info) { return std::make_shared<LuaFeature>(info); }
