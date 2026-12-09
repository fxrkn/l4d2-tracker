#include "a2s.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <chrono>
#include <cstring>

namespace {

// Every query opens its own socket; WSAStartup is counted, so this is cheap after the first one.
struct Winsock {
    Winsock() { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); }
    ~Winsock() { WSACleanup(); }
};

bool ParseAddr(const std::string& addr, sockaddr_in& out) {
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos) return false;
    int port = atoi(addr.c_str() + colon + 1);
    if (port <= 0 || port > 65535) return false;
    memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_port = htons((u_short)port);
    return inet_pton(AF_INET, addr.substr(0, colon).c_str(), &out.sin_addr) == 1;
}

std::string AddrText(const sockaddr_in& a) {
    char ip[32] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}

// Reads a server's answer; every read is checked against the end, so a broken answer only sets ok = false.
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

const uint8_t kInfoRequest[] = {0xFF, 0xFF, 0xFF, 0xFF, 'T', 'S', 'o', 'u', 'r', 'c', 'e', ' ', 'E', 'n', 'g', 'i', 'n',
                                'e', ' ', 'Q', 'u', 'e', 'r', 'y', 0};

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

} // namespace

bool IsServerAddress(const std::string& addr) {
    sockaddr_in a;
    return addr.size() < 32 && ParseAddr(addr, a);
}

// A2S_INFO to many servers at once: one socket, everything sent, replies collected for `timeoutMs`.
std::map<std::string, ServerInfo> QueryServers(const std::vector<std::string>& addrs, int timeoutMs) {
    Winsock ws;
    std::map<std::string, ServerInfo> out;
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
        if (sent == sentAt.end()) continue;   // only servers that were asked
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
        ServerInfo info;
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

bool QueryPlayers(const std::string& addr, std::vector<ServerPlayer>& out) {
    Winsock ws;
    std::vector<uint8_t> reply;
    out.clear();
    if (!QueryOne(addr, 'U', reply) || reply[4] != 'D') return false;
    Reader r{reply.data() + 5, reply.data() + reply.size()};
    int count = r.Byte();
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
