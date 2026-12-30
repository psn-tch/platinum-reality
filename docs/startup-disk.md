# Startup Disk

**Apple menu ▸ Control Panels ▸ Startup Disk** chooses the system this computer starts up from, as
9.2.2's Startup Disk chose the System Folder (Lily Hewitt asked on 2026-12-30; laid out from the
reference VM capture `build/artifacts/sammy-922-reference-20261230/panel-startup.png`).

- The list is systemd-boot's boot menu (`bootctl list`): each system with its Name and Version
  (the kernel, for a Linux entry). The loader's own items (Reboot Into Firmware Interface, Power
  Off, Reboot) start no system and are left out. The startup disk is highlighted; a small green
  light marks the system running now.
- Clicking a system makes it the startup disk at once, as in 9.2.2. That writes the boot loader's
  EFI variable (`bootctl set-default`), so it asks for an administrator's password
  (`org.platinumreality.startupdisk.set-default`, kept for a few minutes). **Restart** restarts
  the computer.
- The helper `platinum-startup-disk` (with `platinum_startup_disk.py`) lists without an
  administrator, and sets only an entry `bootctl` lists itself.

Not here: 9.2.2's Network Disk (starting from a server), and choosing a system for the next start
only. A computer without systemd-boot shows an empty list and says so.

Tests: `tests/platinum_startup_disk_tests.py` (ctest `startup-disk`: systems only, the default set
only for a listed system, a broken loader, no root); `startupDiskChoosesTheSystemToStartUpFrom` in
`tests/desktop_tests.cpp` (the panel over a stand-in helper, a dismissed password box).
