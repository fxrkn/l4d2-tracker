#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

struct sqlite3;

// Your own quick verdict on a player.
enum Trust { TrustNone = 0, TrustGood = 1, TrustSus = 2, TrustAvoid = 3 };

struct PlayerInfo {
    uint64_t steamId = 0;
    std::string name;            // last in-game name
    int64_t firstSeen = 0;
    int64_t lastSeen = 0;
    int sessions = 0;            // games played together
    int64_t seconds = 0;         // time spent together
    std::string note;
    std::string tags;
    int trust = TrustNone;
    bool isFriend = false;       // on your Steam friends list
    // Steam profile (fetchedAt == 0: not fetched yet)
    std::string persona;
    std::string avatarUrl;
    std::string profileUrl;
    std::string country;
    int64_t timeCreated = 0;
    int visibility = 0;          // 3 = public
    int vacBans = 0;
    int gameBans = 0;
    int daysSinceBan = 0;
    bool communityBanned = false;
    int64_t l4d2Minutes = -1;    // -1: unknown / private
    int64_t fetchedAt = 0;
};

// Encounters from before games were tracked (kept so old history stays visible).
struct Encounter {
    int64_t id = 0;
    std::string server;
    std::string maps;            // comma separated, in the order they were played
    int64_t start = 0;
    int64_t end = 0;
};

// One game: a stretch of one campaign on one server.
struct GameRow {
    int64_t id = 0;
    std::string server;          // "hostname | ip:port"
    std::string hostname;
    std::string campaign;        // GameData campaign key
    std::string maps;            // comma separated, in order
    int64_t start = 0;
    int64_t end = 0;
    int players = 0;             // other humans seen
    int chats = 0;
    // Filled by GetPlayerGames: that player's time in this game
    int64_t joined = 0;
    int64_t left = 0;
};

struct GamePlayer {
    uint64_t steamId = 0;
    std::string name;
    int64_t first = 0;
    int64_t last = 0;
};

struct NameEntry {
    std::string name;
    int64_t firstSeen = 0;
    int64_t lastSeen = 0;
};

struct ProfileData {
    std::string persona, avatarUrl, profileUrl, country;
    int64_t timeCreated = 0;
    int visibility = 0;
    int vacBans = 0, gameBans = 0, daysSinceBan = 0;
    bool communityBanned = false;
    int64_t l4d2Minutes = -1;
};

struct ChatEntry {
    int64_t id = 0;
    uint64_t steamId = 0;
    std::string name;
    std::string message;
    bool team = false;
    int64_t time = 0;
    std::string server;
    std::string map;
    int64_t gameId = 0;
};

// A server you never want to play on. ip (without port) blocks every server on that machine;
// the name also matches exactly (for when the ip isn't known, e.g. joined before the tracker started).
struct BlockedServer {
    int64_t id = 0;
    std::string ip;
    std::string name;
    int64_t added = 0;
    bool firewall = false;       // a Windows Firewall rule blocks the ip
};

// All methods are thread-safe.
class Db {
public:
    ~Db();
    bool Open(const std::string& path);
    void SetSelf(uint64_t sid) { self_ = sid; }   // your SteamID: left out of the games' player counts

    // Returns the player's previous name if it just changed (empty otherwise).
    // Adds a player row without a name if there is none (true if it was added).
    bool EnsurePlayer(uint64_t sid, int64_t now);
    std::string TouchPlayer(uint64_t sid, const std::string& name, int64_t now);
    int64_t StartEncounter(uint64_t sid, const std::string& server, const std::string& map, int64_t now, int64_t gameId);
    void ExtendEncounter(int64_t encId, uint64_t sid, const std::string& map, int64_t now, int64_t addSeconds);
    void SaveProfile(uint64_t sid, const ProfileData& p, int64_t now);
    void SaveNote(uint64_t sid, const std::string& note, const std::string& tags);
    void SaveTrust(uint64_t sid, int trust);

    int64_t StartGame(const std::string& server, const std::string& hostname, const std::string& campaign,
                      const std::string& map, int64_t now);
    void ExtendGame(int64_t gameId, const std::string& map, int64_t now);
    void AddGamePlayer(int64_t gameId, uint64_t sid, const std::string& name, int64_t now);
    std::vector<GameRow> ListGames(int limit);
    bool GetGame(int64_t gameId, GameRow& out);
    std::vector<GamePlayer> GetGamePlayers(int64_t gameId);
    std::vector<GameRow> GetPlayerGames(uint64_t sid, int limit = 300);
    std::vector<ChatEntry> GetGameChat(int64_t gameId);

    bool GetPlayer(uint64_t sid, PlayerInfo& out);
    std::vector<PlayerInfo> ListPlayers();
    std::vector<Encounter> GetLegacyEncounters(uint64_t sid, int limit = 200);
    std::vector<NameEntry> GetNames(uint64_t sid);
    int64_t PreviousEncounterEnd(uint64_t sid, int64_t excludeEncId);

    void AddChat(const ChatEntry& c);
    // sid 0 = everyone; search matches message or name (ASCII case-insensitive).
    std::vector<ChatEntry> GetChat(uint64_t sid, const std::string& search, int limit);
    int CountChat(uint64_t sid);

    // Your Steam friends (steamid64, friend since).
    void SetFriends(const std::vector<std::pair<uint64_t, int64_t>>& friends);
    int CountFriends();

    // Blocked servers. BlockServer updates the name if the ip (or, without ip, the name) is already there.
    void BlockServer(const std::string& ip, const std::string& name, int64_t now);
    void SetBlockedFirewall(const std::string& ip, bool on);
    void UnblockServer(int64_t id);
    std::vector<BlockedServer> ListBlocked();
    bool IsServerBlocked(const std::string& ip, const std::string& name);

    // Avatars, one per player. GetAvatar finds it only while the url is still the same.
    bool GetAvatar(uint64_t sid, const std::string& url, std::string& data);
    void SaveAvatar(uint64_t sid, const std::string& url, const std::string& data, int64_t now);
    // Drops avatars of players last seen before `seenBefore` (not friends or players you marked);
    // they are downloaded again if you open them. Returns how many went.
    int PruneAvatars(int64_t seenBefore);
    void AvatarStats(int& count, int64_t& bytes);
    // Moves the avatars\*.jpg files of older versions into the database and removes the folder.
    int ImportAvatarFolder(const std::string& dir, int64_t now);

    bool ExportCsv(const std::string& path);
    // Notes, tags and trust levels as JSON. Import merges: values from the file win where they are set.
    bool ExportBackup(const std::string& path, int& count);
    bool ImportBackup(const std::string& path, int& count, std::string& error);

private:
    sqlite3* db_ = nullptr;
    std::mutex mu_;
    uint64_t self_ = 0;
};
