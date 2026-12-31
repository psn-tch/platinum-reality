# Location Manager

**Apple menu ▸ Control Panels ▸ Location Manager**, as 9.2.2's (Lily Hewitt asked on 2026-12-30;
laid out from the reference VM captures `build/artifacts/sammy-922-reference-20261230/
panel-location*.png`, `lm-*.png`). A location is a named set of settings; choosing it as the
**Current Location** applies every setting it holds, as moving the computer between home, work and
the TV.

- **Edit Locations** opens the location being edited (**Edit Location**), with **New…**,
  **Duplicate…**, **Rename…** and **Delete** beside it: 9.2.2's File menu, as buttons, since a
  panel here has no menus of its own.
- **Settings**, each with a check box: checking one takes its value from its control panel now;
  unchecking takes it out. On the right, what the chosen setting holds; **Apply** applies just that
  one, **Edit** opens its control panel (and the value is taken again when you come back to
  Location Manager), **Get Info** says what it is.
  In 9.2.2's alphabetical order:
  - **Network** (9.2.2's AppleTalk & TCP/IP): the Wi-Fi network to join, by name; it must be one
    this computer knows. Out of range: it says so.
  - **Auto-Open Items**: programs, documents, folders or disks to open when changing to the
    location, after the other settings. As 9.2.2's (reference VM captures, 2026-12-31): checking it,
    or Edit, shows the Auto-Open Items dialog in the panel: a folder to browse (its pop-up goes up to
    the disk, named as the Finder names it; Desktop; Open for a folder, or double-click; Add Item,
    or double-click a file) and **Open these items when switching:** with Remove; Apply keeps the
    items, Cancel nothing. Its value reads as 9.2.2's: "Auto-Open Items: Appearance on Hard Disk,
    Date & Time on Hard Disk." An item that is gone is said when switching. Eject is there, never
    available.
  - **Extension Set**: the Extensions Manager set (which programs start at login), from the next login.
  - **Sound Level**: the volume of the speakers in use.
  - **Time Zone**: through systemd-timedated (`SetTimezone`, which asks for an administrator's
    password itself). Programs already open may keep the old zone until they start again.
- A setting not in the location says 9.2.2's "None. This setting acquires a value only at the time
  it is added to a location."; the box beside the list is titled **Values for “…”**.
- Saved in `<profile>/locations.json` (`{version, current, locations: {name: {setting: value}}}`;
  Auto-Open Items as `{items: [path, …]}`, at most 32).

Not here: 9.2.2's Default Printer, File Sharing State, Internet Set, QuickTime Speed and Remote
Access, which have nothing to set on this computer yet, and its Location Manager Control Strip
module. 9.2.2's Get Info is a separate box; here it shows in the same place as the values.

Tests (`tests/desktop_tests.cpp`): `locationsKeepNamedSetsOfSettings` (the store, names, the file
read back) and `locationManagerSavesAndAppliesALocation` (the panel over stand-in Wi-Fi and sound:
New…, checking settings, Current Location applying them, Edit and back, a network out of range;
Auto-Open Items: the dialog, Cancel, Apply, Edit and Remove, an item that is gone).
