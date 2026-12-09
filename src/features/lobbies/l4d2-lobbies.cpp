// l4d2-lobbies.exe: lists the public Left 4 Dead 2 lobbies, the same search the game's own "find a game" uses.
//
// 32-bit, because it loads the game's own (32-bit) bin\steam_api.dll; nothing is shipped with the tracker.
// It only reads: it never joins or creates a lobby, and touches neither the game process nor its memory.
// While it runs (a few seconds) Steam sees it as Left 4 Dead 2.
//
//   l4d2-lobbies.exe <game bin folder> [distance 0 close, 1 default, 2 far, 3 worldwide]
//   l4d2-lobbies.exe <game bin folder> watch <lobby id> <tracker pid>
//     Re-reads that one lobby's data every 10 s until the tracker exits (at most 15 minutes).
// Output (stdout, UTF-8): one JSON object per lobby, one per line. Errors: a message on stderr, exit code 1.
// Steam returns at most 50 lobbies per search, so it searches several times (per mode, campaign, server type).

#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

typedef bool(__cdecl* Init_t)();
typedef void(__cdecl* Void_t)();
typedef void*(__cdecl* GetIface_t)();
typedef uint64_t(__cdecl* RequestLobbyList_t)(void*);
typedef void(__cdecl* IntFilter_t)(void*, int);
typedef void(__cdecl* StringFilter_t)(void*, const char*, const char*, int);
typedef uint64_t(__cdecl* GetLobbyByIndex_t)(void*, int);
typedef int(__cdecl* LobbyInt_t)(void*, uint64_t);
typedef bool(__cdecl* GetLobbyDataByIndex_t)(void*, uint64_t, int, char*, int, char*, int);
typedef bool(__cdecl* IsAPICallCompleted_t)(void*, uint64_t, bool*);
typedef bool(__cdecl* GetAPICallResult_t)(void*, uint64_t, void*, int, int, bool*);
typedef bool(__cdecl* RequestLobbyData_t)(void*, uint64_t);

static const int kLobbyMatchList = 510;   // LobbyMatchList_t callback id

// Length of a valid UTF-8 sequence at s, 0 if invalid.
static int Utf8Len(const unsigned char* s) {
    int len = s[0] >= 0xC2 && s[0] <= 0xDF ? 2 : s[0] >= 0xE0 && s[0] <= 0xEF ? 3 : s[0] >= 0xF0 && s[0] <= 0xF4 ? 4 : 0;
    for (int k = 1; k < len; ++k)
        if ((s[k] & 0xC0) != 0x80) return 0;
    return len;
}

// JSON string; bytes that aren't valid UTF-8 (some lobbies have them) become '?'.
static std::string Json(const char* str) {
    const unsigned char* s = (const unsigned char*)str;
    std::string out = "\"";
    while (*s) {
        unsigned char c = *s;
        if (c >= 0x80) {
            int len = Utf8Len(s);
            if (len) out.append((const char*)s, len), s += len;
            else out += '?', ++s;
            continue;
        }
        if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
        else out += (char)c;
        ++s;
    }
    return out + "\"";
}

static bool Wanted(const char* key) {
    // The mission / mode info repeats the game files; keep only what the list shows.
    if (strncmp(key, "Game:MissionInfo:", 17) == 0)
        return !strcmp(key + 17, "DisplayTitle") || !strcmp(key + 17, "addon") || !strcmp(key + 17, "workshopid");
    return strncmp(key, "Game:ModeInfo:", 14) != 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: l4d2-lobbies <game bin folder> [distance]\n"); return 1; }
    int distance = argc > 2 ? atoi(argv[2]) : 1;
    SetEnvironmentVariableA("SteamAppId", "550");
    SetEnvironmentVariableA("SteamGameId", "550");
    SetDllDirectoryA(argv[1]);
    HMODULE h = LoadLibraryA((std::string(argv[1]) + "\\steam_api.dll").c_str());
    if (!h) { fprintf(stderr, "Can't load steam_api.dll from the game folder.\n"); return 1; }
#define F(T, n) T n = (T)GetProcAddress(h, "SteamAPI_" #n); \
    if (!n) { fprintf(stderr, "The game's steam_api.dll is too old (no %s).\n", #n); return 1; }
    F(Init_t, Init);
    F(Void_t, Shutdown);
    F(Void_t, RunCallbacks);
    F(GetIface_t, SteamMatchmaking_v009);
    F(GetIface_t, SteamUtils_v010);
    F(RequestLobbyList_t, ISteamMatchmaking_RequestLobbyList);
    F(IntFilter_t, ISteamMatchmaking_AddRequestLobbyListDistanceFilter);
    F(IntFilter_t, ISteamMatchmaking_AddRequestLobbyListResultCountFilter);
    F(StringFilter_t, ISteamMatchmaking_AddRequestLobbyListStringFilter);
    F(GetLobbyByIndex_t, ISteamMatchmaking_GetLobbyByIndex);
    F(LobbyInt_t, ISteamMatchmaking_GetLobbyDataCount);
    F(LobbyInt_t, ISteamMatchmaking_GetNumLobbyMembers);
    F(LobbyInt_t, ISteamMatchmaking_GetLobbyMemberLimit);
    F(GetLobbyDataByIndex_t, ISteamMatchmaking_GetLobbyDataByIndex);
    F(IsAPICallCompleted_t, ISteamUtils_IsAPICallCompleted);
    F(GetAPICallResult_t, ISteamUtils_GetAPICallResult);
    F(RequestLobbyData_t, ISteamMatchmaking_RequestLobbyData);

    if (!Init()) { fprintf(stderr, "Steam isn't running (or doesn't own Left 4 Dead 2).\n"); return 1; }
    void* mm = SteamMatchmaking_v009();
    void* ut = SteamUtils_v010();
    if (!mm || !ut) { fprintf(stderr, "Steam matchmaking isn't available.\n"); Shutdown(); return 1; }

    auto PrintLobby = [&](uint64_t lobby) {
        std::string line = "{\"lobby\":\"" + std::to_string(lobby) + "\",\"members\":" +
                           std::to_string(ISteamMatchmaking_GetNumLobbyMembers(mm, lobby)) + ",\"limit\":" +
                           std::to_string(ISteamMatchmaking_GetLobbyMemberLimit(mm, lobby)) + ",\"data\":{";
        int n = ISteamMatchmaking_GetLobbyDataCount(mm, lobby);
        bool first = true;
        for (int k = 0; k < n; ++k) {
            char key[256], val[4096];
            if (!ISteamMatchmaking_GetLobbyDataByIndex(mm, lobby, k, key, sizeof(key), val, sizeof(val))) continue;
            if (!Wanted(key)) continue;
            if (!first) line += ',';
            first = false;
            line += Json(key) + ":" + Json(val);
        }
        line += "}}\n";
        fwrite(line.data(), 1, line.size(), stdout);
        fflush(stdout);
    };

    // Watch mode: the same lobby again and again. Reading a lobby's data doesn't join it.
    if (argc > 4 && !strcmp(argv[2], "watch")) {
        uint64_t lobby = _strtoui64(argv[3], nullptr, 10);
        HANDLE tracker = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)atoi(argv[4]));
        ULONGLONG until = GetTickCount64() + 15 * 60 * 1000;
        while (lobby && GetTickCount64() < until && (!tracker || WaitForSingleObject(tracker, 0) == WAIT_TIMEOUT)) {
            ISteamMatchmaking_RequestLobbyData(mm, lobby);
            for (int i = 0; i < 80; ++i) { RunCallbacks(); Sleep(25); }   // the answer comes in a second or two
            PrintLobby(lobby);
            for (int i = 0; i < 320; ++i) { RunCallbacks(); Sleep(25); }
        }
        if (tracker) CloseHandle(tracker);
        Shutdown();
        return 0;
    }

    // Search everything; a search that hits the 50-lobby limit is split into narrower ones
    // (by mode, then by campaign). One that returns fewer than 50 is complete.
    typedef std::vector<std::pair<std::string, std::string>> Filters;
    std::vector<Filters> queue = {{}};
    std::set<uint64_t> seen;
    int okSearches = 0;
    ULONGLONG start = GetTickCount64();
    while (!queue.empty() && GetTickCount64() - start < 15000) {   // worldwide has thousands: stop after 15 s
        Filters filters = queue.front();
        queue.erase(queue.begin());
        ISteamMatchmaking_AddRequestLobbyListDistanceFilter(mm, distance);
        ISteamMatchmaking_AddRequestLobbyListResultCountFilter(mm, 50);
        for (const auto& [k, v] : filters) ISteamMatchmaking_AddRequestLobbyListStringFilter(mm, k.c_str(), v.c_str(), 0);
        uint64_t call = ISteamMatchmaking_RequestLobbyList(mm);
        bool failed = false;
        for (int waited = 0; !ISteamUtils_IsAPICallCompleted(ut, call, &failed) && waited < 10000; waited += 25) {
            RunCallbacks();
            Sleep(25);
        }
        uint32_t matching = 0;
        if (!ISteamUtils_GetAPICallResult(ut, call, &matching, sizeof(matching), kLobbyMatchList, &failed) || failed)
            continue;
        ++okSearches;
        if (matching >= 50) {
            if (filters.empty()) {
                for (const char* mode : {"coop", "realism", "versus", "survival", "scavenge"})
                    queue.push_back({{"Game:mode", mode}});
                queue.push_back({{"Options:server", "dedicated"}});   // mutations and the like
                queue.push_back({{"Options:server", "listen"}});
            } else if (filters.size() == 1 && filters[0].first == "Game:mode") {
                for (int c = 1; c <= 14; ++c)
                    queue.push_back({filters[0], {"Game:campaign", "L4D2C" + std::to_string(c)}});
            } else if (filters.size() == 2 && filters[1].first == "Game:campaign") {
                for (const char* d : {"Easy", "Normal", "Hard", "Impossible"})
                    queue.push_back({filters[0], filters[1], {"Game:difficulty", d}});
            }
        }
        for (uint32_t i = 0; i < matching; ++i) {
            uint64_t lobby = ISteamMatchmaking_GetLobbyByIndex(mm, (int)i);
            if (!lobby || !seen.insert(lobby).second) continue;
            PrintLobby(lobby);
        }
    }
    fflush(stdout);
    Shutdown();
    if (!okSearches) { fprintf(stderr, "Steam didn't answer the lobby search.\n"); return 1; }
    return 0;
}
