# Game Mode

**Special ▸ Game Mode** closes the desktop and opens a full-screen game library in Mac OS 9
Platinum, sized for a handheld or a TV and driven by a controller, as SteamOS's Game Mode is. Games
start from it, a quick menu works over any game, and **Return to Desktop** brings the desktop back
with its applications. Lily Hewitt asked for it on 2026-12-07, 12-26 and 12-30 ("the actual good
game mode"). The first version (2026-12-26) ran one game from a profile and came straight back.

## How it runs

1. **Special ▸ Game Mode** (or **Play** in **Add a Game to Game Mode…**) calls
   `NativeManager::launchGameMode`. The desktop notes its open applications
   (`reopen-after-restart.json`, as Restart Desktop does), writes `game-mode-request.json` (the
   free memory, and a hand-added game to start first, if any), asks every application to close
   (any can ask to save, or cancel), and exits with `GameModeExit` (76).
2. The session supervisor (`scripts/standalone-session.py`) offers Game Mode only when it can run
   it (`game_mode.py` beside it, `gamescope` installed). On exit 76 it reads the request once and
   runs **one Gamescope for the whole of Game Mode**, `--steam`, as a Sway client full screen on the
   main display, with **platinum-game-mode** (`src/gamemode/`) inside it
   (`game_mode.launcher_command`). Sway stays: the screens, input, hotplug, the lock screen and
   sleep work as usual. Without the launcher beside it, the supervisor runs the one requested game
   in Gamescope instead (the first version's path, kept as the fallback).
3. When the launcher exits (Return to Desktop), Gamescope ends; the supervisor puts the power
   profile back, writes `game-mode-last.json`, dates the reopen note again and starts a new
   desktop, which reopens the applications.

## The launcher

- **The library** (`scripts/game_library.py scan`): installed Steam games in every library folder
  (not Proton or the runtimes), non-Steam shortcuts, Heroic's GOG/Epic/Amazon/side-loaded games,
  Lutris, PCSX2's and RPCS3's own full-screen front ends, and games added by hand (Game Mode
  profiles). Art comes from the stores' caches (Steam's `appcache/librarycache/<id>/<hash>/` since
  2025); a shortcut to a game that's also in a store borrows its art. Nothing is fetched.
- **Shelves** (folder tabs): All Games, Recent, and one per source. The selected game wears the
  default button's ring.
- **Controls**: SDL3 gamepads (A play, B back, Y settings, L/R shelves, D-pad or left stick,
  Guide or View + Menu for the quick menu) and the keyboard (arrows, Return, Escape, Space, Tab, F1).
- **Each game's settings** (Y): frame rate, upscaling (FSR, NIS, smooth, sharp pixels), game
  resolution and performance mode, saved in `<profile>/game-mode-settings.json`. A hand-added
  game starts with its profile's settings.

### How games are put in front

Gamescope in Steam mode shows the window whose app ID comes first in the root property
`GAMESCOPECTRL_BASELAYER_APPID` that has a window, and lists those that do in
`GAMESCOPE_FOCUSABLE_APPS`. The launcher's window is `STEAM_GAME` 0x3F000001. Steam games and
shortcuts start through Steam (`steam://rungameid/`), which runs inside this Gamescope in a scope
of its own; Gamescope finds their app IDs from Steam's reaper. Every other game runs in a scope
named `app-steam-app<ID>-<n>.scope`, which is how Gamescope reads its ID, with a stable ID from
`game_library.py`. While a game starts the launcher says so (Cancel; Show Steam for Steam's own
windows, such as an update). When the game's processes and window are gone, the launcher is in
front again.

### The quick menu

The Guide button (or View + Menu, or **Command-Option-Escape**, which Sway keeps even while a game
holds the keyboard and the supervisor passes to the launcher's control socket) opens a Platinum
panel over the game: Resume, volume, brightness (logind's SetBrightness), frame rate and upscaling
for this game (live, through `GAMESCOPE_FPS_LIMIT` and `GAMESCOPE_NEW_SCALING_FILTER`), power
profile, Sleep, Quit Game and Return to Desktop. It's a `STEAM_OVERLAY` window, mapped all the
time and shown by its `_NET_WM_WINDOW_OPACITY`, as Steam's own: Gamescope repaints its overlay
plane when that changes. **While it's open the game is frozen** (`systemctl --user freeze` on its
scope, or Steam's), so the controller moves only the menu.

If the launcher doesn't answer Command-Option-Escape, the supervisor ends Game Mode, as before;
so does `platinum-reality-session --control <runtime>/control exit-game` from another terminal.

**Command-Q** quits the game in front, as it quits an application in Mac OS 9 (many games, such as
GTA VI through its wrappers, have no way out of their own; Lily asked on 2026-12-30). Sway keeps it
as it keeps Command-Option-Escape, so the game never sees it, and the supervisor passes it to the
launcher as Quit Game; in the library it does nothing. `--control … quit-game` does the same.
**Quit Game** asks the game's scope to end (SIGTERM) and, five seconds later, ends whatever is
still in it (SIGKILL), since wrappers under Proton can ignore being asked.

## What changes while Game Mode runs, and is undone

- The desktop and its applications are closed: the memory they used is free.
- **Performance power mode** while a game with it on is playing (power-profiles-daemon's
  `performance`, the OneXPlayer G1's platform profile), then the profile from before; the
  supervisor puts back the one from before Game Mode at the end, whatever happened.
- `inhibit_idle focus` for Gamescope: a controller moves nothing Sway sees.
- A Steam left running by the desktop is closed first (`--close-steam`): Steam must run inside
  Game Mode's Gamescope, or the games it starts would have no screen.

Not changed: CPU governor and GPU clocks, swap, caches, services. Nothing runs as root.

## Tests

- `tests/game_library_tests.py` (ctest `game-library`): each store's files, art layouts, shortcuts
  borrowing art, broken stores reported, app IDs stable and never shared.
- `tests/game_mode_tests.py` (ctest `game-mode`): profiles to commands, refusals, the request
  used once (with or without a game), the launcher's Gamescope command.
- `tests/restart_desktop_tests.py`: the supervisor with stand-ins for the desktop, Gamescope and
  the launcher: Steam-mode Gamescope runs the launcher with the person's runtime and no session
  controls, the power profile comes back, Return to Desktop starts a new desktop; the one-game
  fallback and a game that can't start.
- `tests/desktop_tests.cpp`: Special ▸ Game Mode writes a request without a game; Add a Game to
  Game Mode saves profiles and Play hands a game to the supervisor.
- 2026-12-30, by hand, in a private headless Sway (`WLR_RENDERER=gles2`) with Gamescope 3.17.4
  nested as Game Mode runs it: the library with Lily's 109 games and their art; glxgears from a
  hand-added profile in front in its scope; the quick menu over it with the scope frozen; Quit
  Game; Return to Desktop (Gamescope exit 0). Gamescope's own `--backend headless` never paints
  overlays, so overlay proofs need the nested venue.

Still to try on the handheld: GTA VI and a Steam game through the launcher, the Guide button
through hhd, and memory, frame rate and frame times with and without Game Mode.
