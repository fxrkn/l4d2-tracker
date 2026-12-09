#include "browser.h"
#include "steam.h"
#include "util.h"

#include <windows.h>
#include <sstream>
#include <unordered_map>

#include "json.hpp"
using json = nlohmann::json;

LobbyBrowser::~LobbyBrowser() {
    if (thread_.joinable()) thread_.join();
}

int64_t LobbyBrowser::UpdatedAt() {
    std::lock_guard<std::mutex> lk(mu_);
    return updatedAt_;
}

std::string LobbyBrowser::Error() {
    std::lock_guard<std::mutex> lk(mu_);
    return error_;
}

int LobbyBrowser::ActivePlayers() {
    std::lock_guard<std::mutex> lk(mu_);
    return activePlayers_;
}

std::vector<LobbyInfo> LobbyBrowser::Lobbies() {
    std::lock_guard<std::mutex> lk(mu_);
    return lobbies_;
}

void LobbyBrowser::Refresh(const std::string& helperExe, const std::string& gameBinDir, int distance) {
    if (busy_) return;
    if (thread_.joinable()) thread_.join();
    busy_ = true;
    thread_ = std::thread(&LobbyBrowser::Run, this, helperExe, gameBinDir, distance);
}

// Runs the helper, returns its stdout; stderr goes to `err`.
static bool RunHelper(const std::string& exe, const std::string& args, std::string& out, std::string& err, DWORD& code) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE outRead, outWrite, errRead, errWrite;
    if (!CreatePipe(&outRead, &outWrite, &sa, 0)) return false;
    if (!CreatePipe(&errRead, &errWrite, &sa, 0)) { CloseHandle(outRead); CloseHandle(outWrite); return false; }
    SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(errRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = outWrite;
    si.hStdError = errWrite;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + Widen(exe) + L"\" " + Widen(args);
    BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outWrite);
    CloseHandle(errWrite);
    if (!ok) { CloseHandle(outRead); CloseHandle(errRead); return false; }

    // stderr is a few lines at most, so reading stdout to the end first can't block the helper.
    char buf[16384];
    DWORD n;
    while (ReadFile(outRead, buf, sizeof(buf), &n, nullptr) && n) out.append(buf, n);
    while (ReadFile(errRead, buf, sizeof(buf), &n, nullptr) && n) err.append(buf, n);
    WaitForSingleObject(pi.hProcess, 30000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(outRead);
    CloseHandle(errRead);
    return true;
}

static std::string Lower(std::string s) { return ToLowerAscii(std::move(s)); }

LobbyInfo ParseLobby(const json& j) {
    LobbyInfo l;
    l.id = std::stoull(j.value("lobby", std::string("0")));
    l.members = j.value("members", 0);
    l.limit = j.value("limit", 0);
    const json& d = j.contains("data") ? j["data"] : json::object();
    // Lobby keys keep the case the game wrote them in, and that varies ("game:mode" next to "Game:campaign")
    std::unordered_map<std::string, std::string> data;
    for (auto it = d.begin(); it != d.end(); ++it)
        if (it.value().is_string()) data[Lower(it.key())] = it.value().get<std::string>();
    auto get = [&](const char* k) {
        auto it = data.find(Lower(k));
        return it != data.end() ? it->second : std::string();
    };
    l.access = Lower(get("System:access"));
    l.server = Lower(get("Options:server"));
    l.state = Lower(get("Game:state"));
    l.mode = Lower(get("Game:mode"));
    l.difficulty = Lower(get("Game:difficulty"));
    l.campaign = get("Game:campaign");
    l.displayTitle = get("Game:MissionInfo:DisplayTitle");
    l.chapter = atoi(get("Game:chapter").c_str());
    l.addon = get("Game:MissionInfo:addon") == "1";
    l.addonAuthor = get("Game:DownloadInfo:Author");
    l.workshopId = get("Game:DownloadInfo:workshopid");
    if (l.workshopId.empty() || l.workshopId == "0") l.workshopId = get("Game:MissionInfo:workshopid");
    // It goes into a link that opens in the browser: only a real (all digits) workshop id
    if (l.workshopId == "0" || l.workshopId.find_first_not_of("0123456789") != std::string::npos) l.workshopId.clear();
    // Members:numPlayers is the game's own count (members can include people still loading)
    int numPlayers = atoi(get("Members:numPlayers").c_str());
    int numSlots = atoi(get("Members:numSlots").c_str());
    if (numPlayers > 0) l.members = numPlayers;
    if (numSlots > 0) l.limit = numSlots;

    std::string ip = get("__gameserverIP");
    for (auto it = d.begin(); it != d.end(); ++it)
        if (it.key().rfind("SOTB:", 0) == 0) l.gateway = true;
    if (!ip.empty()) {
        l.gateway = true;
        uint32_t v = (uint32_t)strtoul(ip.c_str(), nullptr, 10);
        char addr[64];
        snprintf(addr, sizeof(addr), "%u.%u.%u.%u:%s", v >> 24, (v >> 16) & 255, (v >> 8) & 255, v & 255,
                 get("__gameserverPort").c_str());
        l.gatewayAddress = addr;
    }
    return l;
}

bool ParseLobbyLine(const std::string& line, LobbyInfo& out) {
    if (line.empty() || line[0] != '{') return false;
    try {
        out = ParseLobby(json::parse(line));
        return true;
    } catch (...) {
        return false;
    }
}

void LobbyBrowser::Run(std::string helperExe, std::string gameBinDir, int distance) {
    std::string out, err, error;
    DWORD code = 1;
    std::vector<LobbyInfo> lobbies;
    if (GetFileAttributesW(Widen(helperExe).c_str()) == INVALID_FILE_ATTRIBUTES) {
        error = "l4d2-lobbies.exe is missing next to the tracker (run build.bat).";
    } else if (gameBinDir.empty()) {
        error = "Game folder not found (Settings > Game files).";
    } else if (!RunHelper(helperExe, "\"" + gameBinDir + "\" " + std::to_string(distance), out, err, code)) {
        error = "Couldn't start l4d2-lobbies.exe.";
    } else {
        std::istringstream lines(out);
        std::string line;
        while (std::getline(lines, line)) {
            if (line.empty() || line[0] != '{') continue;   // Steam prints a few notes of its own
            try {
                LobbyInfo l = ParseLobby(json::parse(line));
                if (l.access == "public") lobbies.push_back(std::move(l));   // the odd stale private one
            } catch (...) {
            }
        }
        if (code != 0) {
            // Last line of stderr is the helper's own message
            std::string msg = Trim(err);
            size_t nl = msg.find_last_of('\n');
            error = Trim(nl == std::string::npos ? msg : msg.substr(nl + 1));
            if (error.empty()) error = "The lobby search failed.";
        }
    }
    // Everyone playing L4D2 right now: a public number, no key needed
    int active = -1;
    {
        std::string body;
        unsigned long status = 0;
        if (HttpGet("https://api.steampowered.com/ISteamUserStats/GetNumberOfCurrentPlayers/v1/?appid=550", body, status) &&
            status == 200) {
            json j = json::parse(body, nullptr, false);
            if (!j.is_discarded() && j.contains("response") && j["response"].value("result", 0) == 1)
                active = j["response"].value("player_count", -1);
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        error_ = error;
        if (active >= 0) activePlayers_ = active;
        if (code == 0) {
            lobbies_ = std::move(lobbies);
            updatedAt_ = NowUnix();
        }
    }
    busy_ = false;
}
