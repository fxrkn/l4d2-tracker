// Lobbies feature: the public lobby browser, and "who's playing" in a lobby (experimental).
//
// Files: features\lobbies\feature.ini and l4d2-lobbies.exe (built by build-files.bat in this folder).
// Settings in config.ini: lobbies.distance, lobbies.official_only, lobbies.finder, lobbies.finder_checks/hits.

#include "app.h"
#include "browser.h"
#include "i18n.h"
#include "serverfind.h"
#include "util.h"

#include <algorithm>

static const char* kLobbyModes[] = {N_("All modes"), N_("Campaign"), N_("Realism"), N_("Versus"), N_("Survival"), N_("Scavenge"), N_("Other")};
static const char* kLobbyModeKeys[] = {"", "coop", "realism", "versus", "survival", "scavenge", "*"};
static const char* kLobbyDifficulties[] = {N_("Any difficulty"), N_("Easy"), N_("Normal"), N_("Advanced"), N_("Expert")};
static const char* kLobbyDifficultyKeys[] = {"", "easy", "normal", "hard", "impossible"};

static const char* LobbyModeName(const std::string& mode) {
    for (int i = 1; i < 6; ++i)
        if (mode == kLobbyModeKeys[i]) return T(kLobbyModes[i]);
    return mode.rfind("mutation", 0) == 0 ? T("Mutation") : T("Other");
}

static const char* LobbyDifficultyName(const std::string& d) {
    for (int i = 1; i < 5; ++i)
        if (d == kLobbyDifficultyKeys[i]) return T(kLobbyDifficulties[i]);
    return d.empty() ? "-" : "?";
}

static std::string LobbyCampaignText(const App& a, const LobbyInfo& l) {
    std::string title;
    if (l.campaign.rfind("L4D2C", 0) == 0 || FindCampaign(a, l.campaign)) title = CampaignTitle(a, l.campaign);
    else if (!l.displayTitle.empty() && l.displayTitle[0] != '#') title = l.displayTitle;
    else title = l.campaign.empty() ? std::string(T("Unknown campaign")) : l.campaign;
    if (l.chapter > 0) {
        const Campaign* c = FindCampaign(a, l.campaign);
        title += "  -  " + Fmt(T("chapter %d"), l.chapter);
        if (c && !c->chapters.empty()) title += "/" + std::to_string(c->chapters.size());
    }
    return title;
}

static std::string GameBinDir(const App& a) {
    std::string dir = GameDataReady(a) ? a.gameData.GameDir() : (!a.cfg.gameDir.empty() ? a.cfg.gameDir : FindL4D2Dir());
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    return dir.empty() ? "" : dir + "\\bin";
}

// One candidate server: its name, then who is on it.
static void DrawFinderServer(const FinderServer& s, bool single) {
    ImGui::TextWrapped("%s", s.name.c_str());
    ImGui::TextDisabled("%s  |  %d ms", s.addr.c_str(), s.ping);
    if (!s.listed) {
        ImGui::TextDisabled(T("The server didn't list its players."));
        return;
    }
    if (s.players.empty()) {
        ImGui::TextDisabled(T("Nobody listed yet (still connecting)."));
        return;
    }
    if (single) {
        if (ImGui::BeginTable("players", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(T("Name"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(T("Score"), ImGuiTableColumnFlags_WidthFixed, S(70));
            ImGui::TableSetupColumn(T("On the server"), ImGuiTableColumnFlags_WidthFixed, S(110));
            ImGui::TableHeadersRow();
            for (const ServerPlayer& p : s.players) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(p.name.c_str());
                ImGui::TableNextColumn();
                ImGui::Text("%d", p.score);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", FormatDuration((int64_t)p.seconds).c_str());
            }
            ImGui::EndTable();
        }
        return;
    }
    // Several candidates: names on one wrapped line each
    std::string line;
    for (const ServerPlayer& p : s.players) {
        if (!line.empty()) line += "   ";
        line += p.name + " (" + FormatDuration((int64_t)p.seconds) + ")";
    }
    ImGui::Indent();
    ImGui::TextWrapped("%s", line.c_str());
    ImGui::Unindent();
}

class LobbiesFeature : public Feature {
public:
    const char* Id() const override { return "lobbies"; }
    const char* TabTitle() const override { return N_("Lobbies###lobbies"); }

    void Load(App& a, const std::string& dir) override {
        helperExe_ = dir + "\\l4d2-lobbies.exe";
        distance_ = std::clamp(a.cfg.GetInt("lobbies.distance", 1), 1, 3);
        officialOnly_ = a.cfg.GetBool("lobbies.official_only", true);
        finderOn_ = a.cfg.GetBool("lobbies.finder", false);
        finderChecks_ = a.cfg.GetInt("lobbies.finder_checks", 0);
        finderHits_ = a.cfg.GetInt("lobbies.finder_hits", 0);
    }

    void Update(App& a) override {
        lobbies_ = browser_.Lobbies();
        lobbiesAt_ = browser_.UpdatedAt();
        activePlayers_ = browser_.ActivePlayers();
        error_ = browser_.Error();
        finderStatus_ = finder_.Status();
        if (finderStatus_.phase != FinderPhase::Off && !finderOn_) {   // turned off in the settings
            finder_.Stop();
            finderStatus_ = finder_.Status();
        }
        // Joined a lobby whose probable server we had: did the game land there?
        const LobbyState& g = a.lobby;
        if (checkAt_ && NowUnix() - checkAt_ > 180) checkAt_ = 0;
        if (checkAt_ && g.inGame && g.updated >= checkAt_ && g.connectAddress + "|" + g.address != checkFrom_) {
            bool hit = g.connectAddress == checkAddr_ || g.address == checkAddr_;
            finderChecks_++;
            if (hit) finderHits_++;
            checkAt_ = 0;
            Save(a);
            Toast(a, hit ? T("The probable server was right.") : T("The probable server was wrong."));
        }
    }

    void Stop(App&) override {
        finder_.Stop();
        finderStatus_ = finder_.Status();
        selected_ = 0;
    }

    void DrawSettings(App& a) override {
        if (ImGui::Checkbox(T("Who's playing in a lobby"), &finderOn_)) Save(a);
        ImGui::SameLine();
        ImGui::TextColored(kYellow, T("EXPERIMENTAL"));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(T("Lobbies: a lobby's probable server and who is on it. It is a guess and can be wrong."));
    }

    void DrawTab(App& a) override;

private:
    void Save(App& a) {
        a.cfg.SetInt("lobbies.distance", distance_);
        a.cfg.SetBool("lobbies.official_only", officialOnly_);
        a.cfg.SetBool("lobbies.finder", finderOn_);
        a.cfg.SetInt("lobbies.finder_checks", finderChecks_);
        a.cfg.SetInt("lobbies.finder_hits", finderHits_);
        SaveConfigSoon(a);
    }

    void Refresh(App& a) {
        lastTry_ = NowSec();
        browser_.Refresh(helperExe_, GameBinDir(a), distance_);
    }

    void StartFinder(App& a, const LobbyInfo& l);
    void DrawFinderPanel(App& a, const LobbyInfo* selected);
    void Join(App& a, const LobbyInfo& l);
    bool DrawDetail(App& a, const LobbyInfo& l, bool listed);

    // Settings
    std::string helperExe_;
    int distance_ = 1;            // search range: 1 nearby, 2 far, 3 worldwide
    bool officialOnly_ = true;
    bool finderOn_ = false;       // experimental: who's playing in a lobby
    int finderChecks_ = 0;        // probable servers checked when you joined, and how many were right
    int finderHits_ = 0;

    // The list
    LobbyBrowser browser_;
    std::vector<LobbyInfo> lobbies_;
    int64_t lobbiesAt_ = 0;
    int activePlayers_ = -1;      // everyone playing L4D2 now, from Steam
    std::string error_;
    int mode_ = 0;                // index into kLobbyModes
    int difficulty_ = 0;          // index into kLobbyDifficulties
    bool hideFull_ = true;
    bool hideMenu_ = false;
    char search_[64] = {};
    double lastTry_ = -1000;
    LobbyInfo gatewayConfirm_;    // lobby waiting for "join anyway"
    uint64_t selected_ = 0;
    LobbyInfo selectedInfo_;      // its last known data, for the panel

    // "Who's playing": the probable server of one lobby
    ServerFinder finder_;
    FinderStatus finderStatus_;
    std::string finderTitle_;     // the lobby's line, for the panel
    std::string checkAddr_;       // probable server of a lobby you just joined, checked against the console
    std::string checkFrom_;       // the server you were on when you joined it
    int64_t checkAt_ = 0;
};

REGISTER_FEATURE(LobbiesFeature);

void LobbiesFeature::StartFinder(App& a, const LobbyInfo& l) {
    FinderRequest r;
    r.lobby = l;
    if (GameDataReady(a))
        for (const Campaign& c : a.gameData.Campaigns()) {
            std::vector<std::string>& maps = r.chapters[c.key];
            for (const Chapter& ch : c.chapters) maps.push_back(ch.map);
        }
    r.helperExe = helperExe_;
    r.gameBinDir = GameBinDir(a);
    r.apiKey = a.cfg.apiKey;
    // The search range decides how far the lobby's server can be
    r.maxPing = distance_ <= 1 ? 150 : distance_ == 2 ? 250 : 0;
    finderTitle_ = LobbyCampaignText(a, l);
    finder_.Start(std::move(r));
    finderStatus_ = finder_.Status();
}

void LobbiesFeature::DrawFinderPanel(App& a, const LobbyInfo* selected) {
    const FinderStatus& f = finderStatus_;
    bool running = f.phase != FinderPhase::Off && f.phase != FinderPhase::Failed;
    bool mine = selected && f.lobbyId == selected->id;

    ImGui::TextUnformatted(T("Who's playing"));
    ImGui::SameLine();
    ImGui::TextColored(kYellow, T("EXPERIMENTAL"));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(T("Works out the lobby's server and asks it who is on it. It is a guess and can be wrong."));
    if (finderChecks_ > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled(T("| right %d of %d times"), finderHits_, finderChecks_);
    }

    if (selected && !mine) {
        // Another lobby (or none) is being looked into: offer this one
        bool noKey = a.cfg.apiKey.empty();
        ImGui::BeginDisabled(noKey);
        if (ImGui::Button(T("Find who's playing"))) StartFinder(a, *selected);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip(T("Steam shows you in Left 4 Dead 2 while it runs."));
        if (noKey) {
            ImGui::SameLine();
            ImGui::TextDisabled(T("Needs the Steam API key (Settings > Steam)."));
        }
        if (!running) return;
        ImGui::SameLine();
        ImGui::TextDisabled(T("(still looking into %s)"), finderTitle_.c_str());
        return;
    }

    if (running) {
        int64_t secs = std::max<int64_t>(0, NowUnix() - f.startedAt);
        if (ImGui::SmallButton(T("Stop"))) {
            finder_.Stop();
            finderStatus_ = finder_.Status();
            return;
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%d:%02d", (int)(secs / 60), (int)(secs % 60));
    }
    ImGui::PushTextWrapPos(0);
    switch (f.phase) {
        case FinderPhase::Starting: ImGui::TextColored(kYellow, T("Reading the lobby...")); break;
        case FinderPhase::Waiting:
            ImGui::TextColored(kYellow, "%s", f.reason == FinderReason::NotStarted ? T("The lobby hasn't started a game yet.")
                                                                                   : T("No matching server yet, trying again..."));
            break;
        case FinderPhase::Searching:
            ImGui::TextColored(kYellow, T("Guess: %d possible servers, narrowing down as the lobby changes..."), f.candidates);
            break;
        case FinderPhase::Found:
            ImGui::TextColored(kGreen, T("Guess: probably this server"));
            break;
        case FinderPhase::Failed: {
            const char* why = f.reason == FinderReason::NoKey        ? T("Needs the Steam API key (Settings > Steam).")
                              : f.reason == FinderReason::UnknownMap ? T("Unknown map (a custom campaign?).")
                              : f.reason == FinderReason::LobbyGone  ? T("The lobby is gone.")
                              : f.reason == FinderReason::TimedOut   ? T("Gave up after 15 minutes.")
                                                                     : T("Couldn't read the lobby.");
            ImGui::TextColored(kRed, "%s", why);
            if (selected) {
                ImGui::SameLine();
                if (ImGui::SmallButton(T("Try again"))) StartFinder(a, *selected);
            }
            break;
        }
        default: break;
    }
    ImGui::PopTextWrapPos();

    if (f.servers.empty()) return;
    ImGui::BeginChild("candidates", ImVec2(0, 0));
    bool single = f.phase == FinderPhase::Found;
    for (size_t i = 0; i < f.servers.size(); ++i) {
        ImGui::PushID((int)i);
        if (i > 0) ImGui::Separator();
        DrawFinderServer(f.servers[i], single);
        ImGui::PopID();
    }
    if (!single && f.candidates > (int)f.servers.size())
        ImGui::TextDisabled(T("...and %d more"), f.candidates - (int)f.servers.size());
    ImGui::EndChild();
}

void LobbiesFeature::Join(App& a, const LobbyInfo& l) {
    // The game's own way in: Steam hands the lobby to the running game (or starts it).
    OpenUrl("steam://joinlobby/550/" + std::to_string(l.id));
    Toast(a, T("Joining the lobby through Steam..."));
    // We had a probable server for it: the console will tell where the game really goes
    if (finderStatus_.lobbyId == l.id && finderStatus_.phase == FinderPhase::Found && !finderStatus_.servers.empty()) {
        checkAddr_ = finderStatus_.servers[0].addr;
        checkFrom_ = a.lobby.inGame ? a.lobby.connectAddress + "|" + a.lobby.address : std::string();
        checkAt_ = NowUnix();
    }
}

// Left panel of the tab: the selected lobby, and who's playing in it.
// Returns true when joining needs the "not a Valve server" confirmation.
bool LobbiesFeature::DrawDetail(App& a, const LobbyInfo& l, bool listed) {
    bool confirm = false;
    const Campaign* c = FindCampaign(a, l.campaign);
    std::string map = c && l.chapter > 0 && l.chapter <= (int)c->chapters.size() ? c->chapters[l.chapter - 1].map : "";

    // Picture of the chapter (official campaigns; addons have none in the game files)
    float w = ImGui::GetContentRegionAvail().x;
    ImVec2 top = ImGui::GetCursorScreenPos();
    if (c) DrawPicture(a, MapPictures(a, map, l.campaign), ImVec2(w, w / 2));
    ImVec2 after = ImGui::GetCursorPos();
    ImGui::SetCursorScreenPos(ImVec2(top.x + w - S(22), top.y + S(2)));
    if (ImGui::SmallButton("x")) {
        if (finderStatus_.lobbyId == l.id) finder_.Stop();
        selected_ = 0;
    }
    ImGui::SetCursorPos(after);

    ImGui::TextUnformatted(LobbyCampaignText(a, l).c_str());
    if (c) DrawChapterBoxes(a, l.campaign, "", map, S(10));
    if (!l.addonAuthor.empty()) ImGui::TextDisabled(T("By %s"), l.addonAuthor.c_str());
    if (!l.workshopId.empty() && ImGui::SmallButton(T("Workshop page")))
        OpenUrl("https://steamcommunity.com/sharedfiles/filedetails/?id=" + l.workshopId);

    ImGui::TextDisabled("%s  |  %s  |  %d/%d", LobbyModeName(l.mode), LobbyDifficultyName(l.difficulty), l.members, l.limit);
    if (!listed) {
        ImGui::TextColored(kYellow, T("Not in the list any more."));
    } else {
        bool full = l.limit > 0 && l.members >= l.limit;
        ImGui::BeginDisabled(full);
        if (ImGui::Button(T("Join"))) {
            if (l.gateway || l.server != "official") {
                gatewayConfirm_ = l;
                confirm = true;
            } else {
                Join(a, l);
            }
        }
        ImGui::EndDisabled();
    }

    if (finderOn_) {
        ImGui::Spacing();
        ImGui::Separator();
        DrawFinderPanel(a, &l);
    }
    return confirm;
}

void LobbiesFeature::DrawTab(App& a) {
    bool busy = browser_.Busy();
    if (!busy && NowSec() - lastTry_ > 90) Refresh(a);   // on opening, then every 1.5 min

    ImGui::BeginDisabled(busy);
    if (ImGui::Button(T("Refresh"))) Refresh(a);
    ImGui::EndDisabled();
    ImGui::SameLine();
    const char* ranges[] = {T("Nearby"), T("Far"), T("Worldwide")};
    int range = distance_ - 1;
    ImGui::SetNextItemWidth(S(120));
    if (ImGui::Combo("##range", &range, ranges, 3)) {
        distance_ = range + 1;
        Save(a);
        if (!busy) Refresh(a);
    }
    ImGui::SameLine();
    if (busy) ImGui::TextColored(kYellow, T("Searching..."));
    else if (lobbiesAt_) {
        int inLobbies = 0;
        for (const LobbyInfo& l : lobbies_) inLobbies += l.members;
        ImGui::TextDisabled(T("%d public lobbies, %d players in them, %s"), (int)lobbies_.size(), inLobbies,
                            FormatAgo(lobbiesAt_).c_str());
    }
    if (activePlayers_ >= 0) {
        ImGui::SameLine();
        ImGui::TextColored(kGreen, T("%s playing L4D2 now"), ThousandsText(activePlayers_).c_str());
    }
    if (!error_.empty()) ImGui::TextColored(kRed, "%s", error_.c_str());

    if (ImGui::Checkbox(T("Official servers only"), &officialOnly_)) Save(a);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(T("Valve's own servers. Off: also community (dedicated) servers and games hosted on a player's PC."));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(130));
    ComboT("##mode", &mode_, kLobbyModes, IM_ARRAYSIZE(kLobbyModes));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(130));
    ComboT("##difficulty", &difficulty_, kLobbyDifficulties, IM_ARRAYSIZE(kLobbyDifficulties));
    ImGui::SameLine();
    ImGui::Checkbox(T("Hide full"), &hideFull_);
    ImGui::SameLine();
    ImGui::Checkbox(T("Hide not started"), &hideMenu_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(S(180));
    ImGui::InputTextWithHint("##lobbysearch", T("campaign..."), search_, sizeof(search_));

    std::string search = ToLowerAscii(Trim(search_));
    std::vector<std::pair<const LobbyInfo*, std::string>> rows;   // lobby, campaign text
    for (const LobbyInfo& l : lobbies_) {
        if (officialOnly_ && l.server != "official") continue;
        if (mode_ == 6) {
            bool known = false;
            for (int i = 1; i < 6; ++i) known |= l.mode == kLobbyModeKeys[i];
            if (known) continue;
        } else if (mode_ > 0 && l.mode != kLobbyModeKeys[mode_]) continue;
        if (difficulty_ > 0 && l.difficulty != kLobbyDifficultyKeys[difficulty_]) continue;
        if (hideFull_ && l.limit > 0 && l.members >= l.limit) continue;
        if (hideMenu_ && l.state == "lobby") continue;
        std::string text = LobbyCampaignText(a, l);
        if (!search.empty() && ToLowerAscii(text).find(search) == std::string::npos) continue;
        rows.push_back({&l, text});
    }
    // Games you can get into first, then the fuller ones
    std::stable_sort(rows.begin(), rows.end(), [](const auto& x, const auto& y) {
        bool xo = x.first->members < x.first->limit, yo = y.first->members < y.first->limit;
        if (xo != yo) return xo;
        return x.first->members > y.first->members;
    });

    ImGui::Spacing();
    bool openConfirm = false;
#ifdef UI_TEST
    // Test builds: TRACKER_TEST_FINDER=1 looks into the first official lobby with 2+ players in a game
    static bool finderTested = false;
    if (!finderTested && !lobbies_.empty() && GetEnvironmentVariableA("TRACKER_TEST_FINDER", nullptr, 0)) {
        finderTested = true;
        for (const LobbyInfo& l : lobbies_)
            if (l.server == "official" && l.state == "game" && l.members >= 2) {
                selected_ = l.id;
                StartFinder(a, l);
                break;
            }
    }
#endif
    // The selected lobby gets a panel on the left; it stays after a refresh that no longer lists it
    bool listed = false;
    for (const LobbyInfo& l : lobbies_)
        if (l.id == selected_) {
            selectedInfo_ = l;
            listed = true;
        }
    if (selected_ && selectedInfo_.id == selected_) {
        ImGui::BeginChild("lobbydetail", ImVec2(S(380), 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        openConfirm |= DrawDetail(a, selectedInfo_, listed);
        ImGui::EndChild();
        ImGui::SameLine();
    }
    ImGui::BeginChild("lobbylist");
    if (rows.empty()) {
        if (!busy && lobbiesAt_) ImGui::TextDisabled(T("No public lobby matches. Try another range or fewer filters."));
    } else if (ImGui::BeginTable("lobbies", 6,
                                 ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(T("Campaign"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(T("Mode"), ImGuiTableColumnFlags_WidthFixed, S(90));
        ImGui::TableSetupColumn(T("Difficulty"), ImGuiTableColumnFlags_WidthFixed, S(90));
        ImGui::TableSetupColumn(T("Players"), ImGuiTableColumnFlags_WidthFixed, S(70));
        ImGui::TableSetupColumn(T("Server"), ImGuiTableColumnFlags_WidthFixed, S(150));
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, S(60));
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin((int)rows.size());
        while (clipper.Step())
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const LobbyInfo* l = rows[row].first;
            const std::string& text = rows[row].second;
            ImGui::PushID((const void*)l);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            bool full = l->limit > 0 && l->members >= l->limit;
            // The whole row: a click marks it (so it can be found again after a refresh), a double click joins
            if (ImGui::Selectable("##row", selected_ == l->id,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap |
                                      ImGuiSelectableFlags_AllowDoubleClick)) {
                selected_ = l->id;
                if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !full) {
                    if (l->gateway || l->server != "official") {
                        gatewayConfirm_ = *l;
                        openConfirm = true;
                    } else {
                        Join(a, *l);
                    }
                }
            }
            ImGui::SameLine(0, 0);
            ImGui::TextUnformatted(text.c_str());
            if (l->state == "lobby") { ImGui::SameLine(); ImGui::TextDisabled(T("(not started)")); }
            else if (l->state == "finale") { ImGui::SameLine(); ImGui::TextColored(kYellow, T("finale")); }
            if (l->addon) {
                ImGui::SameLine();
                ImGui::TextColored(kYellow, T("addon"));
                if (ImGui::IsItemHovered()) {
                    ImGui::BeginTooltip();
                    ImGui::TextUnformatted(T("A custom campaign: you need the same addon to join."));
                    if (!l->addonAuthor.empty()) ImGui::Text(T("By %s"), l->addonAuthor.c_str());
                    if (!l->workshopId.empty()) ImGui::TextDisabled(T("Click to open its Workshop page."));
                    ImGui::EndTooltip();
                }
                if (!l->workshopId.empty() && ImGui::IsItemClicked())
                    OpenUrl("https://steamcommunity.com/sharedfiles/filedetails/?id=" + l->workshopId);
            }
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(LobbyModeName(l->mode));
            ImGui::TableNextColumn();
            ImGui::TextColored(l->difficulty == "impossible" ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                               LobbyDifficultyName(l->difficulty));
            ImGui::TableNextColumn();
            ImGui::TextColored(full ? kRed : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%d/%d", l->members, l->limit);
            ImGui::TableNextColumn();
            if (l->server == "official") ImGui::TextColored(kGreen, T("Official"));
            else if (l->server == "dedicated") ImGui::TextColored(kYellow, T("Community"));
            else if (l->server == "listen") ImGui::TextDisabled(T("Player's PC"));
            else ImGui::TextDisabled("%s", l->server.empty() ? "-" : l->server.c_str());
            if (l->gateway) {
                ImGui::SameLine();
                ImGui::TextColored(kRed, T("REDIRECT"));
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(T("Not a players' lobby: it sends everyone to one community server%s%s."),
                                      l->gatewayAddress.empty() ? "" : " - ", l->gatewayAddress.c_str());
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(full);
            if (ImGui::SmallButton(T("Join"))) {
                if (l->gateway || l->server != "official") {
                    gatewayConfirm_ = *l;
                    openConfirm = true;
                } else {
                    Join(a, *l);
                }
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    // Not a Valve server: one more step before joining.
    if (openConfirm) ImGui::OpenPopup(T("Join this lobby?"));
    if (ImGui::BeginPopupModal(T("Join this lobby?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const LobbyInfo& g = gatewayConfirm_;
        if (g.gateway)
            ImGui::Text(T("This lobby sends you to a community server%s%s,\nnot to a Valve server."),
                        g.gatewayAddress.empty() ? "" : ": ", g.gatewayAddress.c_str());
        else if (g.server == "listen")
            ImGui::TextUnformatted(T("This game runs on a player's own PC, not on a Valve server."));
        else
            ImGui::TextUnformatted(T("This game runs on a community server, not on a Valve server.\n"
                                   "It may have mods or plugins."));
        if (ImGui::Button(T("Join anyway"))) {
            Join(a, g);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(T("Cancel"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}
