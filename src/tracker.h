#pragma once
#include "netcon.h"

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class Db;
class GameData;
class SteamFetcher;

struct LobbyPlayer {
    uint64_t steamId = 0;
    std::string name;
    int64_t encounterId = 0;
};

struct LobbyState {
    bool inGame = false;
    std::string hostname;
    std::string address;
    std::string map;
    int bots = 0;
    std::vector<LobbyPlayer> players;   // humans, without you
    int64_t updated = 0;                // last status received (0: never)
    int64_t gameId = 0;                 // current game (0: none)
    int64_t gameStart = 0;

    // Real address from the last "Connected to" line (status shows the server's own, often private, ip).
    std::string connectAddress;

    // A server being joined (seen in the console before the map has loaded); joiningAt 0: none.
    int64_t joiningAt = 0;
    std::string joiningName;            // server name, or the game description from the connect banner
    std::string joiningAddress;
    std::string joiningMap;             // raw map name
};

// Server: joining (connecting = true, before the map loads) or joined a server.
enum class EventType { Info, Join, Present, Leave, Map, Chat, Rename, Game, Server };

struct TrackerEvent {
    int64_t id = 0;
    int64_t time = 0;
    EventType type = EventType::Info;
    uint64_t steamId = 0;
    std::string name;
    std::string text;            // info / map / chat message / campaign title
    // Join / Present: what we know about the player at that moment
    int sessions = 0;
    int64_t previousSeen = 0;
    bool banned = false;
    bool hasNote = false;
    std::string tags;
    int trust = 0;
    bool isFriend = false;
    std::string previousName;    // Join / Present / Rename: the name they had before
    // Chat
    bool team = false;
    bool self = false;
    bool cut = false;            // the game printed only part of it (text empty: none of it)
    // Server (text: server name)
    std::string address;
    std::string map;             // map description
    bool connecting = false;
    bool cjk = false;            // name in Chinese / Japanese / Korean
};

// Turns status snapshots into games, encounters and events.
// A game = one campaign played on one server: it ends when you change server, the campaign changes,
// or the campaign starts over. Each player you see in a game counts as one game together.
class Tracker {
public:
    static const int64_t kProfileMaxAge = 24 * 3600;

    // gameData may be null or not loaded: campaigns then come from the map names alone.
    Tracker(Db& db, SteamFetcher& fetcher, const GameData* gameData, uint64_t selfSteamId);
    void OnSnapshot(const StatusSnapshot& s);      // called from the netcon thread
    // Called from the netcon thread. Returns true when a connection to a server starts.
    bool OnConsoleLine(const std::string& line, bool cut);
    LobbyState Lobby();
    void Notice(const std::string& text);          // an Info event
    std::vector<TrackerEvent> Events();            // oldest first
    std::string SelfName();

    // "L4D2C2" for c2m3_coaster, also without game files; "map:<name>" for unknown maps.
    static std::string CampaignKey(const GameData* gd, const std::string& map, int* chapter);

    // A name as chat lines can start with it: `form` is how the console prints it. The game stops
    // printing at letters beyond Latin-1 (ş ğ ı İ, CJK, ...), so then form is only the part before (fragment).
    struct ChatName {
        uint64_t steamId = 0;
        std::string name;
        std::string form;
        bool fragment = false;
    };

private:
    struct Active {
        int64_t encounterId = 0;
        int64_t gameId = 0;
        int64_t lastSeen = 0;
    };
    struct Present {
        std::string name;
        int64_t lastSeen = 0;
    };
    void Push(TrackerEvent e);
    TrackerEvent* FindEvent(int64_t id);
    TrackerEvent PlayerEvent(EventType type, uint64_t sid, const std::string& name, int64_t encounterId);
    std::string MapText(const std::string& map) const;
    // True if the line belonged to a connect message; started: a connection to a server began.
    bool OnConnectLine(const std::string& line, bool* started);
    void UpdateJoinEvent();
    void OnChatPiece(std::string piece, bool cut, const std::vector<ChatName>& names);
    void AddChat(uint64_t sid, const std::string& name, const std::string& message, bool team, bool cut);

    Db& db_;
    SteamFetcher& fetcher_;
    const GameData* gd_;
    uint64_t self_;
    std::string selfName_;
    std::mutex mu_;
    std::unordered_map<uint64_t, Active> active_;
    LobbyState lobby_;

    // Current game
    int64_t gameId_ = 0;
    int64_t gameStart_ = 0;
    std::string gameServer_;
    std::string gameCampaign_;
    int gameChapter_ = 0;
    int64_t gameLastSeen_ = 0;

    // Join / leave detection
    std::unordered_map<uint64_t, Present> present_;
    bool wasInGame_ = false;
    int64_t lastInGame_ = 0;
    int64_t mapChangedAt_ = 0;
    std::string lastServer_;
    std::string lastMap_;
    std::deque<TrackerEvent> events_;
    int64_t nextEventId_ = 1;

    // Server being joined
    int64_t joiningAt_ = 0;
    std::string joiningName_, joiningAddress_, joiningMap_;
    std::string connectAddress_;
    int64_t bannerAt_ = 0;       // reading the "Connected to" banner (description, Map:, Players:)
    bool bannerHasName_ = false;
    int64_t joinEventId_ = 0;    // the Server event that shows the join, updated as we learn more
};
