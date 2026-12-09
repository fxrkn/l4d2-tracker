#include "serverfind.h"
#include "steam.h"
#include "util.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <set>

#include "json.hpp"
using json = nlohmann::json;

namespace {

const int kRoundSeconds = 30;
const int kMaxMinutes = 15;
const size_t kShownServers = 4;   // candidates whose players are listed while it's still unsure

// ---------------------------------------------------------------- A2S (Source server queries over UDP)

bool ParseAddr(const std::string& addr, sockaddr_in& out) {
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos) return false;
    memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_port = htons((u_short)atoi(addr.c_str() + colon + 1));
    return inet_pton(AF_INET, addr.substr(0, colon).c_str(), &out.sin_addr) == 1;
}

std::string AddrText(const sockaddr_in& a) {
    char ip[32] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    uint8_t Byte() { if (p >= end) { ok = false; return 0; } return *p++; }
    std::string Str() {
        const uint8_t* s = p;
        while (p < end && *p) ++p;
        if (p >= end) { ok = false; return {}; }
        return std::string((const char*)s, (const char*)p++);
    }
    int32_t Int() { int32_t v = 0; if (end - p < 4) { ok = false; return 0; } memcpy(&v, p, 4); p += 4; return v; }
    float Float() { float v = 0; if (end - p < 4) { ok = false; return 0; } memcpy(&v, p, 4); p += 4; return v; }
    void Skip(int n) { if (end - p < n) { ok = false; p = end; } else p += n; }
};

struct LiveInfo {
    std::string name, map;
    int players = 0;
    int ping = 0;
};

const uint8_t kInfoRequest[] = {0xFF, 0xFF, 0xFF, 0xFF, 'T', 'S', 'o', 'u', 'r', 'c', 'e', ' ', 'E', 'n', 'g', 'i', 'n',
                                'e', ' ', 'Q', 'u', 'e', 'r', 'y', 0};

// A2S_INFO to many servers at once: one socket, everything sent, replies collected for `timeoutMs`.
std::map<std::string, LiveInfo> QueryInfoMany(const std::vector<std::string>& addrs, int timeoutMs) {
    std::map<std::string, LiveInfo> out;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return out;
    std::map<std::string, std::chrono::steady_clock::time_point> sentAt;
    for (const std::string& a : addrs) {
        sockaddr_in to;
        if (!ParseAddr(a, to)) continue;
        sendto(s, (const char*)kInfoRequest, sizeof(kInfoRequest), 0, (sockaddr*)&to, sizeof(to));
        sentAt[AddrText(to)] = std::chrono::steady_clock::now();
    }
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    uint8_t buf[2048];
    while (out.size() < sentAt.size()) {
        auto left = std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now());
        if (left.count() <= 0) break;
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(s, &fds);
        timeval tv{(long)(left.count() / 1000000), (long)(left.count() % 1000000)};
        if (select(0, &fds, nullptr, nullptr, &tv) <= 0) break;
        sockaddr_in from;
        int fromLen = sizeof(from);
        int n = recvfrom(s, (char*)buf, sizeof(buf), 0, (sockaddr*)&from, &fromLen);
        if (n < 5 || memcmp(buf, "\xFF\xFF\xFF\xFF", 4) != 0) continue;
        std::string key = AddrText(from);
        auto sent = sentAt.find(key);
        if (sent == sentAt.end()) continue;
        if (buf[4] == 'A' && n >= 9) {   // challenge: ask again with it
            uint8_t req[sizeof(kInfoRequest) + 4];
            memcpy(req, kInfoRequest, sizeof(kInfoRequest));
            memcpy(req + sizeof(kInfoRequest), buf + 5, 4);
            sendto(s, (const char*)req, sizeof(req), 0, (sockaddr*)&from, sizeof(from));
            continue;
        }
        if (buf[4] != 'I') continue;
        Reader r{buf + 5, buf + n};
        r.Byte();   // protocol
        LiveInfo info;
        info.name = r.Str();
        info.map = r.Str();
        r.Str();    // folder
        r.Str();    // game
        r.Skip(2);  // app id
        info.players = r.Byte();
        if (!r.ok) continue;
        info.ping = (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                               sent->second).count();
        out[key] = info;
    }
    closesocket(s);
    return out;
}

// One A2S request to one server, with the challenge round and split replies put back together.
bool QueryOne(const std::string& addr, uint8_t type, std::vector<uint8_t>& reply) {
    sockaddr_in to;
    if (!ParseAddr(addr, to)) return false;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    DWORD timeout = 1500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    uint8_t req[9] = {0xFF, 0xFF, 0xFF, 0xFF, type, 0xFF, 0xFF, 0xFF, 0xFF};
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
        sendto(s, (const char*)req, sizeof(req), 0, (sockaddr*)&to, sizeof(to));
        std::map<int, std::vector<uint8_t>> parts;
        int total = 1;
        uint8_t buf[2048];
        while ((int)parts.size() < total) {
            int n = recv(s, (char*)buf, sizeof(buf), 0);
            if (n < 5) break;
            if (buf[0] == 0xFE && n >= 12) {   // split: id(4) total(1) number(1) size(2), then the data
                total = buf[8];
                parts[buf[9]] = std::vector<uint8_t>(buf + 12, buf + n);
            } else {
                parts[0] = std::vector<uint8_t>(buf, buf + n);
                total = 1;
            }
        }
        if (parts.empty() || (int)parts.size() < total) break;
        reply.clear();
        for (auto& [i, part] : parts) reply.insert(reply.end(), part.begin(), part.end());
        if (reply.size() >= 9 && reply[4] == 'A') {   // challenge
            memcpy(req + 5, reply.data() + 5, 4);
            continue;
        }
        ok = reply.size() >= 5;
    }
    closesocket(s);
    return ok;
}

bool QueryPlayers(const std::string& addr, std::vector<ServerPlayer>& out) {
    std::vector<uint8_t> reply;
    if (!QueryOne(addr, 'U', reply) || reply[4] != 'D') return false;
    Reader r{reply.data() + 5, reply.data() + reply.size()};
    int count = r.Byte();
    out.clear();
    for (int i = 0; i < count && r.ok; ++i) {
        ServerPlayer p;
        r.Byte();   // index
        p.name = r.Str();
        p.score = r.Int();
        p.seconds = r.Float();
        if (!r.ok) break;
        if (!p.name.empty()) out.push_back(std::move(p));   // empty names are players still connecting
    }
    return true;
}

// ---------------------------------------------------------------- Steam's server list

struct ListedServer {
    std::string addr, name, mode;
    int players = 0;
};

std::vector<ListedServer> ServersOnMap(const std::string& key, const std::string& map) {
    std::vector<ListedServer> out;
    std::string body;
    unsigned long status = 0;
    std::string url = "https://api.steampowered.com/IGameServersService/GetServerList/v1/?key=" + key +
                      "&limit=20000&filter=%5Cappid%5C550%5Cmap%5C" + map;
    if (!HttpGet(url, body, status) || status != 200) return out;
    json j = json::parse(body, nullptr, false);
    if (j.is_discarded() || !j.contains("response") || !j["response"].contains("servers")) return out;
    // value() throws on an unexpected type, and an exception would end the whole tracker from this thread
    try {
        for (const json& s : j["response"]["servers"]) {
            if (!s.is_object()) continue;
            ListedServer l;
            l.addr = s.value("addr", std::string());
            l.name = s.value("name", std::string());
            l.players = s.value("players", 0);
            std::string tags = s.value("gametype", std::string());
            l.mode = tags.substr(0, tags.find(','));
            if (!l.addr.empty()) out.push_back(std::move(l));
        }
    } catch (...) {
        out.clear();
    }
    return out;
}

void KillProcess(void*& process) {
    if (!process) return;
    TerminateProcess((HANDLE)process, 0);
    WaitForSingleObject((HANDLE)process, 2000);
    CloseHandle((HANDLE)process);
    process = nullptr;
}

} // namespace

// ---------------------------------------------------------------- ServerFinder

ServerFinder::~ServerFinder() { Stop(); }

FinderStatus ServerFinder::Status() {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

bool ServerFinder::Sleep(int ms) {
    std::unique_lock<std::mutex> lk(mu_);
    return !cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return stop_.load(); });
}

void ServerFinder::Stop() {
    stop_ = true;
    cv_.notify_all();
    {
        std::lock_guard<std::mutex> lk(mu_);
        KillProcess(process_);   // ends the reader too: its pipe closes
    }
    if (thread_.joinable()) thread_.join();
    if (reader_.joinable()) reader_.join();
    std::lock_guard<std::mutex> lk(mu_);
    KillProcess(process_);
    status_ = FinderStatus{};
}

void ServerFinder::Start(FinderRequest req) {
    Stop();
    stop_ = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        status_ = FinderStatus{};
        status_.lobbyId = req.lobby.id;
        status_.phase = FinderPhase::Starting;
        status_.startedAt = NowUnix();
        lastLine_.clear();
    }
    thread_ = std::thread(&ServerFinder::Run, this, std::move(req));
}

void ServerFinder::ReadHelper(void* pipe) {
    std::string pending;
    char buf[8192];
    DWORD n;
    while (ReadFile((HANDLE)pipe, buf, sizeof(buf), &n, nullptr) && n) {
        pending.append(buf, n);
        size_t nl;
        while ((nl = pending.find('\n')) != std::string::npos) {
            std::string line = Trim(pending.substr(0, nl));
            pending.erase(0, nl + 1);
            if (!line.empty() && line[0] == '{') {   // Steam prints a few notes of its own
                std::lock_guard<std::mutex> lk(mu_);
                lastLine_ = line;
            }
        }
    }
    CloseHandle((HANDLE)pipe);
}

void ServerFinder::Run(FinderRequest req) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    auto set = [&](auto&& fn) {
        std::lock_guard<std::mutex> lk(mu_);
        fn(status_);
        status_.updatedAt = NowUnix();
    };
    auto fail = [&](FinderReason why) { set([&](FinderStatus& s) { s.phase = FinderPhase::Failed; s.reason = why; }); };

    if (req.apiKey.empty()) { fail(FinderReason::NoKey); WSACleanup(); return; }

    // The helper re-reads the lobby every 10 s (it never joins it)
    {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE outRead, outWrite;
        if (!CreatePipe(&outRead, &outWrite, &sa, 0)) { fail(FinderReason::HelperFailed); WSACleanup(); return; }
        SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = outWrite;
        si.hStdError = outWrite;
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"\"" + Widen(req.helperExe) + L"\" \"" + Widen(req.gameBinDir) + L"\" watch " +
                           std::to_wstring(req.lobby.id) + L" " + std::to_wstring(GetCurrentProcessId());
        BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(outWrite);
        if (!ok) { CloseHandle(outRead); fail(FinderReason::HelperFailed); WSACleanup(); return; }
        CloseHandle(pi.hThread);
        {
            std::lock_guard<std::mutex> lk(mu_);
            process_ = pi.hProcess;
        }
        reader_ = std::thread(&ServerFinder::ReadHelper, this, (void*)outRead);
    }

    struct Candidate {
        int hits = 0;
        LiveInfo live;
    };
    std::map<std::string, Candidate> candidates;
    int64_t started = NowUnix();
    std::string lastSeenLine;
    int staleRounds = 0;
    bool first = true;

    while (!stop_) {
        if (!first && !Sleep(kRoundSeconds * 1000)) break;
        if (first && !Sleep(4000)) break;   // the helper's first answer
        first = false;
        if (NowUnix() - started > kMaxMinutes * 60) { fail(FinderReason::TimedOut); break; }

        std::string line;
        {
            std::lock_guard<std::mutex> lk(mu_);
            line = lastLine_;
        }
        LobbyInfo lobby;
        if (!ParseLobbyLine(line, lobby)) {
            if (++staleRounds >= 3) { fail(FinderReason::HelperFailed); break; }
            continue;
        }
        // A lobby that is gone keeps its last data in Steam's cache, but loses its members
        if (lobby.members <= 0) { fail(FinderReason::LobbyGone); break; }
        if (lobby.state == "lobby") {
            set([&](FinderStatus& s) { s.phase = FinderPhase::Waiting; s.reason = FinderReason::NotStarted; });
            continue;
        }
        auto maps = req.chapters.find(lobby.campaign);
        if (maps == req.chapters.end() || lobby.chapter < 1 || lobby.chapter > (int)maps->second.size()) {
            fail(FinderReason::UnknownMap);
            break;
        }
        const std::string& map = maps->second[lobby.chapter - 1];

        // 1. Servers on that map in the same mode, roughly the same count (Steam's list lags a little)
        bool official = lobby.server == "official";
        std::vector<std::string> addrs;
        for (const ListedServer& s : ServersOnMap(req.apiKey, map)) {
            if (official && s.name.rfind("Valve ", 0) != 0) continue;
            if (!official && s.name.rfind("Valve ", 0) == 0) continue;
            if (s.mode != lobby.mode || s.players <= 0 || std::abs(s.players - lobby.members) > 1) continue;
            addrs.push_back(s.addr);
        }
        for (const auto& [addr, c] : candidates)   // still asked, even if the list hasn't caught up
            if (std::find(addrs.begin(), addrs.end(), addr) == addrs.end()) addrs.push_back(addr);
        if (stop_) break;

        // 2. Asked directly: the same map, the same live count, near enough
        std::map<std::string, LiveInfo> live = QueryInfoMany(addrs, 2000);
        std::map<std::string, LiveInfo> exact, close;
        for (const auto& [addr, info] : live) {
            if (info.map != map) continue;
            if (req.maxPing > 0 && info.ping > req.maxPing) continue;
            if (info.players == lobby.members) exact[addr] = info;
            else if (std::abs(info.players - lobby.members) == 1) close[addr] = info;
        }
        const std::map<std::string, LiveInfo>& matches = exact.empty() ? close : exact;

        // 3. Only servers that kept matching stay; with none left, start over from what matches now
        std::map<std::string, Candidate> next;
        for (const auto& [addr, info] : matches) {
            auto prev = candidates.find(addr);
            if (prev != candidates.end()) next[addr] = {prev->second.hits + 1, info};
        }
        if (next.empty())
            for (const auto& [addr, info] : matches) next[addr] = {1, info};
        candidates = std::move(next);

        // The best few (longest matching, then closest) are asked who is on them
        std::vector<FinderServer> shown;
        for (const auto& [addr, c] : candidates) {
            FinderServer fs;
            fs.addr = addr;
            fs.name = c.live.name;
            fs.ping = c.live.ping;
            fs.hits = c.hits;
            shown.push_back(std::move(fs));
        }
        std::sort(shown.begin(), shown.end(), [](const FinderServer& x, const FinderServer& y) {
            return x.hits != y.hits ? x.hits > y.hits : x.ping < y.ping;
        });
        if (shown.size() > kShownServers) shown.resize(kShownServers);
        for (FinderServer& fs : shown) {
            if (stop_) break;
            fs.listed = QueryPlayers(fs.addr, fs.players);
        }
        bool found = candidates.size() == 1 && candidates.begin()->second.hits >= 2;
        int count = (int)candidates.size();
        set([&](FinderStatus& s) {
            s.phase = found ? FinderPhase::Found : count ? FinderPhase::Searching : FinderPhase::Waiting;
            s.reason = count ? FinderReason::None : FinderReason::NoServers;
            s.candidates = count;
            ++s.rounds;
            s.servers = std::move(shown);
        });
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        KillProcess(process_);
    }
    WSACleanup();
}
