# Game Mode

**Special ▸ Game Mode…** gives a game the whole computer and brings the desktop back afterwards.
Lily Hewitt asked for it on 2026-12-07 (a dedicated Gamescope session that closes the desktop and
restores it) and again on 2026-12-26. A first version (Codex, 2026-12-08, never released) handed the
seat from a spare text console to a DRM Gamescope and ended the login. This one was rebuilt so it
runs from the desktop and needs no new login.

## How it works

1. The Game Mode window (`src/desktop/GameModeWindow.qml`) saves profiles in
   `<profile>/game-profiles.json`. **Play** calls `NativeManager::launchGameMode`.
2. The desktop notes its open applications (`reopen-after-restart.json`, as Restart Desktop does),
   writes `game-mode-request.json` (the profile, and the free memory at that moment), asks every
   application to close (any can ask to save, or cancel Game Mode), and exits with
   `GameModeExit` (76).
3. The session supervisor (`scripts/standalone-session.py`) offers Game Mode only when it can run
   it: it sets `PLATINUM_GAME_MODE=76` for the desktop when `game_mode.py` is beside it and
   `gamescope` is installed. On exit 76 it reads the request (once), checks the profile again
   (`scripts/game_mode.py`) and runs Gamescope **as a Sway client**, full screen on the main display.
   Sway stays, so the screens, input, hotplug, the lock screen (Ctrl-Alt-L, sleep) and idle all work
   as usual; the desktop, its X11 bridge and every application it started are gone.
4. When Gamescope exits (the game quit, or Command-Option-Escape, or
   `platinum-reality-session --control <runtime>/control exit-game` from another terminal), the
   supervisor undoes its changes, writes `game-mode-last.json`, dates the reopen note again (the
   desktop only trusts one from the last five minutes) and starts a new desktop, which reopens the
   applications. If the game can't start, the desktop comes straight back and the window says why.

## What changes while a game runs, and is undone

- The desktop and its applications are closed: the memory they used is free (the window shows how
  much, measured as their proportional set size).
- **Performance power mode** (on by default): power-profiles-daemon's `performance` profile, then the
  previous one. On the OneXPlayer G1 this is the platform profile, the firmware's power limit.
- **Variable refresh**: `adaptive_sync` on the main display, then off again.
- Command-Option-Escape is bound in Sway (`--inhibited`, so a game holding the keyboard can't block it).
- `inhibit_idle focus` for Gamescope: a controller moves nothing Sway sees, so the screen would
  otherwise blank during play.
- The game runs in a transient systemd user scope (`platinum-game-*.scope`, physical sessions only);
  stopping it ends whatever the game left running (wineserver, launchers).

Not changed: CPU governor and GPU clocks (the HX 370's CPU and Radeon 890M share one power budget;
**Feral GameMode** is a per-game option for those), swap, caches, services. Nothing runs as root.

## Profiles

| Setting | Gamescope |
| --- | --- |
| Runs with: its own program / Steam (App ID) / Wine (.exe, optional prefix) | the command after `--`; Steam adds `--steam` and opens Big Picture with the game |
| Game resolution (empty = the screen's) | `-w -h`, `-S fit` |
| Upscaling: Off / AMD FSR / NVIDIA NIS / Smooth | `-F linear` / `fsr` / `nis` / `linear` (only with a game resolution) |
| Frame rate: 30, 40, 60, Unlimited | `-r` |
| Variable refresh, HDR | `--adaptive-sync`, `--hdr-enabled` |
| Performance overlay | `--mangoapp` when installed, otherwise `MANGOHUD=1` for a MangoHud Vulkan layer |
| Feral GameMode | `gamemoderun` before the game |

A launcher that starts the game in the background and returns at once (a `systemd-run` wrapper)
ends Gamescope with it. Use its foreground mode instead (Lily's GTA VI launchers: `gta-vi-game`
with no argument or `--desktop`, the others `--run`).

The game's environment has the person's own `XDG_RUNTIME_DIR` and user bus (Steam needs them) and
none of the desktop's session controls (`PLATINUM_SESSION_CONTROL` and the like).

## Tests

- `tests/game_mode_tests.py` (ctest `game-mode`): profiles to commands, refusals, the request used once.
- `tests/restart_desktop_tests.py`: the supervisor with a stand-in desktop and Gamescope: the game
  runs with the right arguments and environment, the power profile goes to performance and back,
  `exit-game` ends it, the reopen note is dated again, a new desktop starts in the same Sway; a game
  that can't start brings the desktop back.
- `tests/desktop_tests.cpp`: `gameModeSavesProfilesAndHandsTheGameToTheSupervisor`,
  `gameModeWindowPlaysASavedGameFromTheSpecialMenu`.
- 2026-12-26, by hand: the real Gamescope 3.17.4 nested in the supervisor's Sway on the Radeon 890M
  ran a game stand-in and the desktop came back (`WLR_RENDERER=gles2` for the outer test Sway;
  with pixman it has no linux-dmabuf and Gamescope can't create its Wayland objects).

Still to measure on the handheld: memory, frame rate and frame times with and without Game Mode.
