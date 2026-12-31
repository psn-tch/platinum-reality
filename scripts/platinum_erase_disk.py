"""Erase Disk (docs/erase-disk.md; Lily Hewitt, 2026-12-31): Special ▸ Erase Disk… for a flash drive, memory
card or other removable disk, as Mac OS 9.2.2's: the whole disk becomes one new volume, with the name and
format chosen.

Shared by the helper (platinum-erase-disk) and its tests. Describing a disk needs no administrator; erasing
does, every time (auth_admin). As root the helper looks the disk up again itself and erases only a whole
removable or hot-plugged disk whose volumes are unmounted or mounted where removable disks go (/run/media,
/media): never the startup disk, a disk holding a system folder, swap, or an encrypted, LVM or RAID volume.
"""
import json
import os
import re
import subprocess
import unicodedata

TOOLS = {name: '/usr/bin/' + name for name in
         ('lsblk', 'umount', 'wipefs', 'sfdisk', 'udevadm', 'mkfs.fat', 'mkfs.exfat', 'mkfs.ext4', 'mkfs.hfsplus')}
ENV = {'PATH': '/usr/bin:/bin', 'LC_ALL': 'C.UTF-8'}
MOUNTS = '/proc/self/mounts'
# Where the session mounts removable disks (UDisks2), and older systems did.
REMOVABLE_PLACES = ('/run/media/', '/media/')
DISK = re.compile(r'/dev/(sd[a-z]{1,2}|mmcblk[0-9]{1,2}|nvme[0-9]{1,2}n[0-9]{1,2})')
PARTITION = re.compile(r'/dev/(sd[a-z]{1,2}[0-9]{1,3}|(mmcblk[0-9]{1,2}|nvme[0-9]{1,2}n[0-9]{1,2})p[0-9]{1,3})')
# Filesystems that belong to something else: erasing them would take it away.
IN_USE = {'swap', 'crypto_LUKS', 'LVM2_member', 'linux_raid_member', 'zfs_member', 'bcache'}
# 9.2.2 names a format with the disk's size ("Mac OS Extended 512 MB"). Each: title, tool, MBR type, GPT type.
FORMATS = {
    'mac': ('Mac OS Extended', 'mkfs.hfsplus', 'af', '48465300-0000-11AA-AA11-00306543ECAC'),
    'dos': ('DOS', 'mkfs.fat', 'c', 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7'),
    'exfat': ('ExFAT', 'mkfs.exfat', '7', 'EBD0A0A2-B9E5-4433-87C0-68B6B72699C7'),
    'linux': ('Linux', 'mkfs.ext4', '83', '0FC63DAF-8483-4772-8E79-3D69D8477DE4'),
}
CURRENT = {'hfsplus': 'mac', 'vfat': 'dos', 'exfat': 'exfat', 'ext4': 'linux', 'ext3': 'linux', 'ext2': 'linux'}
DOS_CHARACTERS = re.compile(r"[A-Z0-9 !#$%&'()@^_`{}~-]*")
MBR_LIMIT = 2 * 1024 ** 4


class EraseError(Exception):
    pass


def run(arguments, tools=TOOLS, stdin=None):
    try:
        result = subprocess.run([tools[arguments[0]], *arguments[1:]], input=stdin, capture_output=True,
                                text=True, timeout=600, env=ENV)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise EraseError(f'The disk could not be erased: {error}') from error
    if result.returncode != 0:
        lines = (result.stderr or result.stdout).strip().splitlines()
        raise EraseError(f'The disk could not be erased: {lines[-1] if lines else arguments[0] + " failed"}.')
    return result.stdout


def disks(tools=TOOLS):
    """Each disk with its partitions (and what is inside them) as children."""
    output = run(['lsblk', '--json', '--bytes', '--tree', '--output',
                  'NAME,PATH,TYPE,RM,HOTPLUG,TRAN,SIZE,MODEL,VENDOR,LABEL,FSTYPE,MOUNTPOINTS'], tools)
    try:
        listed = json.loads(output).get('blockdevices') or []
    except (ValueError, AttributeError) as error:
        raise EraseError('The list of disks could not be read.') from error
    # Without the tree a disk would seem to have nothing on it: never decide from such a list.
    if any(not isinstance(d, dict) or d.get('type') == 'part' for d in listed):
        raise EraseError('The list of disks could not be read.')
    return listed


def kernel_mounts(path, mounts=MOUNTS):
    """Where the kernel has the disk at path, or one of its partitions, mounted (its own list, not lsblk's)."""
    own = re.compile(re.escape(path) + r'(p?[0-9]{1,3})?')
    found = []
    try:
        lines = open(mounts, encoding='utf-8', errors='replace').read().splitlines()
    except OSError as error:
        raise EraseError('The list of mounted disks could not be read.') from error
    for line in lines:
        fields = line.split(' ')
        if len(fields) > 1 and own.fullmatch(fields[0]):
            found.append(re.sub(r'\\([0-7]{3})', lambda m: chr(int(m.group(1), 8)), fields[1]))
    return found


def volumes(device):
    """The device and everything on it (partitions, and what is inside them)."""
    found = [device]
    for child in device.get('children') or []:
        found += volumes(child)
    return found


def mount_points(device):
    return [point for volume in volumes(device) for point in (volume.get('mountpoints') or []) if point]


def size_text(size):
    for unit, scale in (('TB', 1024 ** 4), ('GB', 1024 ** 3), ('MB', 1024 ** 2)):
        if size >= scale:
            value = size / scale
            return f'{value:.0f} {unit}' if value >= 10 or value == int(value) else f'{value:.1f} {unit}'
    return f'{max(1, size // 1024)} K'


def refusal(device, mounts=MOUNTS):
    """Why this disk can't be erased, as a sentence (None: it can)."""
    points = mount_points(device)
    if DISK.fullmatch(device.get('path') or ''):
        points += kernel_mounts(device['path'], mounts)
    # Named as its desktop icon is: the startup volume's name, else the first volume's.
    labelled = [v for v in volumes(device) if v.get('label')]
    first = next((v for v in labelled if '/' in (v.get('mountpoints') or [])), labelled[0] if labelled else {})
    named = f'“{first["label"]}”' if first else 'this disk'
    if '/' in points:
        return (f'The disk {named} could not be erased, because it is the startup disk, '
                'which contains the active system software.')
    if device.get('type') != 'disk' or not DISK.fullmatch(device.get('path') or ''):
        return 'Only a whole disk can be erased.'
    if not (device.get('rm') or device.get('hotplug')):
        return f'The disk {named} could not be erased, because it is not a removable disk.'
    for volume in volumes(device)[1:]:
        if volume.get('type') != 'part' or volume.get('fstype') in IN_USE:
            return f'The disk {named} could not be erased, because the system is using it.'
    if any(not point.startswith(REMOVABLE_PLACES) for point in points):
        return f'The disk {named} could not be erased, because the system is using it.'
    return None


def formats(tools=TOOLS):
    return [key for key, (_, tool, _, _) in FORMATS.items() if os.access(tools[tool], os.X_OK)]


def find_mount(mount_point, tools=TOOLS):
    for device in disks(tools):
        if mount_point in mount_points(device):
            return device
    raise EraseError('That disk is no longer on this computer.')


def describe(mount_point, tools=TOOLS, mounts=MOUNTS):
    """What the Erase Disk dialog shows for the disk mounted at mount_point."""
    device = find_mount(mount_point, tools)
    volume = next((v for v in volumes(device) if mount_point in (v.get('mountpoints') or [])), device)
    model = ' '.join(part.strip() for part in (device.get('vendor'), device.get('model')) if part and part.strip())
    available = formats(tools)
    current = CURRENT.get(volume.get('fstype') or '')
    size = size_text(int(device.get('size') or 0))
    return {'device': device.get('path'), 'name': volume.get('label') or os.path.basename(mount_point),
            'model': model or (device.get('tran') or '').upper(), 'size': size,
            'formats': [{'id': key, 'title': f'{FORMATS[key][0]} {size}'} for key in available],
            'current': current if current in available else ('dos' if 'dos' in available else available[0]),
            'refusal': refusal(device, mounts)}


def clean_name(name, form):
    """The new volume's name as the format can keep it, or EraseError saying why not."""
    name = unicodedata.normalize('NFC', (name or '').strip())
    if not name:
        raise EraseError('Type a name for the disk.')
    if any(unicodedata.category(c).startswith('C') for c in name):
        raise EraseError('A disk’s name can’t contain control characters.')
    if form == 'dos':
        name = name.upper()
        if not DOS_CHARACTERS.fullmatch(name) or len(name) > 11:
            raise EraseError('A DOS disk’s name can have up to 11 letters, digits, spaces and !#$%&\'()-@^_`{}~.')
    elif form == 'exfat':
        if len(name.encode('utf-16-le')) > 30 or any(c in name for c in '"*/:<>?\\|'):
            raise EraseError('An ExFAT disk’s name can have up to 15 characters, and none of " * / : < > ? \\ |.')
    elif form == 'linux':
        if len(name.encode()) > 16:
            raise EraseError('A Linux disk’s name can have up to 16 letters.')
    elif form == 'mac':
        if len(name) > 255 or ':' in name:
            raise EraseError('A Mac OS Extended disk’s name can’t contain a colon.')
    return name


def settle(tools):
    try:
        run(['udevadm', 'settle', '--timeout=20'], tools)
    except EraseError:
        pass


def erase(path, form, name, owner=(0, 0), report=lambda message: None, tools=TOOLS, mounts=MOUNTS):
    """Erase the removable disk at path (/dev/sdX) into one volume: format form, named name."""
    if not DISK.fullmatch(path or ''):
        raise EraseError('That is not a disk.')
    if form not in FORMATS or form not in formats(tools):
        raise EraseError('That format can’t be made on this computer.')
    name = clean_name(name, form)
    device = next((d for d in disks(tools) if d.get('path') == path), None)
    if device is None:
        raise EraseError('That disk is no longer on this computer.')
    why = refusal(device, mounts)
    if why:
        raise EraseError(why)
    title, tool, mbr, gpt = FORMATS[form]
    report({'progress': 'Putting the disk away…'})
    for point in sorted(set(mount_points(device) + kernel_mounts(path, mounts)), key=len, reverse=True):
        run(['umount', '--', point], tools)
    if kernel_mounts(path, mounts):
        raise EraseError('The disk could not be erased, because it could not be put away.')
    report({'progress': 'Erasing…'})
    # Each old volume's own signature; sfdisk then replaces the partition table itself (the whole
    # disk can't be opened alone while the kernel still knows its partitions).
    for volume in reversed(volumes(device)[1:]):
        run(['wipefs', '--all', '--quiet', '--', volume['path']], tools)
    table = f'label: dos\n,,{mbr}\n' if int(device.get('size') or 0) <= MBR_LIMIT else f'label: gpt\n,,{gpt}\n'
    run(['sfdisk', '--quiet', '--wipe', 'always', '--wipe-partitions', 'always', '--', path], tools, stdin=table)
    settle(tools)
    device = next((d for d in disks(tools) if d.get('path') == path), None)
    children = (device or {}).get('children') or []
    if len(children) != 1 or not PARTITION.fullmatch(children[0].get('path') or ''):
        raise EraseError('The disk’s new partition did not appear.')
    partition = children[0]['path']
    report({'progress': f'Making a {title} volume…'})
    if form == 'dos':
        run(['mkfs.fat', '-F', '32', '-n', name, '--', partition], tools)
    elif form == 'exfat':
        run(['mkfs.exfat', '-L', name, '--', partition], tools)
    elif form == 'linux':
        # The person who erased it owns its top folder, as a disk they made should be theirs.
        run(['mkfs.ext4', '-F', '-q', '-L', name, '-E', f'root_owner={owner[0]}:{owner[1]}', '--', partition], tools)
    else:
        run(['mkfs.hfsplus', '-v', name, partition], tools)
    settle(tools)
    return {'device': path, 'partition': partition, 'name': name, 'format': form}
