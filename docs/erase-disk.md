# Erase Disk

**Special ▸ Erase Disk…** erases the selected disk into one new volume, as 9.2.2's Finder did (Lily
Hewitt asked on 2026-12-31; laid out from the reference VM captures `erase-disk.png` and
`erase-format.png`, 2026-12-31).

- 9.2.2's question: “Completely erase disk named “Name” (model)?”, the new volume's **Name** (the old
  one to begin with) and its **Format**, each with the disk's size as 9.2.2 shows it (“DOS 512 MB”):
  DOS (FAT32), ExFAT, Linux (ext4), and Mac OS Extended where `mkfs.hfsplus` is installed. **Cancel**
  is the default button.
- The startup disk is refused in 9.2.2's words (“…because it is the startup disk, which contains the
  active system software.”). So is any disk that isn't removable or hot-plugged, and any disk with a
  volume the system uses: one mounted outside `/run/media` or `/media`, swap, or an encrypted, LVM or
  RAID volume.
- Erasing asks for an administrator's password **every time** (`org.platinumreality.disks.erase`,
  `auth_admin`). UDisks2 alone would let any program in the session format a removable disk without
  one.
- The helper `platinum-erase-disk` (with `platinum_erase_disk.py`) describes a disk without an
  administrator. As root it looks the disk up again itself (lsblk's tree, checked against the
  kernel's own list of mounts), puts its volumes away, wipes their signatures, writes one partition
  (an MBR table, GPT above 2 TB) and makes the volume. A Linux volume's top folder belongs to the
  person who erased it. The session then mounts the new volume as it would a newly inserted disk.

Not here: Burn CD…, and erasing a disk that isn't on the desktop.

Tests: `tests/platinum_erase_disk_tests.py` (ctest `erase-disk`: the erase's commands, the refusals,
the names each format keeps, a list without its tree); `eraseDiskAsks922sQuestionAndRefusesTheStartupDisk`
in `tests/desktop_tests.cpp`. Proven on potato (2026-12-31) on a 64 MB `scsi_debug` disk: erased from
FAT into an ext4 volume owned by lily, the startup disk and a fixed disk refused.
