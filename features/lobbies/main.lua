-- Lobbies: the public lobbies the game's own "find a game" sees, and who's playing in one (experimental).
--
-- The list comes from l4d2-lobbies.exe, which asks Steam through the game's own steam_api.dll and prints
-- one lobby per line (JSON). Private and friends-only games are never listed, and Join goes through the
-- lobby (steam://joinlobby) like Quick Match does.
--
-- "Who's playing" guesses a lobby's server from the outside (Steam tells it only to the lobby's members):
--   1. the servers on the lobby's map (Steam Web API), with the same mode and about the same player count;
--   2. asked directly (A2S): the same live count, and near enough (ping);
--   3. every 30 s again while the helper re-reads the lobby: a server has to keep matching as the lobby
--      moves on. One left, twice in a row: found.
-- It is a guess, and the panel says so; joining the lobby later checks it against the console.
--
-- Settings in config.ini: lobbies.distance, official_only, finder, finder_checks, finder_hits.
-- docs\features.md explains the tracker, ui, http, servers, program and json functions used here.

local T = tracker.T
local function N_(text) return text end   -- marks a text for translation; T() translates it where it is shown
local feature = { tab = N_("Lobbies") }

-- ------------------------------------------------------------------ settings

local settings = { distance = 1, official_only = true, finder = false, finder_checks = 0, finder_hits = 0 }
for name, default in pairs(settings) do settings[name] = tracker.get(name, default) end
settings.distance = math.min(math.max(math.tointeger(settings.distance) or 1, 1), 3)

local function save(...)
    for _, name in ipairs({ ... }) do tracker.set(name, settings[name]) end
end

local MODES = {
    { "", N_("All modes") }, { "coop", N_("Campaign") }, { "realism", N_("Realism") }, { "versus", N_("Versus") },
    { "survival", N_("Survival") }, { "scavenge", N_("Scavenge") }, { "*", N_("Other") },
}
local DIFFICULTIES = {
    { "", N_("Any difficulty") }, { "easy", N_("Easy") }, { "normal", N_("Normal") }, { "hard", N_("Advanced") },
    { "impossible", N_("Expert") },
}

local function mode_name(mode)
    for i = 2, 6 do
        if MODES[i][1] == mode then return T(MODES[i][2]) end
    end
    return mode:sub(1, 8) == "mutation" and T("Mutation") or T("Other")
end

local function difficulty_name(d)
    for i = 2, #DIFFICULTIES do
        if DIFFICULTIES[i][1] == d then return T(DIFFICULTIES[i][2]) end
    end
    return d == "" and "-" or "?"
end

local function labels(list)
    local out = {}
    for i, item in ipairs(list) do out[i] = T(item[2]) end
    return out
end

-- ------------------------------------------------------------------ campaigns (from the game files)

local campaigns = {}          -- key -> {key, title, chapters = {{map, name}, ...}}
local campaigns_loaded = false

local function load_campaigns()
    if campaigns_loaded or not tracker.game_data_ready() then return end
    for _, c in ipairs(tracker.campaigns()) do campaigns[c.key] = c end
    campaigns_loaded = true
end

local function campaign_text(l)
    local c = campaigns[l.campaign]
    local title
    if l.campaign:sub(1, 5) == "L4D2C" or c then
        title = tracker.campaign_title(l.campaign)
    elseif l.display_title ~= "" and l.display_title:sub(1, 1) ~= "#" then
        title = l.display_title
    elseif l.campaign == "" then
        title = T("Unknown campaign")
    else
        title = l.campaign
    end
    if l.chapter > 0 then
        title = title .. "  -  " .. string.format(T("chapter %d"), l.chapter)
        if c and #c.chapters > 0 then title = title .. "/" .. #c.chapters end
    end
    return title
end

-- The map of the lobby's chapter, nil if the campaign isn't in the game files
local function chapter_map(l)
    local c = campaigns[l.campaign]
    local ch = c and c.chapters[l.chapter]
    return ch and ch.map
end

-- ------------------------------------------------------------------ reading a lobby

-- One line of l4d2-lobbies.exe: {"lobby":"<id>","members":n,"limit":n,"data":{key: value, ...}}
local function parse_lobby(line)
    local j = json.decode(line)
    if type(j) ~= "table" or type(j.lobby) ~= "string" then return nil end
    -- Lobby keys keep the case the game wrote them in, and that varies ("game:mode" next to "Game:campaign")
    local data, gateway = {}, false
    if type(j.data) == "table" then
        for k, v in pairs(j.data) do
            if type(k) == "string" and type(v) == "string" then
                data[k:lower()] = v
                if k:sub(1, 5) == "SOTB:" then gateway = true end
            end
        end
    end
    local function get(k) return data[k:lower()] or "" end

    local l = {
        id = j.lobby,
        members = math.tointeger(j.members) or 0,
        limit = math.tointeger(j.limit) or 0,
        access = get("System:access"):lower(),
        server = get("Options:server"):lower(),
        state = get("Game:state"):lower(),
        mode = get("Game:mode"):lower(),
        difficulty = get("Game:difficulty"):lower(),
        campaign = get("Game:campaign"),
        display_title = get("Game:MissionInfo:DisplayTitle"),
        chapter = math.tointeger(tonumber(get("Game:chapter"))) or 0,
        addon = get("Game:MissionInfo:addon") == "1",
        addon_author = get("Game:DownloadInfo:Author"),
        gateway = gateway,
        gateway_address = "",
    }
    local workshop = get("Game:DownloadInfo:workshopid")
    if workshop == "" or workshop == "0" then workshop = get("Game:MissionInfo:workshopid") end
    -- It goes into a link that opens in the browser: only a real (all digits) workshop id
    l.workshop = workshop:match("^%d+$") and workshop ~= "0" and workshop or ""
    -- Members:numPlayers is the game's own count (members can include people still loading)
    local players, slots = tonumber(get("Members:numPlayers")) or 0, tonumber(get("Members:numSlots")) or 0
    if players > 0 then l.members = math.tointeger(players) or l.members end
    if slots > 0 then l.limit = math.tointeger(slots) or l.limit end
    -- A lobby that sends everyone to one community server
    local ip = math.tointeger(tonumber(get("__gameserverIP")))
    if ip then
        l.gateway = true
        l.gateway_address = string.format("%d.%d.%d.%d:%s", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255,
            ip & 255, get("__gameserverPort"))
    end
    l.text = campaign_text(l)
    return l
end

local function is_full(l) return l.limit > 0 and l.members >= l.limit end

-- ------------------------------------------------------------------ the list

local list = { lobbies = {}, updated = 0, busy = false, error = "", active_players = -1, last_try = -1000 }
local filter = { mode = 1, difficulty = 1, hide_full = true, hide_menu = false, search = "" }
local selected = nil          -- the selected lobby (its last known data: it stays after a refresh drops it)
local confirm = nil           -- lobby waiting for "join anyway"

local function refresh()
    if list.busy then return end
    list.busy = true
    list.last_try = tracker.clock()
    local found, last_note = {}, ""
    local id, why = program.start("l4d2-lobbies.exe", { "{game_bin}", settings.distance },
        function(line)
            if line:sub(1, 1) == "{" then
                local l = parse_lobby(line)
                if l and l.access == "public" then found[#found + 1] = l end   -- the odd stale private one
            elseif line ~= "" then
                last_note = line   -- its error message (Steam prints a few notes of its own too)
            end
        end,
        function(code)
            list.busy = false
            if code == 0 then
                list.lobbies, list.updated, list.error = found, tracker.now(), ""
            else
                list.error = last_note ~= "" and last_note or T("The lobby search failed.")
            end
        end)
    if not id then
        list.busy = false
        list.error = why
    end
    -- Everyone playing L4D2 right now: a public number, no key needed
    http.get("https://api.steampowered.com/ISteamUserStats/GetNumberOfCurrentPlayers/v1/?appid=550",
        function(status, body)
            local j = status == 200 and json.decode(body)
            if j and type(j.response) == "table" and j.response.result == 1 then
                list.active_players = math.tointeger(j.response.player_count) or -1
            end
        end)
end

-- ------------------------------------------------------------------ who's playing (experimental)

local ROUND_SECONDS, MAX_MINUTES, SHOWN = 30, 15, 4
local finder = nil   -- the lobby being looked into
local check = nil    -- its probable server, after you joined it: checked against the console

local function finder_stop()
    if finder and finder.program then program.stop(finder.program) end
    finder = nil
end

local function finder_fail(f, reason)
    f.phase, f.reason = "failed", reason
    if f.program then program.stop(f.program) end
    f.program = nil
end

local function finder_start(l)
    finder_stop()
    local f = {
        lobby_id = l.id, title = l.text, phase = "starting", candidates = {}, servers = {}, count = 0,
        started = tracker.now(), next_round = tracker.clock() + 4, stale = 0,
        -- The search range decides how far the lobby's server can be
        max_ping = settings.distance <= 1 and 150 or settings.distance == 2 and 250 or 0,
    }
    finder = f
    if not tracker.has_steam_key() then return finder_fail(f, "no_key") end
    -- The helper re-reads the lobby every 10 s (it never joins it)
    local id = program.start("l4d2-lobbies.exe", { "{game_bin}", "watch", l.id, "{tracker_pid}" },
        function(line)
            if line:sub(1, 1) == "{" then f.line = line end
        end)
    if not id then return finder_fail(f, "helper") end
    f.program = id
end

-- 3. Ask the best few who is on them, then show the result
local function finder_show(f, shown, found)
    local waiting = #shown
    local function done()
        f.phase = found and "found" or (f.count > 0 and "searching" or "waiting")
        f.reason = f.count == 0 and "no_servers" or nil
        f.servers = shown
        f.busy = false
        f.next_round = tracker.clock() + ROUND_SECONDS
    end
    if waiting == 0 then return done() end
    for _, s in ipairs(shown) do
        servers.players(s.addr, function(players)
            if finder ~= f then return end   -- stopped or restarted meanwhile
            s.listed = players ~= nil
            s.players = players or {}
            waiting = waiting - 1
            if waiting == 0 then done() end
        end)
    end
end

-- 2. Asked directly: the same map, the same live count, near enough
local function finder_match(f, lobby, map, addrs)
    servers.info(addrs, function(live)
        if finder ~= f then return end
        local exact, close = {}, {}
        for addr, info in pairs(live) do
            if info.map == map and (f.max_ping == 0 or info.ping <= f.max_ping) then
                if info.players == lobby.members then exact[addr] = info
                elseif math.abs(info.players - lobby.members) == 1 then close[addr] = info end
            end
        end
        local matches = next(exact) and exact or close
        -- Only servers that kept matching stay; with none left, start over from what matches now
        local kept = {}
        for addr, info in pairs(matches) do
            if f.candidates[addr] then kept[addr] = { hits = f.candidates[addr].hits + 1, info = info } end
        end
        if not next(kept) then
            for addr, info in pairs(matches) do kept[addr] = { hits = 1, info = info } end
        end
        f.candidates = kept
        local shown = {}
        for addr, c in pairs(kept) do
            shown[#shown + 1] = { addr = addr, name = c.info.name, ping = c.info.ping, hits = c.hits }
        end
        table.sort(shown, function(x, y)   -- longest matching, then closest
            if x.hits ~= y.hits then return x.hits > y.hits end
            return x.ping < y.ping
        end)
        f.count = #shown
        while #shown > SHOWN do table.remove(shown) end
        local first = shown[1]
        finder_show(f, shown, f.count == 1 and first.hits >= 2)
    end)
end

-- 1. Servers on that map in the same mode, roughly the same count (Steam's list lags a little)
local function finder_round(f)
    if tracker.now() - f.started > MAX_MINUTES * 60 then return finder_fail(f, "timed_out") end
    local lobby = f.line and parse_lobby(f.line)
    if not lobby then
        f.stale = f.stale + 1
        if f.stale >= 3 then return finder_fail(f, "helper") end
        f.next_round = tracker.clock() + ROUND_SECONDS
        return
    end
    -- A lobby that is gone keeps its last data in Steam's cache, but loses its members
    if lobby.members <= 0 then return finder_fail(f, "gone") end
    if lobby.state == "lobby" then
        f.phase, f.reason = "waiting", "not_started"
        f.next_round = tracker.clock() + ROUND_SECONDS
        return
    end
    local map = chapter_map(lobby)
    if not map then return finder_fail(f, "unknown_map") end

    f.busy = true
    local official = lobby.server == "official"
    local url = "https://api.steampowered.com/IGameServersService/GetServerList/v1/?key={steam_key}" ..
        "&limit=20000&filter=%5Cappid%5C550%5Cmap%5C" .. map:gsub("[^%w_%-]", function(c)
            return string.format("%%%02X", c:byte())
        end)
    http.get(url, function(status, body)
        if finder ~= f then return end
        local addrs, seen = {}, {}
        local function add(addr)
            if not seen[addr] then seen[addr] = true; addrs[#addrs + 1] = addr end
        end
        local j = status == 200 and json.decode(body)
        local found = j and type(j.response) == "table" and j.response.servers
        if type(found) == "table" then
            for _, s in ipairs(found) do
                if type(s) == "table" and type(s.addr) == "string" then
                    local name = type(s.name) == "string" and s.name or ""
                    local mode = (type(s.gametype) == "string" and s.gametype or ""):match("^[^,]*")
                    local players = math.tointeger(s.players) or 0
                    if (name:sub(1, 6) == "Valve ") == official and mode == lobby.mode and players > 0 and
                        math.abs(players - lobby.members) <= 1 then
                        add(s.addr)
                    end
                end
            end
        end
        for addr in pairs(f.candidates) do add(addr) end   -- still asked, even if the list hasn't caught up
        finder_match(f, lobby, map, addrs)
    end)
end

local function join(l)
    -- The game's own way in: Steam hands the lobby to the running game (or starts it)
    tracker.open_url("steam://joinlobby/550/" .. l.id)
    tracker.toast(T("Joining the lobby through Steam..."))
    -- We had a probable server for it: the console will tell where the game really goes
    if finder and finder.lobby_id == l.id and finder.phase == "found" and finder.servers[1] then
        local g = tracker.game()
        check = { addr = finder.servers[1].addr, at = tracker.now(),
                  from = g.in_game and (g.connect_address .. "|" .. g.address) or "" }
    end
end

-- Joining a lobby that isn't on a Valve server asks once more
local function join_or_confirm(l)
    if l.gateway or l.server ~= "official" then confirm = l else join(l) end
end

-- ------------------------------------------------------------------ once a second

function feature.update()
    load_campaigns()
    for _, l in ipairs(list.lobbies) do l.text = campaign_text(l) end   -- also after a language change
    if selected then selected.text = campaign_text(selected) end

    if finder and not settings.finder then finder_stop() end
    if finder and finder.phase ~= "failed" and not finder.busy and tracker.clock() >= finder.next_round then
        finder_round(finder)
    end

    -- Joined a lobby whose probable server we had: did the game land there?
    if check and tracker.now() - check.at > 180 then check = nil end
    local g = tracker.game()
    if check and g.in_game and g.updated >= check.at and (g.connect_address .. "|" .. g.address) ~= check.from then
        local hit = g.connect_address == check.addr or g.address == check.addr
        settings.finder_checks = settings.finder_checks + 1
        if hit then settings.finder_hits = settings.finder_hits + 1 end
        save("finder_checks", "finder_hits")
        check = nil
        tracker.toast(hit and T("The probable server was right.") or T("The probable server was wrong."))
    end
end

-- ------------------------------------------------------------------ Settings > Features

function feature.settings()
    local changed
    settings.finder, changed = ui.checkbox(T("Who's playing in a lobby"), settings.finder)
    if changed then save("finder") end
    ui.same_line()
    ui.text_colored("yellow", T("EXPERIMENTAL"))
    ui.tooltip(T("Lobbies: a lobby's probable server and who is on it. It is a guess and can be wrong."))
end

-- ------------------------------------------------------------------ the tab

-- One candidate server: its name, then who is on it
local function draw_server(s, single)
    ui.text_wrapped(s.name)
    ui.text_disabled(string.format("%s  |  %d ms", s.addr, s.ping))
    if not s.listed then return ui.text_disabled(T("The server didn't list its players.")) end
    if #s.players == 0 then return ui.text_disabled(T("Nobody listed yet (still connecting).")) end
    if single then
        if ui.begin_table("players", 3, { row_bg = true }) then
            ui.table_column(T("Name"))
            ui.table_column(T("Score"), 70)
            ui.table_column(T("On the server"), 110)
            ui.table_headers()
            for _, p in ipairs(s.players) do
                ui.next_row()
                ui.next_column(); ui.text(p.name)
                ui.next_column(); ui.text(p.score)
                ui.next_column(); ui.text_disabled(tracker.format_duration(p.seconds))
            end
            ui.end_table()
        end
        return
    end
    -- Several candidates: names on one wrapped line each
    local names = {}
    for _, p in ipairs(s.players) do names[#names + 1] = p.name .. " (" .. tracker.format_duration(p.seconds) .. ")" end
    ui.indent()
    ui.text_wrapped(table.concat(names, "   "))
    ui.unindent()
end

local FAILED = {
    no_key = N_("Needs the Steam API key (Settings > Steam)."),
    unknown_map = N_("Unknown map (a custom campaign?)."),
    gone = N_("The lobby is gone."),
    timed_out = N_("Gave up after 15 minutes."),
}

local function draw_finder(l)
    local f = finder
    local running = f and f.phase ~= "failed"
    local mine = f and f.lobby_id == l.id

    ui.text(T("Who's playing"))
    ui.same_line()
    ui.text_colored("yellow", T("EXPERIMENTAL"))
    ui.tooltip(T("Works out the lobby's server and asks it who is on it. It is a guess and can be wrong."))
    if settings.finder_checks > 0 then
        ui.same_line()
        ui.text_disabled(string.format(T("| right %d of %d times"), settings.finder_hits, settings.finder_checks))
    end

    if not mine then
        -- Another lobby (or none) is being looked into: offer this one
        local no_key = not tracker.has_steam_key()
        ui.begin_disabled(no_key)
        if ui.button(T("Find who's playing")) then finder_start(l) end
        ui.end_disabled()
        ui.tooltip(T("Steam shows you in Left 4 Dead 2 while it runs."))
        if no_key then
            ui.same_line()
            ui.text_disabled(T("Needs the Steam API key (Settings > Steam)."))
        end
        if running then
            ui.same_line()
            ui.text_disabled(string.format(T("(still looking into %s)"), f.title))
        end
        return
    end

    if running then
        local secs = math.max(0, tracker.now() - f.started)
        if ui.small_button(T("Stop")) then return finder_stop() end
        ui.same_line()
        ui.text_disabled(string.format("%d:%02d", secs // 60, secs % 60))
    end
    ui.push_wrap()
    if f.phase == "starting" then
        ui.text_colored("yellow", T("Reading the lobby..."))
    elseif f.phase == "waiting" then
        ui.text_colored("yellow", f.reason == "not_started" and T("The lobby hasn't started a game yet.")
            or T("No matching server yet, trying again..."))
    elseif f.phase == "searching" then
        ui.text_colored("yellow",
            string.format(T("Guess: %d possible servers, narrowing down as the lobby changes..."), f.count))
    elseif f.phase == "found" then
        ui.text_colored("green", T("Guess: probably this server"))
    elseif f.phase == "failed" then
        ui.text_colored("red", FAILED[f.reason] and T(FAILED[f.reason]) or T("Couldn't read the lobby."))
        ui.same_line()
        if ui.small_button(T("Try again")) then finder_start(l) end
    end
    ui.pop_wrap()

    if #f.servers == 0 then return end
    ui.begin_child("candidates", 0, 0)
    local single = f.phase == "found"
    for i, s in ipairs(f.servers) do
        ui.push_id(i)
        if i > 1 then ui.separator() end
        draw_server(s, single)
        ui.pop_id()
    end
    if not single and f.count > #f.servers then
        ui.text_disabled(string.format(T("...and %d more"), f.count - #f.servers))
    end
    ui.end_child()
end

-- Left panel: the selected lobby, and who's playing in it
local function draw_detail(l, listed)
    local map = chapter_map(l)
    -- Picture of the chapter (official campaigns; addons have none in the game files)
    local w = ui.width()
    local x, y = ui.screen_cursor()
    if campaigns[l.campaign] then ui.map_picture(l.campaign, map or "", w, w / 2) end
    local cx, cy = ui.cursor()
    ui.set_screen_cursor(x + w - 22, y + 2)
    if ui.small_button("x") then
        if finder and finder.lobby_id == l.id then finder_stop() end
        selected = nil
    end
    ui.set_cursor(cx, cy)

    ui.text(l.text)
    if campaigns[l.campaign] then ui.chapter_boxes(l.campaign, map or "", 10) end
    if l.addon_author ~= "" then ui.text_disabled(string.format(T("By %s"), l.addon_author)) end
    if l.workshop ~= "" and ui.small_button(T("Workshop page")) then
        tracker.open_url("https://steamcommunity.com/sharedfiles/filedetails/?id=" .. l.workshop)
    end
    ui.text_disabled(string.format("%s  |  %s  |  %d/%d", mode_name(l.mode), difficulty_name(l.difficulty),
        l.members, l.limit))
    if not listed then
        ui.text_colored("yellow", T("Not in the list any more."))
    else
        ui.begin_disabled(is_full(l))
        if ui.button(T("Join")) then join_or_confirm(l) end
        ui.end_disabled()
    end
    if settings.finder then
        ui.spacing()
        ui.separator()
        draw_finder(l)
    end
end

-- Lobbies that pass the filters: games you can get into first, then the fuller ones
local function visible_lobbies()
    local search = filter.search:lower():match("^%s*(.-)%s*$")
    local mode = MODES[filter.mode][1]
    local difficulty = DIFFICULTIES[filter.difficulty][1]
    local rows = {}
    for i, l in ipairs(list.lobbies) do
        local ok = not (settings.official_only and l.server ~= "official")
        if ok and mode == "*" then
            for k = 2, 6 do if l.mode == MODES[k][1] then ok = false end end
        elseif ok and mode ~= "" then
            ok = l.mode == mode
        end
        ok = ok and (difficulty == "" or l.difficulty == difficulty)
        ok = ok and not (filter.hide_full and is_full(l))
        ok = ok and not (filter.hide_menu and l.state == "lobby")
        ok = ok and (search == "" or l.text:lower():find(search, 1, true) ~= nil)
        if ok then
            l.order = i
            rows[#rows + 1] = l
        end
    end
    table.sort(rows, function(x, y)
        local xo, yo = x.members < x.limit, y.members < y.limit
        if xo ~= yo then return xo end
        if x.members ~= y.members then return x.members > y.members end
        return x.order < y.order
    end)
    return rows
end

local function draw_row(l)
    ui.push_id(l.id)
    ui.next_row()
    ui.next_column()
    local full = is_full(l)
    -- The whole row: a click marks it (so it can be found again after a refresh), a double click joins
    if ui.selectable("##row", selected ~= nil and selected.id == l.id,
            { span_all = true, allow_overlap = true, double_click = true }) then
        selected = l
        if ui.double_clicked() and not full then join_or_confirm(l) end
    end
    ui.same_line(0, 0)
    ui.text(l.text)
    if l.state == "lobby" then
        ui.same_line(); ui.text_disabled(T("(not started)"))
    elseif l.state == "finale" then
        ui.same_line(); ui.text_colored("yellow", T("finale"))
    end
    if l.addon then
        ui.same_line()
        ui.text_colored("yellow", T("addon"))
        if ui.hovered() and ui.begin_tooltip() then
            ui.text(T("A custom campaign: you need the same addon to join."))
            if l.addon_author ~= "" then ui.text(string.format(T("By %s"), l.addon_author)) end
            if l.workshop ~= "" then ui.text_disabled(T("Click to open its Workshop page.")) end
            ui.end_tooltip()
        end
        if l.workshop ~= "" and ui.clicked() then
            tracker.open_url("https://steamcommunity.com/sharedfiles/filedetails/?id=" .. l.workshop)
        end
    end
    ui.next_column()
    ui.text(mode_name(l.mode))
    ui.next_column()
    ui.text_colored(l.difficulty == "impossible" and "red" or "text", difficulty_name(l.difficulty))
    ui.next_column()
    ui.text_colored(full and "red" or "text", string.format("%d/%d", l.members, l.limit))
    ui.next_column()
    if l.server == "official" then ui.text_colored("green", T("Official"))
    elseif l.server == "dedicated" then ui.text_colored("yellow", T("Community"))
    elseif l.server == "listen" then ui.text_disabled(T("Player's PC"))
    else ui.text_disabled(l.server == "" and "-" or l.server) end
    if l.gateway then
        ui.same_line()
        ui.text_colored("red", T("REDIRECT"))
        ui.tooltip(string.format(T("Not a players' lobby: it sends everyone to one community server%s%s."),
            l.gateway_address == "" and "" or " - ", l.gateway_address))
    end
    ui.next_column()
    ui.begin_disabled(full)
    if ui.small_button(T("Join")) then join_or_confirm(l) end
    ui.end_disabled()
    ui.pop_id()
end

local function draw_confirm()
    -- Not a Valve server: one more step before joining
    local title = T("Join this lobby?")
    if confirm and not confirm.asked then
        confirm.asked = true
        ui.open_popup(title)
    end
    if not ui.begin_popup_modal(title) then return end
    local g = confirm or {}
    if g.gateway then
        ui.text(string.format(T("This lobby sends you to a community server%s%s,\nnot to a Valve server."),
            g.gateway_address == "" and "" or ": ", g.gateway_address))
    elseif g.server == "listen" then
        ui.text(T("This game runs on a player's own PC, not on a Valve server."))
    else
        ui.text(T("This game runs on a community server, not on a Valve server.\nIt may have mods or plugins."))
    end
    if ui.button(T("Join anyway")) then
        if confirm then join(confirm) end
        confirm = nil
        ui.close_popup()
    end
    ui.same_line()
    if ui.button(T("Cancel")) then
        confirm = nil
        ui.close_popup()
    end
    ui.end_popup()
end

function feature.draw()
    if not list.busy and tracker.clock() - list.last_try > 90 then refresh() end   -- on opening, then every 1.5 min

    ui.begin_disabled(list.busy)
    if ui.button(T("Refresh")) then refresh() end
    ui.end_disabled()
    ui.same_line()
    local range, changed
    ui.next_width(120)
    range, changed = ui.combo("##range", settings.distance, { T("Nearby"), T("Far"), T("Worldwide") })
    if changed then
        settings.distance = range
        save("distance")
        refresh()
    end
    ui.same_line()
    if list.busy then
        ui.text_colored("yellow", T("Searching..."))
    elseif list.updated > 0 then
        local players = 0
        for _, l in ipairs(list.lobbies) do players = players + l.members end
        ui.text_disabled(string.format(T("%d public lobbies, %d players in them, %s"), #list.lobbies, players,
            tracker.format_ago(list.updated)))
    end
    if list.active_players >= 0 then
        ui.same_line()
        ui.text_colored("green", string.format(T("%s playing L4D2 now"), tracker.thousands(list.active_players)))
    end
    if list.error ~= "" then ui.text_colored("red", list.error) end

    settings.official_only, changed = ui.checkbox(T("Official servers only"), settings.official_only)
    if changed then save("official_only") end
    ui.tooltip(T("Valve's own servers. Off: also community (dedicated) servers and games hosted on a player's PC."))
    ui.same_line()
    ui.next_width(130)
    filter.mode = ui.combo("##mode", filter.mode, labels(MODES))
    ui.same_line()
    ui.next_width(130)
    filter.difficulty = ui.combo("##difficulty", filter.difficulty, labels(DIFFICULTIES))
    ui.same_line()
    filter.hide_full = ui.checkbox(T("Hide full"), filter.hide_full)
    ui.same_line()
    filter.hide_menu = ui.checkbox(T("Hide not started"), filter.hide_menu)
    ui.same_line()
    ui.next_width(180)
    filter.search = ui.input_text("##lobbysearch", filter.search, T("campaign..."), 63)

    local rows = visible_lobbies()
    ui.spacing()

    -- The selected lobby gets a panel on the left; it stays after a refresh that no longer lists it
    if selected then
        local listed = false
        for _, l in ipairs(list.lobbies) do
            if l.id == selected.id then selected, listed = l, true end
        end
        ui.begin_child("lobbydetail", 380, 0, { border = true, resize_x = true })
        draw_detail(selected, listed)
        ui.end_child()
        ui.same_line()
    end

    ui.begin_child("lobbylist", 0, 0)
    if #rows == 0 then
        if not list.busy and list.updated > 0 then
            ui.text_disabled(T("No public lobby matches. Try another range or fewer filters."))
        end
    elseif ui.begin_table("lobbies", 6, { row_bg = true, scroll_y = true }) then
        ui.table_freeze(0, 1)
        ui.table_column(T("Campaign"))
        ui.table_column(T("Mode"), 90)
        ui.table_column(T("Difficulty"), 90)
        ui.table_column(T("Players"), 70)
        ui.table_column(T("Server"), 150)
        ui.table_column("", 60)
        ui.table_headers()
        ui.clipper(#rows, function(i) draw_row(rows[i]) end)
        ui.end_table()
    end
    ui.end_child()

    draw_confirm()
end

return feature
