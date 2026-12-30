#!/usr/bin/env python3
"""Startup Disk's helper against a stand-in bootctl: Platinum, the KDE fallback's own entry, Windows,
and the loader's firmware item; set-default only for a listed system."""
import importlib.util
import json
import os
from pathlib import Path
import stat
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('platinum_startup_disk', HERE.parent / 'scripts/platinum_startup_disk.py')
startup = importlib.util.module_from_spec(spec)
spec.loader.exec_module(startup)

LISTED = [
    {'type': 'type2', 'id': 'arch-linux.efi', 'title': 'Platinum Dreams', 'showTitle': 'Platinum Dreams',
     'version': '7.3.11-arch1-2', 'isDefault': True, 'isSelected': True},
    {'type': 'type1', 'id': 'arch-fallback.conf', 'title': 'Arch Linux (fallback)', 'isDefault': False},
    {'type': 'auto', 'id': 'auto-windows', 'title': 'Windows Boot Manager', 'isDefault': False},
    {'type': 'auto', 'id': 'auto-reboot-to-firmware-setup', 'title': 'Reboot Into Firmware Interface'},
    {'type': 'type1', 'id': '--force', 'title': 'Not an entry anyone should be able to name'},
]


class StartupDiskTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        root = Path(self.folder.name)
        self.listing = root / 'list.json'
        self.calls = root / 'calls'
        self.listing.write_text(json.dumps(LISTED))
        self.bootctl = root / 'bootctl'
        self.bootctl.write_text(f"""#!/usr/bin/python3
import json, sys
open({str(self.calls)!r}, 'a').write(' '.join(sys.argv[1:]) + '\\n')
listed = json.load(open({str(self.listing)!r}))
if sys.argv[1] == 'list':
    print(json.dumps(listed))
elif sys.argv[1] == 'set-default':
    for entry in listed:
        entry['isDefault'] = entry['id'] == sys.argv[2]
    json.dump(listed, open({str(self.listing)!r}, 'w'))
""")
        self.bootctl.chmod(self.bootctl.stat().st_mode | stat.S_IXUSR)

    def tearDown(self):
        self.folder.cleanup()

    def test_lists_systems_only(self):
        entries = startup.entries(str(self.bootctl))
        self.assertEqual([e['id'] for e in entries], ['arch-linux.efi', 'arch-fallback.conf', 'auto-windows'])
        self.assertEqual(entries[0], {'id': 'arch-linux.efi', 'title': 'Platinum Dreams', 'version': '7.3.11-arch1-2',
                                      'default': True, 'current': True})
        self.assertEqual(entries[1]['title'], 'Arch Linux (fallback)')

    def test_sets_a_listed_system_as_the_default(self):
        entries = startup.set_default('auto-windows', str(self.bootctl))
        self.assertEqual([e['id'] for e in entries if e['default']], ['auto-windows'])
        self.assertIn('set-default auto-windows\n', self.calls.read_text())

    def test_refuses_anything_not_listed_as_a_system(self):
        for identifier in ('auto-reboot-to-firmware-setup', 'gone.conf', '--force', '../x', '', 'a b'):
            with self.subTest(identifier=identifier):
                with self.assertRaises(startup.StartupDiskError):
                    startup.set_default(identifier, str(self.bootctl))
        self.assertNotIn('set-default', self.calls.read_text())

    def test_a_broken_loader_is_an_error_not_a_crash(self):
        self.listing.write_text('not json')
        with self.assertRaises(startup.StartupDiskError):
            startup.entries(str(self.bootctl))
        with self.assertRaises(startup.StartupDiskError):
            startup.entries(str(Path(self.folder.name) / 'missing'))

    def test_the_helper_lists_without_root_and_refuses_to_set_without_it(self):
        import subprocess
        helper = HERE.parent / 'scripts/platinum-startup-disk'
        if os.geteuid() == 0:
            self.skipTest('run as an ordinary user')
        result = subprocess.run(['/usr/bin/python3', '-I', str(helper), 'set-default', 'arch-linux.efi'],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn('administrator', json.loads(result.stdout)['error'])
        result = subprocess.run(['/usr/bin/python3', '-I', str(helper), 'nonsense'], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)


if __name__ == '__main__':
    unittest.main()
