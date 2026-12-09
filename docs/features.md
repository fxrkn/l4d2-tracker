# Making a feature package

A feature package adds something to L4D2 Tracker, like a mod adds something to a game. It is a folder in
`features\` next to `l4d2-tracker.exe`. Delete the folder and the feature is gone, nothing of it stays in the
tracker. `features\lobbies` is a complete example.

Packages are written in [Lua](https://www.lua.org) 5.4. Scripts run in a sandbox: they can draw their own tab,
keep settings and talk to the sites and programs their `feature.ini` lists, nothing else. No files, no other
programs, no Steam API key. So you can try someone else's package without worrying, as long as it has no
programs (more on that below).

New to Lua? [Programming in Lua](https://www.lua.org/pil/contents.html) (first edition, free) and the
[reference manual](https://www.lua.org/manual/5.4/) are the classic places to start. You need only the basics:
variables, functions, tables, `if` / `for`.

## Hello world

Make a folder `features\hello` with two files:

`feature.ini`
```ini
id = hello
name = Hello
description = My first feature.
```

`main.lua`
```lua
local feature = { tab = "Hello" }   -- a tab of its own, called "Hello"
local clicks = tracker.get("clicks", 0)   -- remembered in config.ini as hello.clicks

function feature.draw()
    ui.text("Hello from Lua!")
    if ui.button("Click me") then
        clicks = clicks + 1
        tracker.set("clicks", clicks)
    end
    ui.same_line()
    ui.text_disabled(clicks .. " clicks")
end

return feature
```

Restart the tracker, turn it on in Settings > Features, and the Hello tab is there.

## feature.ini

| Key | |
|---|---|
| `id` | Its name in config.ini and in the code: letters, digits, `_` and `-`. |
| `name`, `description` | Shown in Settings > Features. `name.tr = ...`, `description.tr = ...` for other languages. |
| `network` | Sites it may connect to (https only), e.g. `network = api.steampowered.com, example.com` |
| `servers` | `servers = yes`: may ask game servers about themselves (A2S over UDP). |
| `min_tracker` | The oldest tracker it works with, e.g. `min_tracker = 0.2.0` when it uses something new. |
| `discord` | `discord = <application id>`: may show what you're playing on Discord. See [discord](#discord). |
| `programs` | Programs in its folder it runs, e.g. `programs = helper.exe`. See [Programs](#programs). |

Settings > Features shows the user what a package may do, from these lines.

## How it runs

When the feature is turned on (or the tracker starts with it on), `main.lua` runs once and returns a table.
The tracker calls these functions in it, if they are there:

| | |
|---|---|
| `feature.tab` | Not a function: the tab's title. Leave it out for a feature without a tab. |
| `feature.start()` | Right after `main.lua` ran. |
| `feature.update()` | About once a second, while it is on. |
| `feature.draw()` | Draws its tab, every frame while the tab is open. |
| `feature.settings()` | Draws its part of Settings > Features. |

Turning it off throws the whole script away (and stops its programs). Turning it on again starts from a fresh
`main.lua`. Values that should survive go into `tracker.set`.

Everything runs on one thread, between frames: callbacks (from `http.get`, `program.start`...) never run at the
same time as `draw()` or each other.

### Errors and debugging

`print(...)` writes to the feature's log: Settings > Features, select it, *Script log*. An error stops only
that feature. Its tab and Settings > Features show the error with a *Start it again* button, which reads
`main.lua` again, so you can fix the file and retry without restarting the tracker.

Limits: one `draw()` / `settings()` call may take 1 s, everything else 3 s (an endless loop stops the feature);
256 MB of memory; 8 `http` / `servers` requests and 4 programs at once.

## What a script has

Lua's `string`, `table`, `math`, `utf8` and `coroutine`; the base functions without `dofile` / `loadfile`
(`load` takes source text only); `os.time()` and `os.clock()`; `require("name")` for `name.lua` in the
package's own folder; `print`. Not there: `io`, the rest of `os`, `package`, `debug`.

### tracker

| | |
|---|---|
| `tracker.T(text)` | `text` in the user's language (see [Translations](#translations)). |
| `tracker.get(name, default)` | A setting (config.ini `<id>.<name>`). `default`'s type decides what comes back: boolean, number or string. |
| `tracker.set(name, value)` | Saves it: boolean, number, one-line string, or `nil` to remove. Names are `a-z`, `0-9`, `_`. |
| `tracker.now()` | Unix time in seconds. |
| `tracker.clock()` | Seconds, for measuring time (doesn't jump with the clock). |
| `tracker.toast(text)` | A short message in the corner. |
| `tracker.open_url(url)` | Opens an `https://` page, or a `steam://joinlobby/` / `steam://connect/` link. |
| `tracker.has_steam_key()` | Whether the user set a Steam API key (the key itself stays hidden). |
| `tracker.game()` | The game you're in, from the console: `{console, in_game, server_name, address, connect_address, map, players, bots, started, updated}`. `console`: the tracker is talking to the game. `players`: the others, without you. `started`: when this game began (unix time). |
| `tracker.game_data_ready()` | Whether campaigns have been read from the game files (a few seconds after start). |
| `tracker.campaigns()` | All campaigns: `{{key, title, official, chapters = {{map, name}, ...}}, ...}` |
| `tracker.campaign(key)` | One of them (`"L4D2C1"`), or `nil`. |
| `tracker.campaign_title(key)` | Its name, in the game's language. |
| `tracker.format_ago(time)` | `"3 days ago"` |
| `tracker.format_duration(seconds)` | `"2 h 15 min"` |
| `tracker.thousands(n)` | `"12,345"` |

### ui

Dear ImGui, the library the tracker draws with. Only inside `draw()` and `settings()`. Sizes are in pixels at
100% scale (the tracker scales them for the screen). A widget's label is also its id: two buttons named "OK"
need `"OK##1"` and `"OK##2"` (or a `ui.push_id`). Whatever a script opens and forgets to close, the tracker
closes for it.

Colors: `"green"`, `"red"`, `"yellow"`, `"blue"`, `"dim"`, `"text"` or `"#RRGGBB"` / `"#RRGGBBAA"`.

| Text | |
|---|---|
| `ui.text(s)`, `ui.text_disabled(s)`, `ui.text_wrapped(s)` | |
| `ui.text_colored(color, s)` | |
| `ui.align_text()` | Lines up the next text with a button next to it. |

| Input | Returns |
|---|---|
| `ui.button(label [, w, h])`, `ui.small_button(label)` | true when clicked |
| `ui.checkbox(label, value)` | `value, changed` |
| `ui.combo(label, index, {"a", "b"})` | `index, changed` (index from 1) |
| `ui.input_text(label, text [, hint, max_length])` | `text, changed` |
| `ui.selectable(label, selected [, {span_all, allow_overlap, double_click}])` | true when clicked |
| `ui.hovered()`, `ui.clicked()`, `ui.double_clicked()` | about the last widget |
| `ui.tooltip(s)` | shows `s` while the last widget is hovered |
| `ui.begin_tooltip()` ... `ui.end_tooltip()` | a tooltip with more in it (if `begin` returned true) |

| Layout | |
|---|---|
| `ui.same_line([x, spacing])`, `ui.separator()`, `ui.separator_text(s)`, `ui.spacing()` | |
| `ui.indent()` / `ui.unindent()`, `ui.push_wrap()` / `ui.pop_wrap()` | |
| `ui.next_width(w)` | width of the next input |
| `ui.width()`, `ui.height()` | space left |
| `ui.cursor()`, `ui.set_cursor(x, y)`, `ui.screen_cursor()`, `ui.set_screen_cursor(x, y)` | |
| `ui.begin_disabled([yes])` / `ui.end_disabled()` | |
| `ui.push_id(x)` / `ui.pop_id()` | |
| `ui.begin_child(id, w, h [, {border, resize_x}])` / `ui.end_child()` | a scrolling area; 0 = the rest of the space |

| Tables | |
|---|---|
| `ui.begin_table(id, columns [, {row_bg, scroll_y, borders}])` / `ui.end_table()` | if `begin` returned true |
| `ui.table_column(label [, width])` | before the first row; no width = shares the rest |
| `ui.table_freeze(columns, rows)`, `ui.table_headers()` | |
| `ui.next_row()`, `ui.next_column()` | |
| `ui.clipper(count, function(i) ... end)` | calls the function only for rows in view: for long lists |

| Popups and the game's pictures | |
|---|---|
| `ui.open_popup(title)`, `ui.begin_popup_modal(title)` / `ui.end_popup()`, `ui.close_popup()` | |
| `ui.map_picture(campaign, map, w, h)` | a chapter's picture from the game files |
| `ui.chapter_boxes(campaign, map [, h])` | one box per chapter, `map`'s outlined |

### http

`http.get(url, function(status, body) ... end)`: a GET request to a site `feature.ini`'s `network` lists.
`status` is the HTTP status (200...), or `nil` with the reason in `body` when it couldn't connect.

For the Steam Web API, write `{steam_key}` where the key goes:
`https://api.steampowered.com/ISteamUser/GetPlayerSummaries/v2/?key={steam_key}&steamids=...`
The tracker fills it in, only for api.steampowered.com; the script never sees the key.

### json

`json.decode(text)` gives a Lua value (or `nil, reason`); `json.encode(value)` gives text.

### servers

Needs `servers = yes`.

- `servers.info({"ip:port", ...}, function(found) ... end)`: asks them all at once and waits 2 s;
  `found["ip:port"] = {name, map, players, ping}` for those that answered.
- `servers.players("ip:port", function(players) ... end)`: who is on it, `{{name, score, seconds}, ...}`,
  or `nil` if it didn't say.

### discord

Your Discord status ("Playing L4D2 Tracker" and a few lines under it), through the Discord app on the same PC.
Needs `discord = <application id>` in `feature.ini`. The application's name is the "Playing ..." line. Use
Left 4 Dead 2's own, `356954277803065354` (from Discord's game list), and the status goes under the
"Playing Left 4 Dead 2" Discord shows anyway; or make an application of your own at
[discord.com/developers](https://discord.com/developers/applications), where pictures you upload under
*Rich Presence > Art Assets* can be used by name.

- `discord.set{...}`: shows it. Any of: `details`, `state` (lines of text), `start_time` / `end_time` (unix
  time: Discord counts up from the start or down to the end), `large_image`, `large_text`, `small_image`,
  `small_text` (an art asset's name or an https:// picture, and its hover text), `party_size`, `party_max`
  ("2 of 4", shown with `state`), `buttons = {{label = "...", url = "https://..."}}` (at most 2). Texts are
  2 to 128 bytes. Discord takes a change every few seconds at most: quick changes are merged, the last wins.
- `discord.clear()`: takes it away.
- `discord.status()`: `"connected"`, `"not_running"` (no Discord app), `"refused"` (wrong application id),
  `"connecting"` or `"idle"` (nothing shown), and a message from Discord if it didn't like something.

Turning the feature off, or closing the tracker, takes the status away too. `features\discord` is an example.

### Programs

Some things Lua can't do, like talking to Steam through the game's `steam_api.dll` (the lobbies package's
`l4d2-lobbies.exe`). A package can bring programs for those. **Programs aren't sandboxed**: they can do
anything a program can. So a package with programs asks the user before it turns on, shows which programs it
runs, and asks again whenever one of them changes. Ship a program's source with your package, so people can
see what it does.

`program.start(name, {args}, on_line [, on_exit])` runs `name` (listed in `programs`) from the package's
folder. Every line it prints calls `on_line(line)`; when it ends, `on_exit(exit_code)`. It returns an id for
`program.stop(id)`, or `nil, reason`. In args, `{game_bin}` becomes the game's `bin` folder and
`{tracker_pid}` the tracker's process id.

## Translations

Wrap texts in `T()`, from `local T = tracker.T`. Texts kept in tables are marked with `N_()` (it does nothing,
`local function N_(s) return s end`) and translated where they are shown:

```lua
local T = tracker.T
local function N_(s) return s end
local MODES = { N_("Campaign"), N_("Versus") }
ui.text(T("Hello"))
ui.text(T(MODES[1]))
ui.text(string.format(T("%d players"), n))
```

`powershell -ExecutionPolicy Bypass -File tools\make-pot.ps1 -Feature <id>` writes
`features\<id>\locales\template.pot`; copy it to `locales\tr.po` (`de.po`...) in the package and fill it in.
A text it doesn't have comes from the tracker's own translation, so common words ("Cancel", "Join") need no
work. Keep `%s` / `%d` as they are: a translation where they don't match is left out.

## Sharing it

Zip the folder. To install, people put it in `features\` and restart the tracker. Pull requests with
packages are welcome too.
