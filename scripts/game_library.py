"""Game Mode's library: every game the person has, from each place games live (docs/game-mode.md).

The Game Mode launcher runs `game_library.py scan` and shows what it prints. Sources:

- Steam: installed games in every library folder, and the person's non-Steam shortcuts.
- Heroic: GOG, Epic (Legendary) and Amazon (Nile) installs, and its side-loaded apps.
- Lutris: installed games.
- Emulators that have a full-screen mode of their own (PCSX2's Big Picture, RPCS3).
- Game Mode profiles (game-profiles.json): programs the person added by hand.

Every entry has a Gamescope app ID. Gamescope reads it from the game's cgroup (a scope named
app-steam-app<ID>-<n>.scope) and shows the window whose ID the launcher asks for, so each
entry needs one of its own: Steam's for Steam games, the shortcut's for shortcuts (Steam
launches both), and a stable one in 0x40000000–0x7fffffff for everything else. Nothing here
writes anything, and nothing is fetched from the network: art comes from the stores' caches.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import struct
import sys
import zlib

# Steam installs these as apps; they're not games.
STEAM_TOOLS = re.compile(r"^(Proton\b|Steam Linux Runtime|Steamworks Common|Steamworks SDK|"
                         r"Proton EasyAntiCheat|Proton BattlEye|SteamVR\b)")
STEAM_TOOL_IDS = {228980, 1070560, 1391110, 1628350, 1493710, 1826330, 2180100, 1161040, 1580130,
                  1887720, 2348590, 2805730, 3658110, 250820}
INSTALLED = 4  # appmanifest StateFlags bit: fully installed
SHORTCUT_GAME_ID = 0x02000000  # steam://rungameid/ for a shortcut is (appid << 32) | this


def home(environment):
    return Path(environment.get("HOME") or str(Path.home()))


def stable_app_id(key):
    """A Gamescope app ID for a game Steam doesn't launch: never a Steam or shortcut ID."""
    return (zlib.crc32(key.encode()) & 0x3FFFFFFF) | 0x40000000


def existing(*paths):
    """The first path that is a regular file, as a string, or ""."""
    for path in paths:
        if path and Path(path).is_file():
            return str(path)
    return ""


# --- Valve's formats ------------------------------------------------------------------------

def text_vdf(text):
    """Valve's text KeyValues (appmanifest, libraryfolders) as nested dicts."""
    tokens = re.findall(r'"((?:[^"\\]|\\.)*)"|([{}])', text)
    stack = [{}]
    key = None
    for quoted, brace in tokens:
        if brace == "{":
            child = {}
            stack[-1][key if key is not None else ""] = child
            stack.append(child)
            key = None
        elif brace == "}":
            if len(stack) > 1:
                stack.pop()
            key = None
        elif key is None:
            key = quoted
        else:
            stack[-1][key] = quoted.replace('\\"', '"').replace("\\\\", "\\")
            key = None
    return stack[0]


def binary_vdf(data):
    """Steam's binary KeyValues (shortcuts.vdf) as nested dicts."""
    position = 0

    def cstring():
        nonlocal position
        end = data.index(b"\0", position)
        value = data[position:end].decode("utf-8", "replace")
        position = end + 1
        return value

    def table():
        nonlocal position
        result = {}
        while position < len(data):
            kind = data[position]
            position += 1
            if kind == 0x08:
                return result
            name = cstring()
            if kind == 0x00:
                result[name] = table()
            elif kind == 0x01:
                result[name] = cstring()
            elif kind in (0x02, 0x04, 0x06):  # int32, color and pointer are four bytes
                result[name] = struct.unpack_from("<i", data, position)[0]
                position += 4
            elif kind == 0x03:
                result[name] = struct.unpack_from("<f", data, position)[0]
                position += 4
            elif kind in (0x07, 0x0A):
                result[name] = struct.unpack_from("<Q", data, position)[0]
                position += 8
            else:
                raise ValueError(f"unknown binary VDF type {kind:#x}")
        return result

    return table()


def read_text(path, limit=4 * 1024 * 1024):
    try:
        with open(path, "rb") as file:
            data = file.read(limit + 1)
    except OSError:
        return None
    return None if len(data) > limit else data.decode("utf-8", "replace")


def read_json(path, limit=64 * 1024 * 1024):
    text = read_text(path, limit)
    if text is None:
        return None
    try:
        return json.loads(text)
    except ValueError:
        return None


# --- Steam ----------------------------------------------------------------------------------

def steam_root(environment):
    for candidate in (home(environment) / ".local/share/Steam", home(environment) / ".steam/steam"):
        if (candidate / "steamapps").is_dir():
            return candidate.resolve()
    return None


def steam_art(root, app_id):
    """Steam's cached art for an app: the portrait cover, the wide header, hero and logo.

    Steam keeps it in <app ID>/, in a folder per picture named for its hash since 2025
    (<app ID>/<hash>/library_600x900.jpg; the newest one is current), and before that in
    <app ID>/ itself or flat as <app ID>_library_600x900.jpg."""
    folder = root / "appcache/librarycache" / str(app_id)
    flat = root / "appcache/librarycache"
    try:
        subfolders = sorted((p for p in folder.iterdir() if p.is_dir()), key=lambda p: -p.stat().st_mtime)
    except OSError:
        subfolders = []

    def picture(*names):
        for name in names:
            found = existing(folder / name, *(sub / name for sub in subfolders), flat / f"{app_id}_{name}")
            if found:
                return found
        return ""

    return {"portrait": picture("library_600x900.jpg", "library_capsule.jpg"),
            "header": picture("library_header.jpg", "header.jpg"),
            "hero": picture("library_hero.jpg"),
            "logo": picture("logo.png")}


def steam_games(environment):
    root = steam_root(environment)
    if not root:
        return []
    folders = [root]
    library = text_vdf(read_text(root / "steamapps/libraryfolders.vdf") or "")
    for entry in library.get("libraryfolders", {}).values():
        if isinstance(entry, dict) and entry.get("path"):
            folders.append(Path(entry["path"]))
    games, seen = [], set()
    for folder in folders:
        try:
            manifests = sorted((folder / "steamapps").glob("appmanifest_*.acf"))
        except OSError:  # a library on a drive that isn't plugged in
            continue
        for manifest in manifests:
            state = text_vdf(read_text(manifest) or "").get("AppState", {})
            try:
                app_id, flags = int(state.get("appid", "")), int(state.get("StateFlags", "0"))
            except ValueError:
                continue
            name = state.get("name", "").strip()
            if (not name or app_id in seen or app_id in STEAM_TOOL_IDS or STEAM_TOOLS.match(name)
                    or not flags & INSTALLED):
                continue
            seen.add(app_id)
            games.append({"id": f"steam:{app_id}", "name": name, "source": "steam", "appId": app_id,
                          "art": steam_art(root, app_id),
                          "lastPlayed": int(state.get("LastPlayed", "0") or 0),
                          "launch": {"kind": "steam", "gameId": str(app_id)}})
    return games


def steam_shortcuts(environment):
    """Non-Steam games added to Steam. Steam launches them (with their Proton and launch options)."""
    root = steam_root(environment)
    if not root:
        return []
    games, seen = [], set()
    for path in sorted(root.glob("userdata/*/config/shortcuts.vdf")):
        try:
            data = path.read_bytes()
            shortcuts = binary_vdf(data).get("shortcuts", {})
        except (OSError, ValueError, struct.error, IndexError):
            continue
        grid = path.parent / "grid"
        for shortcut in shortcuts.values():
            if not isinstance(shortcut, dict):
                continue
            fields = {key.lower(): value for key, value in shortcut.items()}
            app_id = fields.get("appid", 0) & 0xFFFFFFFF
            name = str(fields.get("appname", "")).strip()
            if name.lower().endswith(".exe"):  # Steam names a shortcut after its program
                name = name[:-4].strip()
            if not app_id or not name or app_id in seen or fields.get("ishidden"):
                continue
            seen.add(app_id)
            games.append({"id": f"shortcut:{app_id}", "name": name, "source": "steam-shortcut", "appId": app_id,
                          "art": {"portrait": existing(grid / f"{app_id}p.png", grid / f"{app_id}p.jpg"),
                                  "header": existing(grid / f"{app_id}.png", grid / f"{app_id}.jpg"),
                                  "hero": existing(grid / f"{app_id}_hero.png", grid / f"{app_id}_hero.jpg"),
                                  "logo": existing(grid / f"{app_id}_logo.png")},
                          "lastPlayed": int(fields.get("lastplaytime", 0) or 0),
                          "launch": {"kind": "steam", "gameId": str((app_id << 32) | SHORTCUT_GAME_ID)}})
    return games


# --- Heroic ---------------------------------------------------------------------------------

def heroic_art(config, url):
    """Heroic caches each picture it shows under the SHA-256 of its address."""
    if not isinstance(url, str) or not url:
        return ""
    if url.startswith("file://"):
        return existing(url[7:])
    if url.startswith("/"):
        return existing(url)
    return existing(config / "images-cache" / hashlib.sha256(url.encode()).hexdigest())


def heroic_games(environment):
    config = Path(environment.get("XDG_CONFIG_HOME") or home(environment) / ".config") / "heroic"
    if not config.is_dir():
        return []
    heroic = shutil.which("heroic", path=environment.get("PATH", os.defpath))
    if not heroic:
        return []
    libraries = {}  # runner -> {app name: library entry}, for titles and art
    for runner, path in (("gog", "store_cache/gog_library.json"), ("legendary", "store_cache/legendary_library.json"),
                         ("nile", "store_cache/nile_library.json")):
        entries = (read_json(config / path) or {}).get("library") or (read_json(config / path) or {}).get("games") or []
        libraries[runner] = {e.get("app_name"): e for e in entries if isinstance(e, dict)}
    installed = []
    gog = read_json(config / "gog_store/installed.json") or {}
    for entry in gog.get("installed", []) if isinstance(gog, dict) else []:
        if isinstance(entry, dict) and not entry.get("is_dlc") and entry.get("appName"):
            installed.append(("gog", str(entry["appName"]), entry.get("install_path", "")))
    epic = read_json(config / "legendaryConfig/legendary/installed.json") or {}
    for name, entry in epic.items() if isinstance(epic, dict) else []:
        if isinstance(entry, dict) and not entry.get("is_dlc"):
            installed.append(("legendary", str(name), entry.get("install_path", ""), entry.get("title")))
    amazon = read_json(config / "nile_config/nile/installed.json") or []
    for entry in amazon if isinstance(amazon, list) else []:
        if isinstance(entry, dict) and entry.get("id"):
            installed.append(("nile", str(entry["id"]), entry.get("path", "")))
    sideloaded = read_json(config / "sideload_apps/library.json") or {}
    for entry in sideloaded.get("games", []) if isinstance(sideloaded, dict) else []:
        if isinstance(entry, dict) and entry.get("app_name") and entry.get("is_installed", True):
            libraries.setdefault("sideload", {})[entry["app_name"]] = entry
            installed.append(("sideload", str(entry["app_name"]), ""))
    games = []
    for runner, app_name, *rest in installed:
        info = libraries.get(runner, {}).get(app_name, {})
        name = str(info.get("title") or (rest[1] if len(rest) > 1 and rest[1] else "") or app_name).strip()
        key = f"heroic:{runner}:{app_name}"
        games.append({"id": key, "name": name, "source": "heroic", "appId": stable_app_id(key),
                      "art": {"portrait": heroic_art(config, info.get("art_square")),
                              "header": heroic_art(config, info.get("art_cover")),
                              "hero": heroic_art(config, info.get("art_background")),
                              "logo": heroic_art(config, info.get("art_logo"))},
                      "lastPlayed": 0,
                      "launch": {"kind": "command", "argv": [heroic, "--no-gui",
                                 f"heroic://launch?appName={app_name}&runner={runner}"]}})
    return games


# --- Lutris ---------------------------------------------------------------------------------

def lutris_games(environment):
    data = Path(environment.get("XDG_DATA_HOME") or home(environment) / ".local/share") / "lutris"
    lutris = shutil.which("lutris", path=environment.get("PATH", os.defpath))
    if not lutris or not (data / "pga.db").is_file():
        return []
    try:
        connection = sqlite3.connect(f"file:{data / 'pga.db'}?mode=ro", uri=True, timeout=2)
        try:
            rows = connection.execute("SELECT id, name, slug, lastplayed FROM games WHERE installed = 1").fetchall()
        finally:
            connection.close()
    except sqlite3.Error:
        return []
    cache = Path(environment.get("XDG_CACHE_HOME") or home(environment) / ".cache") / "lutris"
    games = []
    for game_id, name, slug, last in rows:
        if not name:
            continue
        key = f"lutris:{game_id}"
        games.append({"id": key, "name": str(name), "source": "lutris", "appId": stable_app_id(key),
                      "art": {"portrait": existing(cache / "coverart" / f"{slug}.jpg", data / "coverart" / f"{slug}.jpg"),
                              "header": existing(cache / "banners" / f"{slug}.jpg", data / "banners" / f"{slug}.jpg"),
                              "hero": "", "logo": ""},
                      "lastPlayed": int(last or 0),
                      "launch": {"kind": "command", "argv": [lutris, f"lutris:rungameid/{game_id}"]}})
    return games


# --- Emulators ------------------------------------------------------------------------------

# An emulator with a full-screen, controller-driven front end of its own: its own game list.
EMULATORS = (("pcsx2", "PCSX2 (PlayStation 2)", ("pcsx2-qt", "pcsx2"), ["-bigpicture", "-fullscreen"]),
             ("rpcs3", "RPCS3 (PlayStation 3)", ("rpcs3",), []))


def emulators(environment):
    games = []
    for short, name, programs, arguments in EMULATORS:
        found = next((p for p in (shutil.which(p, path=environment.get("PATH", os.defpath)) for p in programs) if p), None)
        if found:
            key = f"emulator:{short}"
            games.append({"id": key, "name": name, "source": "emulator", "appId": stable_app_id(key),
                          "art": {"portrait": "", "header": "", "hero": "", "logo": ""}, "lastPlayed": 0,
                          "launch": {"kind": "command", "argv": [found, *arguments]}})
    return games


# --- Profiles -------------------------------------------------------------------------------

def profile_games(profile_directory):
    """Games the person added by hand (Game Mode profiles). Game Mode builds their command."""
    profiles = read_json(Path(profile_directory) / "game-profiles.json", 256 * 1024) if profile_directory else None
    games = []
    for key, profile in (profiles or {}).items() if isinstance(profiles, dict) else []:
        if not re.fullmatch(r"[0-9a-f]{32}", str(key)) or not isinstance(profile, dict):
            continue
        entry_id = f"profile:{key}"
        art = profile.get("art", "")
        games.append({"id": entry_id, "name": str(profile.get("name") or "Game")[:100], "source": "profile",
                      "appId": stable_app_id(entry_id),
                      "art": {"portrait": existing(art) if isinstance(art, str) else "", "header": "", "hero": "", "logo": ""},
                      "lastPlayed": int(profile.get("lastPlayed", 0) or 0) if isinstance(profile.get("lastPlayed", 0), int) else 0,
                      "launch": {"kind": "profile", "profile": key}})
    return games


SCANNERS = (("steam", steam_games), ("steam-shortcut", steam_shortcuts), ("heroic", heroic_games),
            ("lutris", lutris_games), ("emulator", emulators))


def scan(environment, profile_directory=None):
    """{"games": [...], "problems": [...]}: one source failing never hides the others."""
    games, problems = [], []
    for name, scanner in SCANNERS:
        try:
            games.extend(scanner(environment))
        except Exception as error:  # a store changed its files: show the rest, and say which
            problems.append(f"{name}: {type(error).__name__}: {error}")
    games.extend(profile_games(profile_directory))
    # Two stores can hand out the same ID only by accident; the later one gets a new ID.
    seen = set()
    for game in games:
        while game["appId"] in seen:
            game["appId"] = stable_app_id(game["id"] + "#" + str(game["appId"]))
        seen.add(game["appId"])
    # A shortcut to a copy of a game that's also in a store has no art of its own: borrow it.
    pictures = {}
    for game in games:
        if any(game.setdefault("art", {}).values()):
            pictures.setdefault(game["name"].casefold(), game["art"])
    for game in games:
        if not any(game["art"].values()) and game["name"].casefold() in pictures:
            game["art"] = dict(pictures[game["name"].casefold()])
    games.sort(key=lambda g: (-g["lastPlayed"], g["name"].casefold()))
    return {"games": games, "problems": problems}


def main(arguments):
    if len(arguments) < 1 or arguments[0] != "scan":
        print("usage: game_library.py scan [--profile DIRECTORY]", file=sys.stderr)
        return 2
    profile = None
    if len(arguments) == 3 and arguments[1] == "--profile":
        profile = arguments[2]
    elif len(arguments) != 1:
        print("usage: game_library.py scan [--profile DIRECTORY]", file=sys.stderr)
        return 2
    json.dump(scan(dict(os.environ), profile), sys.stdout)
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
