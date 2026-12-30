"""Startup Disk (docs/startup-disk.md; Lily Hewitt, 2026-12-30): the systems this computer can start
up from, as systemd-boot lists them, and the one it starts from by default.

Shared by the helper (platinum-startup-disk) and its tests. Listing needs no administrator; setting
the default does (it writes the boot loader's EFI variable), so `set-default` runs through pkexec,
and only for an entry bootctl lists itself. The loader's own items (Reboot Into Firmware Interface,
Power Off, Reboot) are not systems, so they are never listed or chosen.
"""
import json
import re
import subprocess

BOOTCTL = '/usr/bin/bootctl'
# The loader's menu items that start no system.
NOT_SYSTEMS = {'auto-reboot-to-firmware-setup', 'auto-poweroff', 'auto-reboot'}
ENTRY_ID = re.compile(r'[A-Za-z0-9_@+:.~][A-Za-z0-9_@+:.~-]{0,254}')


class StartupDiskError(Exception):
    pass


def run(arguments, bootctl=BOOTCTL):
    try:
        result = subprocess.run([bootctl, *arguments], capture_output=True, text=True, timeout=20,
                                env={'PATH': '/usr/bin', 'LC_ALL': 'C.UTF-8', 'SYSTEMD_PAGER': ''})
    except (OSError, subprocess.TimeoutExpired) as error:
        raise StartupDiskError(f'The boot loader could not be read: {error}') from error
    if result.returncode != 0:
        raise StartupDiskError((result.stderr or result.stdout).strip() or 'bootctl failed.')
    return result.stdout


def entries(bootctl=BOOTCTL):
    """[{id, title, version, default, current}] for each system, in the boot menu's order."""
    try:
        listed = json.loads(run(['list', '--json=short', '--no-pager'], bootctl) or '[]')
    except ValueError as error:
        raise StartupDiskError('The boot loader gave a list that could not be read.') from error
    systems = []
    for entry in listed if isinstance(listed, list) else []:
        identifier = str(entry.get('id', '')) if isinstance(entry, dict) else ''
        if not ENTRY_ID.fullmatch(identifier) or identifier in NOT_SYSTEMS:
            continue
        systems.append({'id': identifier,
                        'title': str(entry.get('showTitle') or entry.get('title') or identifier)[:200],
                        'version': str(entry.get('version') or '')[:100],
                        'default': bool(entry.get('isDefault')),
                        'current': bool(entry.get('isSelected'))})
    return systems


def set_default(identifier, bootctl=BOOTCTL):
    """Start up from `identifier` from now on: one of entries(), never anything else."""
    if not ENTRY_ID.fullmatch(identifier or ''):
        raise StartupDiskError('That is not a startup disk.')
    if identifier not in {entry['id'] for entry in entries(bootctl)}:
        raise StartupDiskError('That system is no longer on the boot menu.')
    run(['set-default', identifier], bootctl)
    return entries(bootctl)
