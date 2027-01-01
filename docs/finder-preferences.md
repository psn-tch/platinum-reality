# Finder preferences, View Options and Balloon Help

9.2.2's Finder settings for the desktop and every Finder window at once (Lily Hewitt asked on 2026-12-31;
laid out from her VM's captures `finder-preferences*.png`, `vo-*.png`, `view-*.png`, `simple-*.png`,
`balloon-*.png`, 2026-12-31). Kept in the profile's `finder-preferences.json` (`FinderPreferences`); the
desktop and Finder windows watch it, so a change shows everywhere at once.

- **Edit ▸ Preferences…** (one window, three folder tabs):
  - General: **Simple Finder** (9.2.2's shorter File, Edit, View and Special menus, with no command keys
    shown or working; Lock Screen and Log Out stay below Special's line), **Spring-loaded folders** and
    the delay (five stops, Short 0.3 s to Long 1 s), **Grid Spacing** Tight or Wide.
  - Views: the Standard icon, button and list views, which every folder without its own uses.
  - Labels: the seven labels' names, 9.2.2's (Essential, Hot, In Progress, Cool, Personal, Project 1,
    Project 2) until renamed. The colours are fixed.
- **View ▸ View Options…** (⌘J): the desktop's or the window's own options, "Views: Custom" until **Set to
  Standard Views**. Icons and buttons: None, Always snap to grid, or Keep arranged by name, date
  modified, date created, size, kind or label; small icons (names beside them) or large. A list: relative
  dates ("Today, 3:42 PM"), folder sizes (counted in the background, at most 100,000 files), small,
  medium or large icons, and 9.2.2's columns: Date Modified, Date Created, Size, Kind, Label, Comments
  (the `user.xdg.comment` attribute) and Version.
- **View ▸ as Buttons**: each icon on a raised button that opens with one click, on the desktop and in
  windows. **Arrange** orders icons once; a list calls it **Sort List**, as 9.2.2 does.
- **Help ▸ Show Balloons**: pointing at a menu command, a desktop icon, a Finder window's item, a window's
  close, zoom or collapse box, its title bar or a window behind shows a balloon whose tail points at it.
  The item then reads Hide Balloons. The words (`src/finder/balloon_help.cpp`) are this desktop's own.

Not here: Finder windows keep items arranged by date created or label only by name (QFileSystemModel
sorts its own four columns); 9.2.2's "press the Space bar to spring open immediately"; label colours.

Tests: `finderPreferencesAndViewOptionsFollow922` in `tests/desktop_tests.cpp`;
`finderViewsViewOptionsAndSimpleFinderFollow922` in `tests/gui_tests.cpp`.
