#pragma once
// A2S: asking Source game servers about themselves over UDP (name, map, player count, who is on them).
// Blocking: call from a background thread.

#include <map>
#include <string>
#include <vector>

struct ServerInfo {
    std::string name, map;
    int players = 0;
    int ping = 0;   // ms, from sending the request to the answer
};

struct ServerPlayer {
    std::string name;
    int score = 0;
    float seconds = 0;   // time on the server
};

// "ip:port" -> what it answered; servers that didn't answer within timeoutMs are left out.
std::map<std::string, ServerInfo> QueryServers(const std::vector<std::string>& addrs, int timeoutMs);

// Who is on a server. False if it didn't answer (some servers never list their players).
bool QueryPlayers(const std::string& addr, std::vector<ServerPlayer>& out);

// "1.2.3.4:27015" (IPv4 with a port) only.
bool IsServerAddress(const std::string& addr);
