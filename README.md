<p align="center"><img src="assets/header.png" width="800" alt="L4D2 Tracker"></p>

Simply tracks your game sessions by connecting to your game console.

Easy to use and easy to develop, feel free to add new features.

<p align="center">
  <img src="assets/s1.png" width="49%" alt="Current game: who you're playing with">
  <img src="assets/s2.png" width="49%" alt="History: your past games">
</p>

**[Download the latest release](https://github.com/fxrkn/l4d2-tracker/releases/latest)**, unzip it anywhere and run `l4d2-tracker.exe`.

## Setup

**1. Launch options**

Steam > Library > right-click Left 4 Dead 2 > Properties > General > Launch Options, and paste this:

```
-netconport 2121
```

This lets the tracker access the in-game console. 2121 is the default port, but you can change it if you want.
If you use a different number, pick the same port in L4D2 Tracker > Settings > Game & console too, otherwise
they can't find each other.

**2. Steam API key** (optional but highly recommended)

1. Go to https://steamcommunity.com/dev/apikey and log in.
2. Domain Name: write anything, like `localhost`. Accept the terms and click Register.
3. Copy the key, paste it into L4D2 Tracker > Settings > Steam and save.

It's safe, the program only uses it for Steam's own API and it never leaves your PC except to talk to Steam.
Just don't share it with anyone. Keys are changeable and removable anytime.

## Known issues

Some players' chat can't be logged just from the in-game console. I think their nicknames aren't readable by the
console and I can't access them, but you still see their profiles in the History tab. This only happens in the
chat log, so you're not schizophrenic if you see yourself talking to yourself in there. And it's not my problem,
it's the console's.

---

This is a new project, so things can change. The logo too, it might be temporary. If you have a better logo idea
feel free to send it, I'm open to new ones.

Build it yourself: `build.bat` (Visual Studio 2022). MIT license.

*Fan-made tool, not affiliated with or endorsed by Valve. Left 4 Dead is a trademark of Valve Corporation.*