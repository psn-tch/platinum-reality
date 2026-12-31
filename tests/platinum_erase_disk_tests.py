#!/usr/bin/env python3
"""Erase Disk's helper against stand-in disk tools: a USB stick it erases, and the startup disk, an internal
disk, swap, an encrypted volume and a system folder it refuses. Nothing here touches a real disk."""
import importlib.util
import json
from pathlib import Path
import stat
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('platinum_erase_disk', HERE.parent / 'scripts/platinum_erase_disk.py')
erase = importlib.util.module_from_spec(spec)
spec.loader.exec_module(erase)


def stick(**changes):
    device = {'path': '/dev/sdb', 'type': 'disk', 'rm': True, 'hotplug': True, 'tran': 'usb', 'size': 512 * 1024 ** 2,
              'model': 'Cruzer Blade    ', 'vendor': 'SanDisk ', 'label': None, 'fstype': None, 'mountpoints': [None],
              'children': [{'path': '/dev/sdb1', 'type': 'part', 'rm': True, 'hotplug': True, 'size': 511 * 1024 ** 2,
                            'label': 'STICK', 'fstype': 'vfat', 'mountpoints': ['/run/media/lily/STICK']}]}
    device.update(changes)
    return device


SYSTEM = {'path': '/dev/nvme0n1', 'type': 'disk', 'rm': False, 'hotplug': False, 'tran': 'nvme', 'size': 1024 ** 4,
          'model': 'Samsung SSD', 'vendor': None, 'label': None, 'fstype': None, 'mountpoints': [None],
          'children': [{'path': '/dev/nvme0n1p1', 'type': 'part', 'label': 'PLATINUMEFI', 'fstype': 'vfat',
                        'mountpoints': ['/boot']},
                       {'path': '/dev/nvme0n1p2', 'type': 'part', 'label': 'Hard Disk', 'fstype': 'ext4',
                        'mountpoints': ['/']}]}


class EraseDiskTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        root = Path(self.folder.name)
        self.state = root / 'disks.json'
        self.calls = root / 'calls'
        self.tools = {}
        for name in erase.TOOLS:
            tool = root / name
            # Each stand-in logs its arguments (and what it was given); lsblk prints the disks; sfdisk makes the
            # one new partition on the disk it was given, with nothing on it.
            tool.write_text(f"""#!/usr/bin/python3
import json, sys
state = json.load(open({str(self.state)!r}))
given = sys.stdin.read() if {name!r} == 'sfdisk' else ''
open({str(self.calls)!r}, 'a').write(json.dumps([{name!r}, *sys.argv[1:], given]) + '\\n')
if {name!r} == 'lsblk':
    print(json.dumps({{'blockdevices': state}}))
if {name!r} == 'sfdisk':
    for disk in state:
        if disk['path'] == sys.argv[-1]:
            disk['children'] = [{{'path': disk['path'] + ('p1' if disk['path'][-1].isdigit() else '1'),
                                  'type': 'part', 'label': None, 'fstype': None, 'mountpoints': [None]}}]
    json.dump(state, open({str(self.state)!r}, 'w'))
""")
            tool.chmod(tool.stat().st_mode | stat.S_IXUSR)
            self.tools[name] = str(tool)
        self.disks([SYSTEM, stick()])
        # The kernel's own list of mounts, which agrees with lsblk unless a test says otherwise; the stand-in
        # umount takes a mount off it.
        self.mounts = root / 'mounts'
        self.mounts.write_text('/dev/nvme0n1p2 / ext4 rw 0 0\n/dev/nvme0n1p1 /boot vfat rw 0 0\n'
                               '/dev/sdb1 /run/media/lily/STICK vfat rw 0 0\n')
        umount = Path(self.tools['umount'])
        umount.write_text(umount.read_text() + f"""
lines = open({str(self.mounts)!r}).read().splitlines(True)
open({str(self.mounts)!r}, 'w').writelines(l for l in lines if l.split(' ')[1].replace('\\\\040', ' ') != sys.argv[-1])
""")
        real = erase.erase, erase.describe
        self.addCleanup(setattr, erase, 'erase', real[0])
        self.addCleanup(setattr, erase, 'describe', real[1])
        erase.erase = lambda *a, **k: real[0](*a, **{'mounts': str(self.mounts), **k})
        erase.describe = lambda *a, **k: real[1](*a, **{'mounts': str(self.mounts), **k})

    def tearDown(self):
        self.folder.cleanup()

    def disks(self, devices):
        self.state.write_text(json.dumps(devices))

    def ran(self):
        lines = self.calls.read_text().splitlines() if self.calls.exists() else []
        return [json.loads(line) for line in lines if json.loads(line)[0] not in ('lsblk', 'udevadm')]

    def test_describes_a_stick_as_922s_dialog_names_it(self):
        disk = erase.describe('/run/media/lily/STICK', self.tools)
        self.assertEqual(disk['device'], '/dev/sdb')
        self.assertEqual(disk['name'], 'STICK')
        self.assertEqual(disk['model'], 'SanDisk Cruzer Blade')
        self.assertEqual([f['title'] for f in disk['formats']],
                         ['Mac OS Extended 512 MB', 'DOS 512 MB', 'ExFAT 512 MB', 'Linux 512 MB'])
        self.assertEqual(disk['current'], 'dos')
        self.assertIsNone(disk['refusal'])

    def test_erases_the_stick_into_one_volume(self):
        done = erase.erase('/dev/sdb', 'dos', 'Photos 2027', (1000, 1000), tools=self.tools)
        self.assertEqual(done, {'device': '/dev/sdb', 'partition': '/dev/sdb1', 'name': 'PHOTOS 2027', 'format': 'dos'})
        self.assertEqual(self.ran(), [
            ['umount', '--', '/run/media/lily/STICK', ''],
            ['wipefs', '--all', '--quiet', '--', '/dev/sdb1', ''],
            ['sfdisk', '--quiet', '--wipe', 'always', '--wipe-partitions', 'always', '--', '/dev/sdb', 'label: dos\n,,c\n'],
            ['mkfs.fat', '-F', '32', '-n', 'PHOTOS 2027', '--', '/dev/sdb1', '']])

    def test_a_linux_volume_belongs_to_whoever_erased_it(self):
        erase.erase('/dev/sdb', 'linux', 'Backups', (1000, 984), tools=self.tools)
        self.assertEqual(self.ran()[-1], ['mkfs.ext4', '-F', '-q', '-L', 'Backups', '-E', 'root_owner=1000:984', '--',
                                          '/dev/sdb1', ''])

    def test_a_disk_bigger_than_2_tb_gets_a_gpt_table(self):
        self.disks([stick(size=4 * 1024 ** 4)])
        erase.erase('/dev/sdb', 'exfat', 'Big', tools=self.tools)
        sfdisk = [call for call in self.ran() if call[0] == 'sfdisk'][0]
        self.assertEqual(sfdisk[-1], 'label: gpt\n,,EBD0A0A2-B9E5-4433-87C0-68B6B72699C7\n')

    def test_a_list_without_partitions_under_their_disks_is_never_trusted(self):
        flat = stick(); partition = flat.pop('children')[0]
        self.disks([flat, partition])
        for attempt in (lambda: erase.erase('/dev/sdb', 'dos', 'X', tools=self.tools),
                        lambda: erase.describe('/run/media/lily/STICK', self.tools)):
            with self.assertRaisesRegex(erase.EraseError, 'could not be read'):
                attempt()
        self.assertEqual(self.ran(), [])

    def test_a_mount_lsblk_missed_is_still_seen(self):
        # The kernel has the stick's volume at a system folder that lsblk didn't report.
        self.mounts.write_text(self.mounts.read_text() + '/dev/sdb1 /srv/backups vfat rw 0 0\n')
        with self.assertRaisesRegex(erase.EraseError, 'system is using it'):
            erase.erase('/dev/sdb', 'dos', 'X', tools=self.tools)
        self.assertEqual(self.ran(), [])
        # A second removable-place mount (the session's own automount) is put away too, spaces and all.
        self.mounts.write_text(self.mounts.read_text().replace('/srv/backups', '/run/media/lily/STICK\\0401'))
        erase.erase('/dev/sdb', 'dos', 'X', tools=self.tools)
        self.assertEqual(sorted(c[2] for c in self.ran() if c[0] == 'umount'),
                         ['/run/media/lily/STICK', '/run/media/lily/STICK 1'])

    def test_the_startup_disk_is_refused_with_922s_words(self):
        disk = erase.describe('/', self.tools)
        self.assertEqual(disk['refusal'], 'The disk “Hard Disk” could not be erased, because it is the startup disk, '
                                          'which contains the active system software.')
        with self.assertRaisesRegex(erase.EraseError, 'startup disk'):
            erase.erase('/dev/nvme0n1', 'dos', 'X', tools=self.tools)
        self.assertEqual(self.ran(), [])

    def test_a_live_usb_the_computer_started_from_is_the_startup_disk(self):
        live = stick()
        live['children'][0]['mountpoints'] = ['/']
        self.disks([live])
        with self.assertRaisesRegex(erase.EraseError, 'startup disk'):
            erase.erase('/dev/sdb', 'dos', 'X', tools=self.tools)
        self.assertEqual(self.ran(), [])

    def test_disks_the_system_uses_are_refused(self):
        internal = stick(rm=False, hotplug=False, tran='sata')
        swap = stick(); swap['children'][0].update(fstype='swap', mountpoints=['[SWAP]'])
        locked = stick(); locked['children'][0].update(fstype='crypto_LUKS', mountpoints=[None])
        opened = stick(); opened['children'][0]['children'] = [{'path': '/dev/mapper/secret', 'type': 'crypt',
                                                              'fstype': 'ext4', 'mountpoints': ['/run/media/lily/x']}]
        folder = stick(); folder['children'][0]['mountpoints'] = ['/home']
        loop = stick(path='/dev/loop0')
        for device, why in ((internal, 'not a removable disk'), (swap, 'system is using it'),
                            (locked, 'system is using it'), (opened, 'system is using it'),
                            (folder, 'system is using it'), (loop, 'whole disk')):
            self.assertIn(why, erase.refusal(device))
            if device['path'] == '/dev/sdb':
                self.disks([device])
                with self.assertRaisesRegex(erase.EraseError, why):
                    erase.erase('/dev/sdb', 'dos', 'X', tools=self.tools)
        self.assertEqual(self.ran(), [])

    def test_only_a_disk_path_and_a_known_format_are_taken(self):
        for path in ('--force', '/dev/sdb1', '/dev/loop0', '/dev/../dev/sdb', 'sdb', ''):
            with self.assertRaisesRegex(erase.EraseError, 'not a disk'):
                erase.erase(path, 'dos', 'X', tools=self.tools)
        for form in ('ntfs', '--', 'vfat'):
            with self.assertRaisesRegex(erase.EraseError, 'format'):
                erase.erase('/dev/sdb', form, 'X', tools=self.tools)
        Path(self.tools['mkfs.hfsplus']).unlink()
        self.assertNotIn('mac', [f['id'] for f in erase.describe('/run/media/lily/STICK', self.tools)['formats']])
        with self.assertRaisesRegex(erase.EraseError, 'format'):
            erase.erase('/dev/sdb', 'mac', 'X', tools=self.tools)
        self.assertEqual(self.ran(), [])

    def test_names_each_format_cannot_keep_are_refused(self):
        for form, name in (('dos', 'twelve chars'), ('dos', 'a/b'), ('dos', 'ÄPFEL'), ('exfat', 'sixteen chars...'),
                           ('exfat', 'a:b'), ('linux', 'seventeen letters'), ('mac', 'a:b'), ('dos', '  '),
                           ('linux', 'tab\there'), ('mac', 'line\nbreak')):
            with self.assertRaises(erase.EraseError, msg=(form, name)):
                erase.erase('/dev/sdb', form, name, tools=self.tools)
        self.assertEqual(self.ran(), [])
        # A name that looks like an option is only ever a value after its own option.
        erase.erase('/dev/sdb', 'linux', '-rf', tools=self.tools)
        self.assertEqual(self.ran()[-1][3:6], ['-L', '-rf', '-E'])

    def test_erasing_asks_for_the_password_every_time(self):
        policy = (HERE.parent / 'packaging/org.platinumreality.disks.policy').read_text()
        self.assertEqual(policy.count('<allow_active>auth_admin</allow_active>'), 1)
        self.assertIn('<allow_any>no</allow_any>', policy)
        self.assertIn('"org.freedesktop.policykit.exec.argv1">erase<', policy)


if __name__ == '__main__':
    unittest.main()
