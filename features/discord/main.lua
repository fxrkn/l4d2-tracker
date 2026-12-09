-- Discord: adds what you're playing to "Playing Left 4 Dead 2" on your Discord profile (Rich Presence).
-- The Discord app on this PC shows it; the tracker talks to the app, not to the internet.

local T = tracker.T
local feature = {}   -- no tab: only settings

local show_menu = tracker.get("show_menu", true)
local show_chapter = tracker.get("show_chapter", true)
local show_players = tracker.get("show_players", true)
local show_time = tracker.get("show_time", true)
local show_server = tracker.get("show_server", false)

-- Map name -> {campaign, number, count, name}, made once the game files have been read
local chapters = nil

local function find_chapter(map)
    if not chapters then
        if not tracker.game_data_ready() then return nil end
        chapters = {}
        for _, c in ipairs(tracker.campaigns()) do
            for i, ch in ipairs(c.chapters) do
                chapters[ch.map:lower()] = { campaign = c.key, number = i, count = #c.chapters, name = ch.name }
            end
        end
    end
    return chapters[map:lower()]
end

-- What to show now, or nil for nothing
local function activity()
    local game = tracker.game()
    if not game.console then return nil end   -- the game isn't running (or not with -netconport)
    local a = {}   -- no picture of our own: Discord shows the game's icon

    if not game.in_game then
        if not show_menu then return nil end
        a.details = T("In the menu")
        return a
    end

    local ch = game.map ~= "" and find_chapter(game.map)
    if ch then
        -- "Blood Harvest (5/5)" over "Farmhouse Finale": short, so Discord's "(2 of 4)" after it still fits
        a.details = tracker.campaign_title(ch.campaign)
        if show_chapter then
            a.details = string.format("%s (%d/%d)", a.details, ch.number, ch.count)
            a.state = ch.name
        end
    else
        a.details = game.map ~= "" and game.map or T("In a game")
    end
    if show_players then
        local size = game.players + 1   -- players are the others, without you
        a.party_size = size
        a.party_max = size <= 4 and 4 or 8
        a.state = a.state or T("Playing")   -- Discord shows the party next to the state
    end
    if show_time and game.started > 0 then a.start_time = game.started end
    if show_server and game.server_name ~= "" then   -- on the picture, shown when you point at it
        a.large_image = "https://cdn.cloudflare.steamstatic.com/steam/apps/550/header.jpg"
        a.large_text = game.server_name
    end
    return a
end

local shown = nil   -- what we last gave Discord, as text, to send only changes

function feature.update()
    local a = activity()
    local text = a and json.encode(a) or nil
    if text == shown then return end
    shown = text
    if a then discord.set(a) else discord.clear() end
end

local function option(label, name, value)
    local v, changed = ui.checkbox(label, value)
    if changed then
        tracker.set(name, v)
        shown = "changed"   -- send again on the next update
    end
    return v
end

function feature.settings()
    local status, message = discord.status()
    if status == "connected" then
        ui.text_colored("green", T("Connected to Discord"))
    elseif status == "not_running" then
        ui.text_colored("yellow", T("Discord isn't running"))
    elseif status == "refused" then
        ui.text_colored("red", T("Discord refused: ") .. message)
    elseif status == "connecting" then
        ui.text_disabled(T("Connecting to Discord..."))
    else
        ui.text_disabled(T("Nothing to show: start the game"))
    end
    if status == "connected" and message ~= "" then ui.text_colored("yellow", message) end
    ui.spacing()

    show_menu = option(T("Show it in the main menu too"), "show_menu", show_menu)
    show_chapter = option(T("Show the chapter"), "show_chapter", show_chapter)
    show_players = option(T("Show how many are playing"), "show_players", show_players)
    show_time = option(T("Show how long you've been playing"), "show_time", show_time)
    show_server = option(T("Show the server's name"), "show_server", show_server)
end

return feature
