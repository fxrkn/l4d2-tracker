<p align="center"><img src="assets/logo.png" width="160" alt="L4D2 Player Tracker logo"></p>

# L4D2 Player Tracker

A small Windows companion app for Left 4 Dead 2 that remembers the players you meet: when you first and last
saw them, how many games you played together and for how long, their old names, their public Steam profile
(avatar, account age, country, L4D2 hours, VAC / game bans), plus your own notes, tags and verdicts.

It **never touches the game's memory and injects nothing**. It connects to the game's own console
(the `-netconport` launch option), runs `status` every few seconds and reads what the game prints.

*Not affiliated with or endorsed by Valve. Left 4 Dead is a trademark of Valve Corporation.*

## Features

- **Current game:** everyone in your lobby with NEW / 3x / BAN / FRIEND / your tags, the campaign picture and
  chapter progress, and a live activity feed (joins, leaves, map changes, chat).
- **Players:** your whole history, searchable. A side panel per player with trust level (Trusted / Sus / Avoid),
  notes, tags, previous names, Steam profile and every game you shared.
- **Games:** each campaign you played as its own record, with players, chapters reached and its chat.
- **Chat log:** in-game chat read from the console and kept, grouped by game, searchable.
- **Mini HUD:** a click-through panel in a corner of the game with the lobby, the server you're on and recent
  events. Shown only while the game is in front. *Pop up on events* mode keeps it hidden until something happens.
- **Joining a server:** the server's name, address and map show up while the map is still loading, so you can
  leave before you're in.
- **Block server:** adds a Windows Firewall rule for that machine (Windows asks first), so Quick Match can't
  put you there again; landing on a blocked server anyway disconnects you right away.
- **Optional features** (Settings > Features, see [Features](#features)):
  - **Lobbies:** the *public* lobbies the game's own "find a game" sees, with campaign, chapter, mode, difficulty,
    players and server type (Official / Community / Player's PC). Private and friends-only games are never listed,
    and **Join** goes through the lobby (`steam://joinlobby`) like Quick Match does, so you never walk into
    someone's private game. Lobbies that funnel everyone to one community server are marked **REDIRECT**.
    *Who's playing* (experimental) guesses a lobby's server and lists who is on it.
- **Themes and languages:** the built-in *Source* theme and English, plus any `themes\*.ini` and `locales\*.po` (Turkish included). See [Customizing](#customizing).
- Tray icon, hotkeys (Insert: window, F10: HUD; both can be changed), borderless window that stays above the game.

## Setup

1. Steam > Left 4 Dead 2 > Properties > Launch options: `-netconport 2121`
2. Run `l4d2-tracker.exe` (before or after the game).
3. Optional: a [Steam Web API key](https://steamcommunity.com/dev/apikey) in Settings > Steam for profiles,
   bans and your friends list.

If Windows Firewall asks about the game, choose *Cancel*: the tracker connects from the same PC, so the console
can stay closed to your network.

## Building

```
git clone --recursive https://github.com/fxrkn/l4d2-tracker.git
cd l4d2-tracker
build.bat
```

(Already cloned without `--recursive`? Run `git submodule update --init`.)
`build.bat` needs Visual Studio 2022 with the C++ desktop workload. It builds:

- `bin\l4d2-tracker.exe` (64-bit): the app
- `bin\features\lobbies\l4d2-lobbies.exe` (32-bit): the lobby search helper. It loads the game's own 32-bit `bin\steam_api.dll`,
  so nothing from the Steamworks SDK is shipped. It only reads; while it runs (a few seconds) Steam sees it as
  Left 4 Dead 2.
- `bin\themes\`, `bin\locales\`, `bin\features\`: copied from the folders of the same name

Dependencies are in `third_party` ([Dear ImGui](https://github.com/ocornut/imgui),
[nlohmann/json](https://github.com/nlohmann/json)); SQLite is Windows' own `winsqlite3`.

### Source layout

| File | What it does |
|---|---|
| `src/netcon.*` | console connection, `status` parser |
| `src/tracker.*` | snapshots → games, encounters, events; chat and connect-message parsing |
| `src/db.*` | SQLite storage |
| `src/steam.*` | Steam Web API (profiles, bans, friends), avatars |
| `src/gamedata.*`, `src/vpk.*`, `src/vtf.*` | campaign names and pictures, read from the game files |
| `src/hud.*` | the mini HUD overlay window |
| `src/firewall.*` | firewall rules for blocked servers |
| `src/theme.*`, `themes/` | themes |
| `src/i18n.*`, `locales/`, `tools/make-pot.ps1` | translations |
| `src/app.h` | the app's state and the UI helpers features can use |
| `src/main.cpp` | window and UI |
| `src/features.*` | optional features: loading, on / off |
| `src/features/lobbies/`, `features/lobbies/` | the lobbies feature: browser, *who's playing*, 32-bit helper |

## Customizing

Everything optional sits in folders next to the exe, so it can be added without rebuilding:

```
l4d2-tracker.exe
themes\     _template.ini, default.ini, goldsrc.ini, ...   (Source is built in)
locales\    template.pot, tr.po, ...                       (English is built in)
features\   lobbies\feature.ini + l4d2-lobbies.exe
```

### Themes

Copy `themes\_template.ini` (every key is explained in it) to a new `.ini`, give it a `name`, change the colours
(`#RRGGBB` or `#RRGGBBAA`) and press *Reload themes* in Settings > Appearance. Colours you leave out come from
the Source theme. Files starting with `_` aren't loaded.

### Translations

The UI is English; other languages are standard gettext `.po` files.

1. Copy `locales\template.pot` to `locales\<code>.po` (`de.po`, `es.po`, `pt-BR.po`...).
2. Fill in the `msgstr` lines and put your language's name in `X-Language-Name`. Keep `%s`, `%d` and `\n` as they
   are. [Poedit](https://poedit.net) or any UTF-8 text editor works; an empty `msgstr` shows the English text.
3. Settings > Appearance > *Reload languages*, then pick it.

`locales\tr.po` (Turkish) is a complete example. After UI texts change in the code, run
`powershell -ExecutionPolicy Bypass -File tools\make-pot.ps1` to remake the template, and update the `.po` files
from it (Poedit: *Translation > Update from POT file*, or `msgmerge --update locales\xx.po locales\template.pot`).

### Features

Each optional feature is a package you can add or remove: a folder in `features\` next to the exe, with a
`feature.ini` (`id`, `name`, `description`, and translated `name.<code>` / `description.<code>`) and its
files. Delete the folder and the feature is gone (its tab, settings and background work); put it back and it is
offered again. Turn it on and off in Settings > Features.

Its code is in `src\features\<id>\`: one class derived from `Feature` (`src/features.h`), registered with
`REGISTER_FEATURE`. It can add a tab, a settings section and a once-a-second update, and uses the app's state
and helpers from `src/app.h`. `build.bat` builds every folder in `src\features\` into the exe, and runs its
`build-files.bat` if it has one (the lobbies feature builds its helper that way). Settings go into
`config.ini` as `<id>.<name>=...`. `src/features/lobbies` is the example to copy.

Pull requests with themes, translations and features are welcome.

## Data and privacy

Everything stays next to the exe: `tracker.db` (SQLite), `avatars\`, `config.ini` (with your API key).
The app talks only to the game's console on `127.0.0.1`, to the Steam Web API (with your key) and, for the
lobby list, to Steam through the game's own library.

A "game" is one campaign on one server: a new one starts when the server or campaign changes, the campaign
restarts, or you're out for more than 2 minutes. "Games together" counts these.

## Known limits

- The game cuts chat lines in its console at letters outside Latin-1 (Turkish ş ğ ı İ, Cyrillic, CJK...).
  What such a player writes never reaches the console; the tracker still shows *who* wrote, and marks
  messages cut half way with `[...]`.
- Some modded servers replace `status` with their own format; the player list can't be read there yet.

## License

[MIT](LICENSE). Contributions, issues and theme files are welcome.

---

### Türkçe

Left 4 Dead 2'de karşılaştığın oyuncuları kaydeden küçük bir Windows uygulaması. Oyuna inject yapmaz ve belleğine
dokunmaz; oyunun kendi konsoluna (`-netconport 2121`) bağlanıp `status` çıktısını okur. Kurulum: başlatma
seçeneklerine `-netconport 2121` ekle, `l4d2-tracker.exe`'yi çalıştır. İsteğe bağlı *Lobiler*
paketi (Settings > Features) sadece herkese açık lobileri listeleyen bir lobi tarayıcısı ekler.
Derlemek için `build.bat` (Visual Studio 2022).
