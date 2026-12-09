#pragma once
#include "browser.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// Guesses which game server a public lobby is playing on, then asks that server who is in it.
//
// Steam tells a lobby's server only to its members, so it is worked out from the outside:
//  1. the servers on the lobby's map (Steam Web API), with the same mode;
//  2. asked directly (A2S_INFO): the same live player count, and near enough (ping);
//  3. every 30 s again, while the helper re-reads the lobby: a server has to keep matching as the
//     lobby moves on (chapter changes, people joining or leaving). One left, twice in a row: found.
// Until then the few best candidates are listed with their players. All of it is a guess, and the UI
// says so; joining the lobby later checks it against the server the console reports.

struct ServerPlayer {
    std::string name;
    int score = 0;
    float seconds = 0;   // time on the server
};

enum class FinderPhase { Off, Starting, Waiting, Searching, Found, Failed };

// Why it is waiting or why it stopped.
enum class FinderReason { None, NotStarted, NoKey, UnknownMap, NoServers, LobbyGone, TimedOut, HelperFailed };

// A server that could be the lobby's, with who is on it.
struct FinderServer {
    std::string name;
    std::string addr;            // "ip:port"
    int ping = 0;
    int hits = 0;                // rounds in a row it matched
    bool listed = false;         // the server answered with its player list
    std::vector<ServerPlayer> players;
};

struct FinderStatus {
    uint64_t lobbyId = 0;
    FinderPhase phase = FinderPhase::Off;
    FinderReason reason = FinderReason::None;
    int candidates = 0;          // servers that still match
    int rounds = 0;              // checks done
    // Found: the one server. Searching: the best few, most likely first (their players are a guess too).
    std::vector<FinderServer> servers;
    int64_t startedAt = 0;
    int64_t updatedAt = 0;
};

struct FinderRequest {
    LobbyInfo lobby;
    // campaign key -> its maps in chapter order (from the game files)
    std::unordered_map<std::string, std::vector<std::string>> chapters;
    std::string helperExe, gameBinDir, apiKey;
    int maxPing = 0;             // 0: no limit (worldwide search)
};

class ServerFinder {
public:
    ~ServerFinder();
    void Start(FinderRequest req);
    void Stop();
    FinderStatus Status();

private:
    void Run(FinderRequest req);
    void ReadHelper(void* pipe);
    bool Sleep(int ms);   // false when stopping

    std::thread thread_, reader_;
    std::atomic<bool> stop_{false};
    std::mutex mu_;
    std::condition_variable cv_;
    FinderStatus status_;
    std::string lastLine_;       // latest lobby line from the helper
    void* process_ = nullptr;    // helper process handle
};
