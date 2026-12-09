#include "db.h"
#include "util.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <fstream>
#include <functional>
#include <sstream>

#include "json.hpp"
using json = nlohmann::json;

namespace {

class Stmt {
public:
    Stmt(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &s_, nullptr); }
    ~Stmt() { sqlite3_finalize(s_); }
    Stmt& Bind(int i, int64_t v) { sqlite3_bind_int64(s_, i, v); return *this; }
    Stmt& Bind(int i, const std::string& v) {
        sqlite3_bind_text(s_, i, v.c_str(), (int)v.size(), SQLITE_TRANSIENT);
        return *this;
    }
    Stmt& Blob(int i, const std::string& v) {
        sqlite3_bind_blob(s_, i, v.data(), (int)v.size(), SQLITE_TRANSIENT);
        return *this;
    }
    bool Row() { return s_ && sqlite3_step(s_) == SQLITE_ROW; }
    void Run() { if (s_) sqlite3_step(s_); }
    int64_t I(int c) { return sqlite3_column_int64(s_, c); }
    std::string B(int c) {
        auto p = (const char*)sqlite3_column_blob(s_, c);
        return p ? std::string(p, (size_t)sqlite3_column_bytes(s_, c)) : std::string();
    }
    std::string S(int c) {
        auto p = (const char*)sqlite3_column_text(s_, c);
        return p ? p : "";
    }
private:
    sqlite3_stmt* s_ = nullptr;
};

const char* kPlayerCols =
    "steamid,name,first_seen,last_seen,sessions,seconds,note,tags,persona,avatar_url,profile_url,"
    "country,time_created,visibility,vac_bans,game_bans,days_since_ban,community_banned,l4d2_minutes,fetched_at,"
    "trust,(steamid IN (SELECT steamid FROM friends))";

PlayerInfo ReadPlayer(Stmt& q) {
    PlayerInfo p;
    p.steamId = (uint64_t)q.I(0);
    p.name = q.S(1);
    p.firstSeen = q.I(2);
    p.lastSeen = q.I(3);
    p.sessions = (int)q.I(4);
    p.seconds = q.I(5);
    p.note = q.S(6);
    p.tags = q.S(7);
    p.persona = q.S(8);
    p.avatarUrl = q.S(9);
    p.profileUrl = q.S(10);
    p.country = q.S(11);
    p.timeCreated = q.I(12);
    p.visibility = (int)q.I(13);
    p.vacBans = (int)q.I(14);
    p.gameBans = (int)q.I(15);
    p.daysSinceBan = (int)q.I(16);
    p.communityBanned = q.I(17) != 0;
    p.l4d2Minutes = q.I(18);
    p.fetchedAt = q.I(19);
    p.trust = (int)q.I(20);
    p.isFriend = q.I(21) != 0;
    return p;
}

// The player count leaves you out: you're in every game.
std::string GameCols(uint64_t self) {
    return "g.id,g.server,g.hostname,g.campaign,g.maps,g.start,g.end,"
           "(SELECT COUNT(*) FROM game_players gp WHERE gp.game_id=g.id AND gp.steamid<>" + std::to_string((int64_t)self) + "),"
           "(SELECT COUNT(*) FROM chat c WHERE c.game_id=g.id)";
}

GameRow ReadGame(Stmt& q) {
    GameRow g;
    g.id = q.I(0);
    g.server = q.S(1);
    g.hostname = q.S(2);
    g.campaign = q.S(3);
    g.maps = q.S(4);
    g.start = q.I(5);
    g.end = q.I(6);
    g.players = (int)q.I(7);
    g.chats = (int)q.I(8);
    return g;
}

ChatEntry ReadChat(Stmt& q) {
    ChatEntry c;
    c.id = q.I(0);
    c.steamId = (uint64_t)q.I(1);
    c.name = q.S(2);
    c.message = q.S(3);
    c.team = q.I(4) != 0;
    c.time = q.I(5);
    c.server = q.S(6);
    c.map = q.S(7);
    c.gameId = q.I(8);
    return c;
}

bool HasMap(const std::string& list, const std::string& map) {
    std::stringstream ss(list);
    std::string item;
    while (std::getline(ss, item, ','))
        if (item == map) return true;
    return false;
}

std::string AppendMap(const std::string& list, const std::string& map) {
    if (map.empty() || HasMap(list, map)) return list;
    return list.empty() ? map : list + "," + map;
}

std::string CsvField(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else if (c == '\n' || c == '\r') out += ' ';
        else out += c;
    }
    return out + "\"";
}

} // namespace

Db::~Db() {
    if (db_) sqlite3_close(db_);
}

bool Db::Open(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) return false;
    const char* schema =
        "PRAGMA journal_mode=WAL;"
        "CREATE TABLE IF NOT EXISTS players("
        " steamid INTEGER PRIMARY KEY, name TEXT, first_seen INTEGER, last_seen INTEGER,"
        " sessions INTEGER DEFAULT 0, seconds INTEGER DEFAULT 0, note TEXT DEFAULT '', tags TEXT DEFAULT '',"
        " persona TEXT, avatar_url TEXT, profile_url TEXT, country TEXT, time_created INTEGER,"
        " visibility INTEGER, vac_bans INTEGER DEFAULT 0, game_bans INTEGER DEFAULT 0,"
        " days_since_ban INTEGER DEFAULT 0, community_banned INTEGER DEFAULT 0,"
        " l4d2_minutes INTEGER DEFAULT -1, fetched_at INTEGER DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS names("
        " steamid INTEGER, name TEXT, first_seen INTEGER, last_seen INTEGER, PRIMARY KEY(steamid, name));"
        "CREATE TABLE IF NOT EXISTS encounters("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, steamid INTEGER, server TEXT, maps TEXT,"
        " start INTEGER, end INTEGER);"
        "CREATE INDEX IF NOT EXISTS encounters_steamid ON encounters(steamid);"
        "CREATE TABLE IF NOT EXISTS chat("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, steamid INTEGER, name TEXT, message TEXT, team INTEGER,"
        " time INTEGER, server TEXT, map TEXT);"
        "CREATE INDEX IF NOT EXISTS chat_steamid ON chat(steamid);"
        "CREATE TABLE IF NOT EXISTS games("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, server TEXT, hostname TEXT, campaign TEXT, maps TEXT,"
        " start INTEGER, end INTEGER);"
        "CREATE TABLE IF NOT EXISTS game_players("
        " game_id INTEGER, steamid INTEGER, name TEXT, first INTEGER, last INTEGER,"
        " PRIMARY KEY(game_id, steamid));"
        "CREATE INDEX IF NOT EXISTS game_players_steamid ON game_players(steamid);"
        "CREATE TABLE IF NOT EXISTS friends(steamid INTEGER PRIMARY KEY, since INTEGER);"
        "CREATE TABLE IF NOT EXISTS blocked_servers("
        " id INTEGER PRIMARY KEY AUTOINCREMENT, ip TEXT, name TEXT, added INTEGER, firewall INTEGER DEFAULT 0);"
        // One picture per player: a new avatar replaces the old one
        "CREATE TABLE IF NOT EXISTS avatars(steamid INTEGER PRIMARY KEY, url TEXT, data BLOB, saved INTEGER);";
    if (sqlite3_exec(db_, schema, nullptr, nullptr, nullptr) != SQLITE_OK) return false;

    // Columns added after the first release; the error for an existing column is expected.
    for (const char* alter : {"ALTER TABLE players ADD COLUMN trust INTEGER DEFAULT 0",
                              "ALTER TABLE encounters ADD COLUMN game_id INTEGER",
                              "ALTER TABLE chat ADD COLUMN game_id INTEGER"})
        sqlite3_exec(db_, alter, nullptr, nullptr, nullptr);
    sqlite3_exec(db_, "CREATE INDEX IF NOT EXISTS chat_game ON chat(game_id);", nullptr, nullptr, nullptr);

    // Repair chat saved by older versions: Turkish code-page text and `status` output glued to messages.
    std::vector<std::pair<int64_t, std::pair<std::string, std::string>>> fixes;
    {
        Stmt q(db_, "SELECT id,name,message FROM chat");
        while (q.Row()) {
            std::string name = FixTextEncoding(q.S(1)), msg = FixTextEncoding(q.S(2));
            size_t glued = msg.find("hostname: ");
            if (glued != std::string::npos && glued > 0) msg = Trim(msg.substr(0, glued));
            if (name != q.S(1) || msg != q.S(2)) fixes.push_back({q.I(0), {name, msg}});
        }
    }
    if (!fixes.empty()) {
        sqlite3_exec(db_, "BEGIN;", nullptr, nullptr, nullptr);
        for (const auto& [id, nm] : fixes)
            Stmt(db_, "UPDATE chat SET name=?, message=? WHERE id=?").Bind(1, nm.first).Bind(2, nm.second).Bind(3, id).Run();
        sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
    }
    return true;
}

std::string Db::TouchPlayer(uint64_t sid, const std::string& name, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string previous;
    {
        Stmt q(db_, "SELECT name FROM players WHERE steamid=?");
        q.Bind(1, (int64_t)sid);
        if (q.Row()) previous = q.S(0);
    }
    Stmt(db_, "INSERT INTO players(steamid,name,first_seen,last_seen) VALUES(?,?,?,?) "
              "ON CONFLICT(steamid) DO UPDATE SET name=excluded.name, last_seen=excluded.last_seen")
        .Bind(1, (int64_t)sid).Bind(2, name).Bind(3, now).Bind(4, now).Run();
    Stmt(db_, "INSERT INTO names(steamid,name,first_seen,last_seen) VALUES(?,?,?,?) "
              "ON CONFLICT(steamid,name) DO UPDATE SET last_seen=excluded.last_seen")
        .Bind(1, (int64_t)sid).Bind(2, name).Bind(3, now).Bind(4, now).Run();
    return previous != name ? previous : std::string();
}

bool Db::EnsurePlayer(uint64_t sid, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT OR IGNORE INTO players(steamid,name,first_seen,last_seen) VALUES(?,'',?,?)")
        .Bind(1, (int64_t)sid).Bind(2, now).Bind(3, now).Run();
    return sqlite3_changes(db_) > 0;
}

int64_t Db::StartEncounter(uint64_t sid, const std::string& server, const std::string& map, int64_t now,
                           int64_t gameId) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT INTO encounters(steamid,server,maps,start,end,game_id) VALUES(?,?,?,?,?,?)")
        .Bind(1, (int64_t)sid).Bind(2, server).Bind(3, map).Bind(4, now).Bind(5, now).Bind(6, gameId).Run();
    int64_t id = sqlite3_last_insert_rowid(db_);
    Stmt(db_, "UPDATE players SET sessions=sessions+1 WHERE steamid=?").Bind(1, (int64_t)sid).Run();
    return id;
}

void Db::ExtendEncounter(int64_t encId, uint64_t sid, const std::string& map, int64_t now, int64_t addSeconds) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string maps;
    {
        Stmt q(db_, "SELECT maps FROM encounters WHERE id=?");
        q.Bind(1, encId);
        if (q.Row()) maps = q.S(0);
    }
    maps = AppendMap(maps, map);
    Stmt(db_, "UPDATE encounters SET end=?, maps=? WHERE id=?").Bind(1, now).Bind(2, maps).Bind(3, encId).Run();
    Stmt(db_, "UPDATE players SET seconds=seconds+? WHERE steamid=?").Bind(1, addSeconds).Bind(2, (int64_t)sid).Run();
}

void Db::SaveProfile(uint64_t sid, const ProfileData& p, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    // A player added without a name (you, before your first game) takes the Steam name
    Stmt(db_, "UPDATE players SET name=? WHERE steamid=? AND COALESCE(name,'')=''")
        .Bind(1, p.persona).Bind(2, (int64_t)sid).Run();
    Stmt(db_, "UPDATE players SET persona=?, avatar_url=?, profile_url=?, country=?, time_created=?, visibility=?,"
              " vac_bans=?, game_bans=?, days_since_ban=?, community_banned=?, l4d2_minutes=?, fetched_at=?"
              " WHERE steamid=?")
        .Bind(1, p.persona).Bind(2, p.avatarUrl).Bind(3, p.profileUrl).Bind(4, p.country)
        .Bind(5, p.timeCreated).Bind(6, (int64_t)p.visibility).Bind(7, (int64_t)p.vacBans)
        .Bind(8, (int64_t)p.gameBans).Bind(9, (int64_t)p.daysSinceBan).Bind(10, (int64_t)p.communityBanned)
        .Bind(11, p.l4d2Minutes).Bind(12, now).Bind(13, (int64_t)sid).Run();
}

void Db::SaveNote(uint64_t sid, const std::string& note, const std::string& tags) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "UPDATE players SET note=?, tags=? WHERE steamid=?").Bind(1, note).Bind(2, tags).Bind(3, (int64_t)sid).Run();
}

void Db::SaveTrust(uint64_t sid, int trust) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "UPDATE players SET trust=? WHERE steamid=?").Bind(1, (int64_t)trust).Bind(2, (int64_t)sid).Run();
}

// ---------------------------------------------------------------- avatars

bool Db::GetAvatar(uint64_t sid, const std::string& url, std::string& data) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT data FROM avatars WHERE steamid=? AND url=?");
    q.Bind(1, (int64_t)sid).Bind(2, url);
    if (!q.Row()) return false;
    data = q.B(0);
    return !data.empty();
}

void Db::SaveAvatar(uint64_t sid, const std::string& url, const std::string& data, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT OR REPLACE INTO avatars(steamid,url,data,saved) VALUES(?,?,?,?)")
        .Bind(1, (int64_t)sid).Bind(2, url).Blob(3, data).Bind(4, now).Run();
}

int Db::PruneAvatars(int64_t seenBefore) {
    std::lock_guard<std::mutex> lk(mu_);
    // Players you marked (note, tags, verdict) and friends keep theirs.
    Stmt(db_, "DELETE FROM avatars WHERE steamid IN (SELECT steamid FROM players WHERE last_seen < ?"
              " AND COALESCE(note,'')='' AND COALESCE(tags,'')='' AND COALESCE(trust,0)=0)"
              " AND steamid NOT IN (SELECT steamid FROM friends) AND steamid<>?")
        .Bind(1, seenBefore).Bind(2, (int64_t)self_).Run();
    return sqlite3_changes(db_);
}

void Db::AvatarStats(int& count, int64_t& bytes) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT COUNT(*), COALESCE(SUM(LENGTH(data)),0) FROM avatars");
    count = 0;
    bytes = 0;
    if (q.Row()) {
        count = (int)q.I(0);
        bytes = q.I(1);
    }
}

int Db::ImportAvatarFolder(const std::string& dir, int64_t now) {
    // Older versions kept avatars as avatars\<hash of the url>.jpg next to the exe.
    std::vector<std::pair<uint64_t, std::string>> players;
    {
        std::lock_guard<std::mutex> lk(mu_);
        Stmt q(db_, "SELECT steamid, avatar_url FROM players WHERE COALESCE(avatar_url,'')<>''"
                    " AND steamid NOT IN (SELECT steamid FROM avatars)");
        while (q.Row()) players.push_back({(uint64_t)q.I(0), q.S(1)});
    }
    int moved = 0;
    for (const auto& [sid, url] : players) {
        std::wstring file = Widen(dir + "\\" + std::to_string(std::hash<std::string>{}(url)) + ".jpg");
        std::ifstream in(file, std::ios::binary);
        if (!in) continue;
        std::string data((std::istreambuf_iterator<char>(in)), {});
        in.close();
        if (data.empty()) continue;
        SaveAvatar(sid, url, data, now);
        ++moved;
    }
    // Then the folder goes: every file in it is a cached download
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(Widen(dir + "\\*.jpg").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do DeleteFileW((Widen(dir) + L"\\" + fd.cFileName).c_str());
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(Widen(dir).c_str());   // only if it's empty now
    return moved;
}

// ---------------------------------------------------------------- blocked servers

void Db::BlockServer(const std::string& ip, const std::string& name, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    int64_t id = 0;
    {
        Stmt q(db_, ip.empty() ? "SELECT id FROM blocked_servers WHERE ip='' AND name=?"
                               : "SELECT id FROM blocked_servers WHERE ip=?");
        q.Bind(1, ip.empty() ? name : ip);
        if (q.Row()) id = q.I(0);
    }
    if (id) {
        if (!name.empty()) Stmt(db_, "UPDATE blocked_servers SET name=? WHERE id=?").Bind(1, name).Bind(2, id).Run();
    } else {
        Stmt(db_, "INSERT INTO blocked_servers(ip,name,added) VALUES(?,?,?)").Bind(1, ip).Bind(2, name).Bind(3, now).Run();
    }
}

void Db::SetBlockedFirewall(const std::string& ip, bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "UPDATE blocked_servers SET firewall=? WHERE ip=?").Bind(1, (int64_t)on).Bind(2, ip).Run();
}

void Db::UnblockServer(int64_t id) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "DELETE FROM blocked_servers WHERE id=?").Bind(1, id).Run();
}

std::vector<BlockedServer> Db::ListBlocked() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<BlockedServer> out;
    Stmt q(db_, "SELECT id,ip,name,added,firewall FROM blocked_servers ORDER BY added DESC");
    while (q.Row()) out.push_back({q.I(0), q.S(1), q.S(2), q.I(3), q.I(4) != 0});
    return out;
}

bool Db::IsServerBlocked(const std::string& ip, const std::string& name) {
    if (ip.empty() && name.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT 1 FROM blocked_servers WHERE (ip<>'' AND ip=?) OR (name<>'' AND name=?)");
    q.Bind(1, ip).Bind(2, name);
    return q.Row();
}

// ---------------------------------------------------------------- games

int64_t Db::StartGame(const std::string& server, const std::string& hostname, const std::string& campaign,
                      const std::string& map, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT INTO games(server,hostname,campaign,maps,start,end) VALUES(?,?,?,?,?,?)")
        .Bind(1, server).Bind(2, hostname).Bind(3, campaign).Bind(4, map).Bind(5, now).Bind(6, now).Run();
    return sqlite3_last_insert_rowid(db_);
}

void Db::ExtendGame(int64_t gameId, const std::string& map, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string maps;
    {
        Stmt q(db_, "SELECT maps FROM games WHERE id=?");
        q.Bind(1, gameId);
        if (q.Row()) maps = q.S(0);
    }
    Stmt(db_, "UPDATE games SET end=?, maps=? WHERE id=?").Bind(1, now).Bind(2, AppendMap(maps, map)).Bind(3, gameId).Run();
}

void Db::AddGamePlayer(int64_t gameId, uint64_t sid, const std::string& name, int64_t now) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT INTO game_players(game_id,steamid,name,first,last) VALUES(?,?,?,?,?) "
              "ON CONFLICT(game_id,steamid) DO UPDATE SET name=excluded.name, last=excluded.last")
        .Bind(1, gameId).Bind(2, (int64_t)sid).Bind(3, name).Bind(4, now).Bind(5, now).Run();
}

std::vector<GameRow> Db::ListGames(int limit) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<GameRow> out;
    std::string sql = "SELECT " + GameCols(self_) + " FROM games g ORDER BY g.start DESC LIMIT ?";
    Stmt q(db_, sql.c_str());
    q.Bind(1, (int64_t)limit);
    while (q.Row()) out.push_back(ReadGame(q));
    return out;
}

bool Db::GetGame(int64_t gameId, GameRow& out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = "SELECT " + GameCols(self_) + " FROM games g WHERE g.id=?";
    Stmt q(db_, sql.c_str());
    q.Bind(1, gameId);
    if (!q.Row()) return false;
    out = ReadGame(q);
    return true;
}

std::vector<GamePlayer> Db::GetGamePlayers(int64_t gameId) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<GamePlayer> out;
    Stmt q(db_, "SELECT steamid,name,first,last FROM game_players WHERE game_id=? ORDER BY first");
    q.Bind(1, gameId);
    while (q.Row()) out.push_back({(uint64_t)q.I(0), q.S(1), q.I(2), q.I(3)});
    return out;
}

std::vector<GameRow> Db::GetPlayerGames(uint64_t sid, int limit) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<GameRow> out;
    std::string sql = "SELECT " + GameCols(self_) +
                      ", me.first, me.last FROM games g JOIN game_players me ON me.game_id=g.id AND me.steamid=?"
                      " ORDER BY g.start DESC LIMIT ?";
    Stmt q(db_, sql.c_str());
    q.Bind(1, (int64_t)sid).Bind(2, (int64_t)limit);
    while (q.Row()) {
        GameRow g = ReadGame(q);
        g.joined = q.I(9);
        g.left = q.I(10);
        out.push_back(std::move(g));
    }
    return out;
}

std::vector<ChatEntry> Db::GetGameChat(int64_t gameId) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<ChatEntry> out;
    Stmt q(db_, "SELECT id,steamid,name,message,team,time,server,map,game_id FROM chat WHERE game_id=? ORDER BY id");
    q.Bind(1, gameId);
    while (q.Row()) out.push_back(ReadChat(q));
    return out;
}

// ---------------------------------------------------------------- players

bool Db::GetPlayer(uint64_t sid, PlayerInfo& out) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string sql = std::string("SELECT ") + kPlayerCols + " FROM players WHERE steamid=?";
    Stmt q(db_, sql.c_str());
    q.Bind(1, (int64_t)sid);
    if (!q.Row()) return false;
    out = ReadPlayer(q);
    return true;
}

std::vector<PlayerInfo> Db::ListPlayers() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<PlayerInfo> out;
    std::string sql = std::string("SELECT ") + kPlayerCols + " FROM players ORDER BY last_seen DESC";
    Stmt q(db_, sql.c_str());
    while (q.Row()) out.push_back(ReadPlayer(q));
    return out;
}

std::vector<Encounter> Db::GetLegacyEncounters(uint64_t sid, int limit) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<Encounter> out;
    Stmt q(db_, "SELECT id,server,maps,start,end FROM encounters WHERE steamid=? AND game_id IS NULL"
                " ORDER BY start DESC LIMIT ?");
    q.Bind(1, (int64_t)sid).Bind(2, (int64_t)limit);
    while (q.Row()) out.push_back({q.I(0), q.S(1), q.S(2), q.I(3), q.I(4)});
    return out;
}

std::vector<NameEntry> Db::GetNames(uint64_t sid) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<NameEntry> out;
    Stmt q(db_, "SELECT name,first_seen,last_seen FROM names WHERE steamid=? ORDER BY last_seen DESC");
    q.Bind(1, (int64_t)sid);
    while (q.Row()) out.push_back({q.S(0), q.I(1), q.I(2)});
    return out;
}

int64_t Db::PreviousEncounterEnd(uint64_t sid, int64_t excludeEncId) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT MAX(end) FROM encounters WHERE steamid=? AND id<>?");
    q.Bind(1, (int64_t)sid).Bind(2, excludeEncId);
    return q.Row() ? q.I(0) : 0;
}

// ---------------------------------------------------------------- chat

void Db::AddChat(const ChatEntry& c) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt(db_, "INSERT INTO chat(steamid,name,message,team,time,server,map,game_id) VALUES(?,?,?,?,?,?,?,?)")
        .Bind(1, (int64_t)c.steamId).Bind(2, c.name).Bind(3, c.message).Bind(4, (int64_t)c.team)
        .Bind(5, c.time).Bind(6, c.server).Bind(7, c.map).Bind(8, c.gameId).Run();
}

std::vector<ChatEntry> Db::GetChat(uint64_t sid, const std::string& search, int limit) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<ChatEntry> out;
    Stmt q(db_, "SELECT id,steamid,name,message,team,time,server,map,game_id FROM chat"
                " WHERE (?1 = 0 OR steamid = ?1) AND (?2 = '' OR message LIKE ?3 OR name LIKE ?3)"
                " ORDER BY id DESC LIMIT ?4");
    q.Bind(1, (int64_t)sid).Bind(2, search).Bind(3, "%" + search + "%").Bind(4, (int64_t)limit);
    while (q.Row()) out.push_back(ReadChat(q));
    return out;
}

int Db::CountChat(uint64_t sid) {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT COUNT(*) FROM chat WHERE steamid=?");
    q.Bind(1, (int64_t)sid);
    return q.Row() ? (int)q.I(0) : 0;
}

// ---------------------------------------------------------------- friends

void Db::SetFriends(const std::vector<std::pair<uint64_t, int64_t>>& friends) {
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_exec(db_, "BEGIN; DELETE FROM friends;", nullptr, nullptr, nullptr);
    for (const auto& [sid, since] : friends)
        Stmt(db_, "INSERT OR REPLACE INTO friends(steamid,since) VALUES(?,?)").Bind(1, (int64_t)sid).Bind(2, since).Run();
    sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
}

int Db::CountFriends() {
    std::lock_guard<std::mutex> lk(mu_);
    Stmt q(db_, "SELECT COUNT(*) FROM friends");
    return q.Row() ? (int)q.I(0) : 0;
}

// ---------------------------------------------------------------- export / backup

bool Db::ExportCsv(const std::string& path) {
    std::vector<PlayerInfo> players = ListPlayers();
    std::ofstream out(Widen(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    static const char* trustNames[] = {"", "trusted", "sus", "avoid"};
    out << "\xEF\xBB\xBF";  // UTF-8 BOM so Excel shows non-ASCII names correctly
    out << "steamid64;name;steam_name;first_met;last_met;games_together;minutes_together;"
           "l4d2_hours;vac_bans;game_bans;trust;friend;tags;note;profile\n";
    for (const PlayerInfo& p : players) {
        out << p.steamId << ';' << CsvField(p.name) << ';' << CsvField(p.persona) << ';'
            << FormatDate(p.firstSeen) << ';' << FormatDate(p.lastSeen) << ';' << p.sessions << ';'
            << p.seconds / 60 << ';' << (p.l4d2Minutes >= 0 ? p.l4d2Minutes / 60 : -1) << ';'
            << p.vacBans << ';' << p.gameBans << ';' << trustNames[p.trust & 3] << ';' << (p.isFriend ? 1 : 0) << ';'
            << CsvField(p.tags) << ';' << CsvField(p.note) << ';' << CsvField(p.profileUrl) << '\n';
    }
    return (bool)out;
}

bool Db::ExportBackup(const std::string& path, int& count) {
    json players = json::array();
    {
        std::lock_guard<std::mutex> lk(mu_);
        Stmt q(db_, "SELECT steamid,name,note,tags,trust,first_seen,last_seen FROM players"
                    " WHERE note<>'' OR tags<>'' OR trust<>0 ORDER BY last_seen DESC");
        while (q.Row()) {
            players.push_back({{"steamid", std::to_string(q.I(0))},
                               {"name", q.S(1)},
                               {"note", q.S(2)},
                               {"tags", q.S(3)},
                               {"trust", q.I(4)},
                               {"first_seen", q.I(5)},
                               {"last_seen", q.I(6)}});
        }
    }
    count = (int)players.size();
    json root = {{"app", "l4d2-player-tracker"}, {"version", 1}, {"exported", NowUnix()}, {"players", players}};
    std::ofstream out(Widen(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << root.dump(2, ' ', false, json::error_handler_t::replace);
    return (bool)out;
}

bool Db::ImportBackup(const std::string& path, int& count, std::string& error) {
    count = 0;
    std::ifstream in(Widen(path), std::ios::binary);
    if (!in) { error = "Couldn't open the file."; return false; }
    std::stringstream ss;
    ss << in.rdbuf();
    json root = json::parse(ss.str(), nullptr, false);
    if (root.is_discarded() || !root.is_object() || !root.contains("players") || !root["players"].is_array()) {
        error = "Not a tracker backup file.";
        return false;
    }
    std::lock_guard<std::mutex> lk(mu_);
    sqlite3_exec(db_, "BEGIN;", nullptr, nullptr, nullptr);
    for (const json& p : root["players"]) {
        if (!p.is_object()) continue;
        uint64_t sid = 0;
        if (p.contains("steamid") && p["steamid"].is_string()) sid = strtoull(p["steamid"].get<std::string>().c_str(), nullptr, 10);
        else if (p.contains("steamid") && p["steamid"].is_number_unsigned()) sid = p["steamid"].get<uint64_t>();
        if (sid < 76561197960265728ULL) continue;
        auto str = [&](const char* k) { return p.contains(k) && p[k].is_string() ? p[k].get<std::string>() : std::string(); };
        auto num = [&](const char* k) { return p.contains(k) && p[k].is_number() ? p[k].get<int64_t>() : 0; };
        std::string name = str("name"), note = str("note"), tags = str("tags");
        int64_t trust = num("trust");
        if (trust < 0 || trust > 3) trust = 0;
        Stmt(db_, "INSERT INTO players(steamid,name,first_seen,last_seen) VALUES(?,?,?,?) ON CONFLICT(steamid) DO NOTHING")
            .Bind(1, (int64_t)sid).Bind(2, name).Bind(3, num("first_seen")).Bind(4, num("last_seen")).Run();
        Stmt(db_, "UPDATE players SET note=CASE WHEN ?1<>'' THEN ?1 ELSE note END,"
                  " tags=CASE WHEN ?2<>'' THEN ?2 ELSE tags END,"
                  " trust=CASE WHEN ?3<>0 THEN ?3 ELSE trust END WHERE steamid=?4")
            .Bind(1, note).Bind(2, tags).Bind(3, trust).Bind(4, (int64_t)sid).Run();
        ++count;
    }
    sqlite3_exec(db_, "COMMIT;", nullptr, nullptr, nullptr);
    return true;
}
