#include "tracker.h"
#include "db.h"
#include "gamedata.h"
#include "steam.h"
#include "util.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>

// A player missing from `status` counts as gone after this many seconds.
// Right after a map change everyone reloads at their own pace, so be more patient then.
static const int64_t kLeaveAfter = 12;
static const int64_t kLeaveAfterMapChange = 90;
static const int64_t kMapChangeWindow = 120;
// Back on the same server within this time = map change, not a new game.
static const int64_t kReconnectGrace = 120;
// Gaps longer than this (player away) don't count as time together.
static const int64_t kSessionGap = 300;
static const size_t kMaxEvents = 300;

Tracker::Tracker(Db& db, SteamFetcher& fetcher, const GameData* gameData, uint64_t selfSteamId)
    : db_(db), fetcher_(fetcher), gd_(gameData), self_(selfSteamId) {}

LobbyState Tracker::Lobby() {
    std::lock_guard<std::mutex> lk(mu_);
    LobbyState l = lobby_;
    l.joiningAt = joiningAt_;
    l.joiningName = joiningName_;
    l.joiningAddress = joiningAddress_;
    l.joiningMap = joiningMap_;
    l.connectAddress = connectAddress_;
    return l;
}

void Tracker::Notice(const std::string& text) {
    std::lock_guard<std::mutex> lk(mu_);
    TrackerEvent e;
    e.type = EventType::Info;
    e.text = text;
    Push(e);
}

std::vector<TrackerEvent> Tracker::Events() {
    std::lock_guard<std::mutex> lk(mu_);
    return {events_.begin(), events_.end()};
}

std::string Tracker::SelfName() {
    std::lock_guard<std::mutex> lk(mu_);
    return selfName_;
}

std::string Tracker::CampaignKey(const GameData* gd, const std::string& map, int* chapter) {
    if (chapter) *chapter = 0;
    if (gd && gd->Loaded())
        if (const Campaign* c = gd->CampaignForMap(map, chapter)) return c->key;
    // Official maps are named c<campaign>m<chapter>_..., which is enough without the game files.
    std::string m = ToLowerAscii(map);
    int c = 0, ch = 0;
    if (sscanf_s(m.c_str(), "c%dm%d_", &c, &ch) == 2 && c > 0 && ch > 0) {
        if (chapter) *chapter = ch;
        return "L4D2C" + std::to_string(c);
    }
    return "map:" + m;
}

std::string Tracker::MapText(const std::string& map) const {
    return gd_ && gd_->Loaded() ? gd_->DescribeMap(map) : map;
}

void Tracker::Push(TrackerEvent e) {
    e.id = nextEventId_++;
    if (e.time == 0) e.time = NowUnix();
    events_.push_back(std::move(e));
    while (events_.size() > kMaxEvents) events_.pop_front();
}

TrackerEvent* Tracker::FindEvent(int64_t id) {
    for (auto it = events_.rbegin(); it != events_.rend(); ++it)
        if (it->id == id) return &*it;
    return nullptr;
}

TrackerEvent Tracker::PlayerEvent(EventType type, uint64_t sid, const std::string& name, int64_t encounterId) {
    TrackerEvent e;
    e.type = type;
    e.steamId = sid;
    e.name = name;
    PlayerInfo info;
    if (db_.GetPlayer(sid, info)) {
        e.sessions = info.sessions;
        e.banned = info.vacBans > 0 || info.gameBans > 0 || info.communityBanned;
        e.hasNote = !info.note.empty();
        e.tags = info.tags;
        e.trust = info.trust;
        e.isFriend = info.isFriend;
    }
    e.previousSeen = db_.PreviousEncounterEnd(sid, encounterId);
    return e;
}

void Tracker::OnSnapshot(const StatusSnapshot& s) {
    // A player list without its header (hostname / map) is a cut-off status: ignore it,
    // otherwise the empty server name would look like a different game.
    if (s.connected && s.hostname.empty() && s.map.empty()) return;
    int64_t now = NowUnix();
    LobbyState lobby;
    lobby.updated = now;
    lobby.inGame = s.connected;
    lobby.hostname = s.hostname;
    lobby.address = s.address;
    lobby.map = s.map;

    std::string server = s.hostname + " | " + s.address;
    std::vector<uint64_t> toFetch;
    std::unordered_map<uint64_t, std::string> renamed;   // players whose name changed since we last saw them
    bool newGame = false;

    std::lock_guard<std::mutex> lk(mu_);

    // ---- games and encounters (database)
    if (s.connected) {
        int chapter = 0;
        std::string campaign = s.map.empty() ? gameCampaign_ : CampaignKey(gd_, s.map, &chapter);
        bool restarted = chapter > 0 && gameChapter_ > 0 && chapter < gameChapter_;
        newGame = gameId_ == 0 || server != gameServer_ || now - gameLastSeen_ > kReconnectGrace ||
                  campaign != gameCampaign_ || restarted;
        if (newGame) {
            gameId_ = db_.StartGame(server, s.hostname, campaign, s.map, now);
            gameStart_ = now;
            gameServer_ = server;
            gameCampaign_ = campaign;
            gameChapter_ = 0;
            active_.clear();   // everyone still here starts a new game together
        } else {
            db_.ExtendGame(gameId_, s.map, now);
        }
        if (chapter > 0) gameChapter_ = chapter;
        gameLastSeen_ = now;
        lobby.gameId = gameId_;
        lobby.gameStart = gameStart_;

        for (const StatusPlayer& p : s.players) {
            if (p.bot) { lobby.bots++; continue; }
            if (p.steamId == 0) continue;
            bool self = p.steamId == self_;
            if (self) selfName_ = p.name;

            std::string previous = db_.TouchPlayer(p.steamId, p.name, now);
            if (!previous.empty()) renamed[p.steamId] = previous;
            db_.AddGamePlayer(gameId_, p.steamId, p.name, now);

            auto it = active_.find(p.steamId);
            if (it != active_.end() && it->second.gameId == gameId_) {
                int64_t gap = now - it->second.lastSeen;
                db_.ExtendEncounter(it->second.encounterId, p.steamId, s.map, now, gap <= kSessionGap ? gap : 0);
                it->second.lastSeen = now;
            } else {
                Active a;
                a.encounterId = db_.StartEncounter(p.steamId, server, s.map, now, gameId_);
                a.gameId = gameId_;
                a.lastSeen = now;
                active_[p.steamId] = a;

                PlayerInfo info;
                if (!db_.GetPlayer(p.steamId, info) || now - info.fetchedAt > kProfileMaxAge)
                    toFetch.push_back(p.steamId);
            }
            if (self) continue;   // you're recorded too, but not listed or announced
            lobby.players.push_back({p.steamId, p.name, active_[p.steamId].encounterId});
        }
    }

    // ---- events
    auto withPreviousName = [&](TrackerEvent e) {
        auto r = renamed.find(e.steamId);
        if (r != renamed.end()) e.previousName = r->second;
        return e;
    };
    if (!s.connected) {
        // Map loads can briefly look like this; only report it if we stay out.
        if (wasInGame_ && now - lastInGame_ > kReconnectGrace) {
            TrackerEvent e;
            e.type = EventType::Info;
            e.text = "Left the server";
            Push(e);
            present_.clear();
            wasInGame_ = false;
        }
        // A join that never got anywhere (cancelled, failed)
        if (joiningAt_ && now - joiningAt_ > 60) {
            joiningAt_ = bannerAt_ = 0;
            joinEventId_ = 0;
        }
    } else {
        bool sameServer = !lastServer_.empty() && server == lastServer_ && now - lastInGame_ <= kReconnectGrace;
        if (!sameServer || joiningAt_) {
            // The "Joining" event from the console becomes "Joined", now with the server's real name.
            TrackerEvent* je = joinEventId_ ? FindEvent(joinEventId_) : nullptr;
            if (!je || !je->connecting || now - je->time > 300) {
                TrackerEvent e;
                e.type = EventType::Server;
                Push(e);
                je = &events_.back();
            }
            if (!s.hostname.empty()) je->text = s.hostname;
            if (je->address.empty()) je->address = s.address;
            if (!s.map.empty()) je->map = MapText(s.map);
            je->connecting = false;
            je->cjk = HasCjk(je->text);
            je->time = now;
            joinEventId_ = 0;
            joiningAt_ = bannerAt_ = 0;
        }
        if (!sameServer) {
            present_.clear();
            mapChangedAt_ = now;
            for (const LobbyPlayer& lp : lobby.players) {
                Push(withPreviousName(PlayerEvent(EventType::Present, lp.steamId, lp.name, lp.encounterId)));
                present_[lp.steamId] = {lp.name, now};
            }
        } else {
            if (newGame) {
                TrackerEvent e;
                e.type = EventType::Game;
                e.text = MapText(s.map);
                Push(e);
                mapChangedAt_ = now;
            } else if (!s.map.empty() && s.map != lastMap_) {
                TrackerEvent e;
                e.type = EventType::Map;
                e.text = MapText(s.map);
                Push(e);
                mapChangedAt_ = now;
            }
            std::unordered_set<uint64_t> seen;
            for (const LobbyPlayer& lp : lobby.players) {
                seen.insert(lp.steamId);
                auto it = present_.find(lp.steamId);
                if (it == present_.end()) {
                    Push(withPreviousName(PlayerEvent(EventType::Join, lp.steamId, lp.name, lp.encounterId)));
                    present_[lp.steamId] = {lp.name, now};
                } else {
                    if (it->second.name != lp.name) {
                        TrackerEvent e = PlayerEvent(EventType::Rename, lp.steamId, lp.name, lp.encounterId);
                        e.previousName = it->second.name;
                        Push(e);
                    }
                    it->second.name = lp.name;
                    it->second.lastSeen = now;
                }
            }
            int64_t patience = now - mapChangedAt_ < kMapChangeWindow ? kLeaveAfterMapChange : kLeaveAfter;
            for (auto it = present_.begin(); it != present_.end();) {
                if (!seen.count(it->first) && now - it->second.lastSeen >= patience) {
                    TrackerEvent e;
                    e.type = EventType::Leave;
                    e.steamId = it->first;
                    e.name = it->second.name;
                    Push(e);
                    it = present_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        wasInGame_ = true;
        lastInGame_ = now;
        lastServer_ = server;
        if (!s.map.empty()) lastMap_ = s.map;
    }

    lobby_ = std::move(lobby);
    for (uint64_t sid : toFetch) fetcher_.Enqueue(sid);   // takes only the fetcher's own lock
}

// ---------------------------------------------------------------- joining a server
//
// While connecting, before the map loads, the console shows:
//   Connecting to 1.2.3.4:27015...
//   Connected to 1.2.3.4:27015
//
//   Left 4 Dead 2                (game description; servers can change it)
//   Map: c2m1_highway
//   Players: 3 / 8
//   Build: ...
//   Server Number: 2
// The real server name comes from `status`, which is asked for every second while joining.

static bool StartsWith(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// "1.2.3.4:27015..." or "public(1.2.3.4:27015)..." -> "1.2.3.4:27015"
static std::string ConnectAddress(std::string s) {
    s = Trim(s);
    while (!s.empty() && s.back() == '.') s.pop_back();
    size_t open = s.find('('), close = s.rfind(')');
    if (open != std::string::npos && close != std::string::npos && close > open) s = s.substr(open + 1, close - open - 1);
    return Trim(s);
}

bool Tracker::OnConnectLine(const std::string& line, bool* started) {
    int64_t now = NowUnix();
    bool connecting = StartsWith(line, "Connecting to ");
    if (connecting || StartsWith(line, "Connected to ")) {
        std::string addr = ConnectAddress(line.substr(connecting ? 14 : 13));
        bool sameJoin = joiningAt_ && now - joiningAt_ <= 60 && (!connecting || addr == joiningAddress_);
        if (!sameJoin) {
            joiningName_.clear();
            joiningMap_.clear();
            joinEventId_ = 0;
        }
        joiningAt_ = now;
        if (!addr.empty()) joiningAddress_ = connectAddress_ = addr;
        bannerAt_ = connecting ? 0 : now;
        bannerHasName_ = false;
        UpdateJoinEvent();
        *started = true;
        return true;
    }
    if (!bannerAt_ || now - bannerAt_ > 15) return false;
    if (StartsWith(line, "Map:")) {
        std::string m = Trim(line.substr(4));
        joiningMap_ = m.substr(0, m.find_first_of(" \t"));
        bannerHasName_ = true;
        UpdateJoinEvent();
        return true;
    }
    if (StartsWith(line, "Players:") || StartsWith(line, "Build:")) return true;
    if (StartsWith(line, "Server Number:")) {
        bannerAt_ = 0;
        return true;
    }
    if (!bannerHasName_) {   // the line before "Map:": the game description
        bannerHasName_ = true;
        if (line != "Left 4 Dead 2" && joiningName_.empty()) {
            joiningName_ = line;
            UpdateJoinEvent();
        }
        return true;
    }
    return false;
}

void Tracker::UpdateJoinEvent() {
    TrackerEvent* e = joinEventId_ ? FindEvent(joinEventId_) : nullptr;
    if (!e) {
        TrackerEvent n;
        n.type = EventType::Server;
        Push(n);
        e = &events_.back();
        joinEventId_ = e->id;
    }
    e->connecting = true;
    e->text = joiningName_;
    e->address = joiningAddress_;
    e->map = joiningMap_.empty() ? "" : MapText(joiningMap_);
    e->cjk = HasCjk(joiningName_);
    e->time = NowUnix();
}

// ---------------------------------------------------------------- chat
//
// Chat lines look like:   Name :  message
//                         (Survivor) Name :  message
//                         *DEAD* Name :  message
// A line only counts as chat if it starts with the name of someone in the lobby (or yours).
//
// The game writes chat to its console in Latin-1 and stops at the first letter it can't write
// (ş ğ ı İ, Cyrillic, CJK, ...): the rest of the line and its line break are lost, so the next line
// is glued to it. "Kuşfolikomofoli :  selam" arrives as just "Ku", followed by whatever comes next.

static const char* kDeadPrefixes[] = {"*DEAD* ", "*SPEC* ", "*Spec* ", "*dead* "};

// How the console prints a name, and whether it stops part way.
static std::string ConsoleForm(const std::string& name, bool* cut) {
    std::string latin1;
    *cut = false;
    for (size_t i = 0; i < name.size();) {
        uint32_t cp = NextCodePoint(name, i);
        if (cp > 0xFF) { *cut = true; break; }
        latin1 += (char)cp;
    }
    return FixTextEncoding(latin1);   // read back the way the netcon reader reads it
}

// Where a second chat line starts inside `text` (glued to a cut-off one before it); npos if none.
// Inside a line only the exact "Name :  " form counts, so ordinary messages aren't split.
static size_t FindGluedChat(const std::string& text, const std::vector<Tracker::ChatName>& names) {
    size_t best = std::string::npos;
    for (const auto& n : names) {
        if (n.fragment || n.form.empty()) continue;
        for (size_t q = text.find(n.form, 1); q != std::string::npos && q < best; q = text.find(n.form, q + 1)) {
            size_t p = q + n.form.size();
            if (p >= text.size() || text[p] != ' ') continue;
            while (p < text.size() && text[p] == ' ') ++p;
            if (text.compare(p, 3, ":  ") != 0) continue;
            size_t start = q;   // take a "(Survivor) " / "*DEAD* " right before the name along
            for (bool again = true; again;) {
                again = false;
                if (start >= 2 && text[start - 1] == ' ' && text[start - 2] == ')') {
                    size_t open = text.rfind('(', start - 2);
                    if (open != std::string::npos && start - 2 - open < 24) { start = open; again = true; }
                }
                for (const char* pre : kDeadPrefixes) {
                    size_t len = strlen(pre);
                    if (start >= len && text.compare(start - len, len, pre) == 0) { start -= len; again = true; }
                }
            }
            if (start > 0 && start < best) best = start;
            break;
        }
    }
    return best;
}

bool Tracker::OnConsoleLine(const std::string& raw, bool cut) {
    std::string line;
    line.reserve(raw.size());
    for (char c : raw)
        if ((unsigned char)c >= 0x20 || c == '\t') line += c;
    line = Trim(line);
    if (line.empty()) return false;

    std::lock_guard<std::mutex> lk(mu_);
    bool started = false;
    if (OnConnectLine(line, &started)) return started;
    if (!wasInGame_ || line[0] == '#') return false;

    std::vector<ChatName> names;
    auto add = [&](uint64_t sid, const std::string& name) {
        if (name.empty()) return;
        names.push_back({sid, name, name, false});
        bool partial = false;
        std::string form = ConsoleForm(name, &partial);
        if (form != name) names.push_back({sid, name, form, partial});
    };
    for (const auto& [sid, pr] : present_) add(sid, pr.name);
    if (self_) add(self_, selfName_);

    std::string text = line;
    for (;;) {
        size_t glued = FindGluedChat(text, names);
        if (glued == std::string::npos) {
            OnChatPiece(text, cut, names);
            break;
        }
        OnChatPiece(text.substr(0, glued), true, names);
        text = text.substr(glued);
    }
    return false;
}

void Tracker::OnChatPiece(std::string piece, bool cut, const std::vector<ChatName>& names) {
    piece = Trim(piece);
    bool team = false, prefixed = false;
    for (bool again = true; again;) {
        again = false;
        for (const char* pre : kDeadPrefixes) {
            size_t n = strlen(pre) - 1;   // without the space: Trim takes care of it
            if (piece.compare(0, n, pre, n) == 0) { piece = Trim(piece.substr(n)); again = prefixed = true; }
        }
        if (!piece.empty() && piece[0] == '(') {
            size_t close = piece.find(')');
            if (close != std::string::npos && close < 24) {
                piece = Trim(piece.substr(close + 1));
                team = again = prefixed = true;
            }
        }
    }

    // A whole name: "Name  :  message" (any amount of whitespace before the colon)
    const ChatName* best = nullptr;
    size_t bestColon = 0;
    for (const ChatName& n : names) {
        if (n.fragment || n.form.empty() || (best && n.form.size() <= best->form.size())) continue;
        if (piece.compare(0, n.form.size(), n.form) != 0) continue;
        size_t pos = n.form.size();
        if (pos >= piece.size() || (piece[pos] != ' ' && piece[pos] != '\t')) continue;
        while (pos < piece.size() && (piece[pos] == ' ' || piece[pos] == '\t')) ++pos;
        if (pos >= piece.size() || piece[pos] != ':') continue;
        best = &n;
        bestColon = pos;
    }
    if (best) {
        std::string message = Trim(piece.substr(bestColon + 1));
        if (!message.empty() || cut) AddChat(best->steamId, best->name, message, team, cut);
        return;
    }

    // Only the start of a name the game couldn't print: we know who wrote, but not what.
    // A whole console line this short is rare enough; when it isn't marked as cut, ask for a bit more.
    if (piece.empty() ? !prefixed : (!cut && piece.size() < 3)) return;
    const ChatName* who = nullptr;
    for (const ChatName& n : names) {
        if (!n.fragment || Trim(n.form) != piece) continue;
        if (who && who->steamId != n.steamId) return;   // ambiguous
        who = &n;
    }
    if (who) AddChat(who->steamId, who->name, "", team, true);
}

void Tracker::AddChat(uint64_t sid, const std::string& name, const std::string& message, bool team, bool cut) {
    ChatEntry c;
    c.steamId = sid;
    c.name = name;
    if (message.empty()) c.message = "[unreadable: the game can't print letters like \xC5\x9F \xC4\x9F \xC4\xB1]";
    else c.message = cut ? message + " [...]" : message;
    c.team = team;
    c.time = NowUnix();
    c.server = lastServer_;
    c.map = lastMap_;
    c.gameId = gameId_;
    db_.AddChat(c);

    TrackerEvent e;
    e.type = EventType::Chat;
    e.steamId = sid;
    e.name = name;
    e.text = message;
    e.team = team;
    e.self = sid == self_;
    e.cut = cut;
    Push(e);
}
