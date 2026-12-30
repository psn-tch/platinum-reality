"""Game Mode: a game alone on the screen, with the desktop closed (docs/game-mode.md).

The session supervisor (standalone-session.py) loads this when the desktop exits with
GAME_MODE_EXIT. Sway stays: it keeps the screens, input, the lock screen and sleep. The
desktop and its applications are closed (as Restart Desktop closes them), Gamescope runs
the game full screen on the main display, and a new desktop reopens the applications
when the game ends. Nothing here runs as root.
"""
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import time

GAME_MODE_EXIT = 76
PROFILES = "game-profiles.json"
REQUEST = "game-mode-request.json"
LAST = "game-mode-last.json"
REOPEN = "reopen-after-restart.json"
PROFILE_ID = re.compile(r"[0-9a-f]{32}")
KINDS = ("program", "steam", "wine")
FRAME_RATES = (0, 30, 40, 60)
FILTERS = ("off", "fsr", "nis", "linear")
# Keys a game must never inherit: they reach the (closed) desktop's private session control.
PRIVATE_ENVIRONMENT = ("PLATINUM_SESSION_CONTROL", "PLATINUM_DESKTOP_RESTART", "PLATINUM_GAME_MODE",
                       "PLATINUM_LOGIN_SESSION", "PLATINUM_WALLET_LOGIN", "QT_QPA_PLATFORM")


class GameModeError(ValueError):
    """A reason the person can act on (shown by the desktop after it returns)."""


def read_json(path, limit=256 * 1024):
    """A small regular file of JSON written by the desktop, never through a link."""
    try:
        descriptor = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return None
    with os.fdopen(descriptor, "rb") as file:
        if not stat.S_ISREG(os.fstat(file.fileno()).st_mode):
            raise GameModeError(f"{Path(path).name} is not a regular file.")
        data = file.read(limit + 1)
    if len(data) > limit:
        raise GameModeError(f"{Path(path).name} is too large.")
    try:
        return json.loads(data)
    except ValueError as error:
        raise GameModeError(f"{Path(path).name} is unreadable.") from error


def take_request(profile_directory):
    """What the desktop asked for, once: the request is removed as it is read. Without a
    profile, Game Mode opens on its library; with one, it starts that game first."""
    path = Path(profile_directory) / REQUEST
    request = read_json(path, 4096)
    path.unlink(missing_ok=True)
    if not isinstance(request, dict):
        raise GameModeError("Game Mode was not asked for.")
    if request.get("profile") not in (None, "") and not PROFILE_ID.fullmatch(str(request["profile"])):
        raise GameModeError("No game was chosen.")
    return request


def read_profile(profile_directory, key):
    profiles = read_json(Path(profile_directory) / PROFILES)
    if not isinstance(profiles, dict) or not isinstance(profiles.get(key), dict):
        raise GameModeError("That game's profile is gone.")
    return validate(profiles[key])


def validate(profile):
    """The profile as Game Mode uses it, or GameModeError. The desktop checks the same rules."""
    def text(key, limit, default=""):
        value = profile.get(key, default)
        if not isinstance(value, str) or len(value) > limit or "\0" in value:
            raise GameModeError(f"The {key} setting is invalid.")
        return value.strip()

    def flag(key, default=False):
        value = profile.get(key, default)
        if type(value) is not bool:
            raise GameModeError(f"The {key} setting is invalid.")
        return value

    kind = text("kind", 16, "program")
    if kind == "native":  # Profiles saved by the first Game Mode (2026-12-08) call a program that.
        kind = "program"
    if kind not in KINDS:
        raise GameModeError("Choose Program, Steam or Wine.")
    arguments = profile.get("arguments", [])
    if (not isinstance(arguments, list) or len(arguments) > 64 or
            any(not isinstance(a, str) or len(a) > 4096 or "\0" in a for a in arguments)):
        raise GameModeError("The arguments are invalid.")
    render = text("render", 9)
    if render and not re.fullmatch(r"([1-9][0-9]{2,3})x([1-9][0-9]{2,3})", render):
        raise GameModeError("Enter a game resolution such as 1280x720, or leave it blank for the screen's.")
    fps = profile.get("fps", 0)
    if type(fps) is not int or fps not in FRAME_RATES:
        raise GameModeError("Choose 30, 40 or 60 FPS, or Unlimited.")
    upscaler = text("upscaler", 8, "off")
    if upscaler not in FILTERS:
        raise GameModeError("Choose a scaling filter.")
    return {"name": text("name", 100) or "Game", "kind": kind, "executable": text("executable", 4096),
            "arguments": list(arguments), "wineprefix": text("wineprefix", 4096), "render": render,
            "fps": fps, "upscaler": upscaler, "vrr": flag("vrr"), "hdr": flag("hdr"),
            "overlay": flag("overlay"), "performance": flag("performance", True), "gamemode": flag("gamemode")}


def home_path(value, environment):
    return str(Path(environment.get("HOME", str(Path.home()))) / value[2:]) if value.startswith("~/") else value


def program(value, environment):
    """An absolute executable, ~/…, or a program on PATH."""
    value = home_path(value, environment)
    if "/" in value and not os.path.isabs(value):
        raise GameModeError("Use the program's full path, such as /home/you/Games/game.")
    found = shutil.which(value, path=environment.get("PATH", os.defpath))
    if not found:
        raise GameModeError(f"{value[:200]} could not be found.")
    return found


def gamescope_options(gamescope):
    """The long options this Gamescope has (they differ between releases)."""
    try:
        text = subprocess.run([gamescope, "--help"], capture_output=True, text=True, timeout=10).stderr
    except (OSError, subprocess.TimeoutExpired):
        return set()
    return set(re.findall(r"(--[a-z][a-z0-9-]+)", text))


def overlay_layer(environment):
    """True when a MangoHud Vulkan layer is registered (packaged, or in the person's home)."""
    home = Path(environment.get("HOME", str(Path.home())))
    data = environment.get("XDG_DATA_HOME") or str(home / ".local/share")
    folders = [data, *environment.get("XDG_DATA_DIRS", "/usr/local/share:/usr/share").split(":"), "/etc"]
    return any(any(Path(folder, "vulkan/implicit_layer.d").glob("MangoHud*.json")) for folder in folders if folder)


def build(profile, environment, options, gamescope):
    """The Gamescope command and the game's extra environment.

    Gamescope runs as a Sway client, full screen on the main display (Sway already scans it
    out directly). The game renders at `render` (the screen's size when empty); a filter
    other than "off" scales it up, never by default."""
    command = [gamescope, "--fullscreen"]
    extra = {}

    def option(flag, *values):
        if flag not in options:
            raise GameModeError(f"This Gamescope has no {flag}.")
        command.extend((flag, *map(str, values)))

    if profile["render"]:
        width, height = profile["render"].split("x")
        command += ["-w", width, "-h", height]
        if profile["upscaler"] == "off":
            command += ["-S", "fit", "-F", "linear"]
        else:
            command += ["-S", "fit", "-F", profile["upscaler"]]
    if profile["fps"]:
        command += ["-r", str(profile["fps"])]
    if profile["vrr"]:
        option("--adaptive-sync")
    if profile["hdr"]:
        option("--hdr-enabled")
    if profile["overlay"]:
        if shutil.which("mangoapp", path=environment.get("PATH", os.defpath)) and "--mangoapp" in options:
            option("--mangoapp")
        elif overlay_layer(environment):
            extra["MANGOHUD"] = "1"
        else:
            raise GameModeError("The performance overlay needs MangoHud (App Store: mangohud).")
    if "--expose-wayland" in options:
        option("--expose-wayland")

    if profile["kind"] == "steam":
        option("--steam")
    game, game_extra = game_command(profile, environment)
    if profile["kind"] == "steam":
        game[1:1] = ["-gamepadui"]
    extra.update(game_extra)
    return command + ["--", *game], extra


def game_command(profile, environment):
    """The game's own command (no Gamescope) and its extra environment."""
    extra = {}
    kind, executable, arguments = profile["kind"], profile["executable"], profile["arguments"]
    if kind == "steam":
        if not re.fullmatch(r"[1-9][0-9]{0,9}", executable):
            raise GameModeError("Enter the game's Steam App ID (a number, from its store page).")
        game = [program("steam", environment), "steam://rungameid/" + executable, *arguments]
    elif kind == "wine":
        windows = home_path(executable, environment)
        if not os.path.isabs(windows) or not os.path.isfile(windows):
            raise GameModeError("Choose the game's .exe file.")
        game = [program("wine", environment), windows, *arguments]
        if profile["wineprefix"]:
            prefix = home_path(profile["wineprefix"], environment)
            if not os.path.isabs(prefix) or not os.path.isdir(prefix):
                raise GameModeError("The Wine prefix folder could not be found.")
            extra["WINEPREFIX"] = prefix
    else:
        if not executable:
            raise GameModeError("Choose the game's program.")
        game = [program(executable, environment), *arguments]
    if profile["gamemode"]:
        game = [program("gamemoderun", environment), *game]
    return game, extra


def game_environment(environment, extra):
    clean = {key: value for key, value in environment.items() if key not in PRIVATE_ENVIRONMENT}
    clean.update(extra)
    return clean


def memory_available():
    """MemAvailable in KiB, or None."""
    try:
        for line in Path("/proc/meminfo").read_text().splitlines():
            if line.startswith("MemAvailable:"):
                return int(line.split()[1])
    except (OSError, ValueError, IndexError):
        pass
    return None


def power_profile(set_to=None):
    """power-profiles-daemon's active profile (or sets one). None when it isn't available."""
    tool = shutil.which("powerprofilesctl")
    if not tool:
        return None
    command = [tool, "set", set_to] if set_to else [tool, "get"]
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired):
        return None
    if result.returncode != 0:
        return None
    return set_to or result.stdout.strip() or None


def renew_reopen_note(profile_directory):
    """The desktop reopens the applications only from a note written in the last five minutes
    (a stale one is from an interrupted restart); a game takes longer. Dated as the game ends."""
    path = Path(profile_directory) / REOPEN
    note = read_json(path, 64 * 1024)
    if isinstance(note, dict):
        note["written"] = int(time.time())
        temporary = path.with_name(path.name + ".new")
        temporary.write_text(json.dumps(note) + "\n")
        os.replace(temporary, path)


def write_last(profile_directory, result):
    """What the last game did, for the Game Mode window (written by the supervisor)."""
    path = Path(profile_directory) / LAST
    temporary = path.with_name(path.name + ".new")
    temporary.write_text(json.dumps(result) + "\n")
    os.replace(temporary, path)


def launcher_command(gamescope, options, launcher, profile_directory, library, start=None, control=None):
    """Gamescope with the Game Mode launcher (platinum-game-mode) inside it, for the whole
    session. --steam lets the launcher choose the window in front (Steam's own controls)."""
    command = [gamescope, "--fullscreen", "--steam"]
    if "--expose-wayland" in options:
        command.append("--expose-wayland")
    command += ["--", launcher, "--profile", str(profile_directory), "--library", str(library),
                "--game-mode-script", str(Path(__file__).resolve()), "--close-steam"]
    if start:
        command += ["--start", start]
    if control:
        command += ["--control-socket", str(control)]
    return command


def main(arguments):
    """game_mode.py command --profile DIRECTORY KEY: a hand-added game's command, as JSON, for
    the launcher (it adds the scope Gamescope recognises the game by)."""
    if len(arguments) != 4 or arguments[0] != "command" or arguments[1] != "--profile":
        print("usage: game_mode.py command --profile DIRECTORY KEY", file=sys.stderr)
        return 2
    try:
        if not PROFILE_ID.fullmatch(arguments[3]):
            raise GameModeError("No game was chosen.")
        profile = read_profile(arguments[2], arguments[3])
        environment = game_environment(dict(os.environ), {})
        game, extra = game_command(profile, environment)
        result = {"argv": game, "env": extra, "steam": profile["executable"] if profile["kind"] == "steam" else None,
                  "settings": {key: profile[key] for key in ("render", "fps", "upscaler", "performance")}}
    except GameModeError as error:
        result = {"error": str(error)}
    json.dump(result, sys.stdout)
    sys.stdout.write("\n")
    return 0 if "error" not in result else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
