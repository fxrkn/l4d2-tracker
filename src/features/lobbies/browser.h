#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// One public lobby, as the game's "find a game" search sees it.
struct LobbyInfo {
    uint64_t id = 0;
    int members = 0;
    int limit = 0;
    std::string access;          // public (friends / private lobbies aren't listed by Steam)
    std::string server;          // official / dedicated / listen
    std::string state;           // lobby (still in the menu), game, finale
    std::string mode;            // coop, realism, versus, survival, scavenge, mutation...
    std::string difficulty;      // lower case: easy, normal, hard, impossible
    std::string campaign;        // "L4D2C2", or an addon's mission name
    std::string displayTitle;    // localization token or plain text
    int chapter = 0;
    bool addon = false;
    std::string addonAuthor;     // workshop addons: author and workshop id, when the lobby says
    std::string workshopId;
    // Lobbies that send everyone to one fixed community server (e.g. "SOTB" gateways)
    bool gateway = false;
    std::string gatewayAddress;  // "ip:port" if the lobby says
};

// One line of the helper's output; false if it isn't a lobby.
bool ParseLobbyLine(const std::string& line, LobbyInfo& out);

// Runs bin\l4d2-lobbies.exe (which reads the lobbies through the game's own steam_api.dll) in the background.
class LobbyBrowser {
public:
    ~LobbyBrowser();
    // distance: 1 nearby, 2 far, 3 worldwide. Does nothing while a search is running.
    void Refresh(const std::string& helperExe, const std::string& gameBinDir, int distance);
    bool Busy() const { return busy_; }
    int64_t UpdatedAt();
    std::string Error();
    std::vector<LobbyInfo> Lobbies();
    int ActivePlayers();         // everyone playing L4D2 right now (Steam), -1 if unknown

private:
    void Run(std::string helperExe, std::string gameBinDir, int distance);
    std::thread thread_;
    std::atomic<bool> busy_{false};
    std::mutex mu_;
    std::vector<LobbyInfo> lobbies_;
    std::string error_;
    int64_t updatedAt_ = 0;
    int activePlayers_ = -1;
};
