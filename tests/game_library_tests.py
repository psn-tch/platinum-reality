"""scripts/game_library.py: Game Mode finds every game, from every store's own files (docs/game-mode.md).
Each test builds a small home folder the way Steam, Heroic and Lutris leave it."""
import hashlib
import importlib.util
import json
from pathlib import Path
import sqlite3
import struct
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('game_library', Path(__file__).resolve().parents[1] / 'scripts/game_library.py')
game_library = importlib.util.module_from_spec(spec)
spec.loader.exec_module(game_library)


def binary_vdf(table):
    """Steam's binary KeyValues, as Steam writes shortcuts.vdf."""
    data = b''
    for key, value in table.items():
        name = key.encode() + b'\0'
        if isinstance(value, dict):
            data += b'\x00' + name + binary_vdf(value)
        elif isinstance(value, int):
            data += b'\x02' + name + struct.pack('<I', value & 0xFFFFFFFF)
        else:
            data += b'\x01' + name + value.encode() + b'\0'
    return data + b'\x08'


def manifest(app_id, name, flags=4, played=0):
    return ('"AppState"\n{\n\t"appid"\t\t"%d"\n\t"name"\t\t"%s"\n\t"StateFlags"\t\t"%d"\n'
            '\t"LastPlayed"\t\t"%d"\n}\n' % (app_id, name, flags, played))


class GameLibraryTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name)
        self.addCleanup(self.folder.cleanup)
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        self.environment = {'PATH': str(self.bin), 'HOME': str(self.root / 'home')}
        self.steam = self.root / 'home/.local/share/Steam'

    def program(self, name):
        (self.bin / name).write_text('#!/bin/sh\n')
        (self.bin / name).chmod(0o755)
        return str(self.bin / name)

    def write(self, path, content):
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        (path.write_bytes if isinstance(content, bytes) else path.write_text)(content)
        return path

    def scan(self, profile=None):
        return game_library.scan(self.environment, profile)

    def test_steam_games_in_every_library_folder_without_its_tools(self):
        other = self.root / 'drive'
        self.write(self.steam / 'steamapps/libraryfolders.vdf',
                   '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n\t"1"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n'
                   '\t"2"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n}\n' % (self.steam, other, self.root / 'unplugged'))
        self.write(self.steam / 'steamapps/appmanifest_105600.acf', manifest(105600, 'Terraria', played=200))
        self.write(self.steam / 'steamapps/appmanifest_1493710.acf', manifest(1493710, 'Proton Experimental'))
        self.write(self.steam / 'steamapps/appmanifest_228980.acf', manifest(228980, 'Steamworks Common Redistributables'))
        self.write(self.steam / 'steamapps/appmanifest_70.acf', manifest(70, 'Half-Life', flags=1026))  # updating, not installed
        self.write(other / 'steamapps/appmanifest_413150.acf', manifest(413150, 'Stardew Valley', played=100))
        self.write(self.steam / 'appcache/librarycache/413150/1742d40d/library_600x900.jpg', b'jpg')  # Steam's 2025 layout
        self.write(self.steam / 'appcache/librarycache/105600_header.jpg', b'jpg')  # Steam's older flat layout
        games = self.scan()['games']
        self.assertEqual([g['name'] for g in games], ['Terraria', 'Stardew Valley'])  # most recently played first
        terraria, stardew = games
        self.assertEqual((terraria['id'], terraria['appId'], terraria['launch']), ('steam:105600', 105600,
                                                                                    {'kind': 'steam', 'gameId': '105600'}))
        self.assertTrue(stardew['art']['portrait'].endswith('413150/1742d40d/library_600x900.jpg'))
        self.assertTrue(terraria['art']['header'].endswith('105600_header.jpg'))
        self.assertEqual(terraria['art']['portrait'], '')

    def test_non_steam_shortcuts_launch_through_steam_with_their_own_id(self):
        app_id = 0xD3F1A2B4
        self.write(self.steam / 'steamapps/libraryfolders.vdf', '')
        self.write(self.steam / 'userdata/41/config/shortcuts.vdf', binary_vdf({'shortcuts': {
            '0': {'appid': app_id, 'AppName': 'VHOLUME.exe', 'Exe': '"/games/VHOLUME.exe"', 'LastPlayTime': 50},
            '1': {'appid': 12345, 'AppName': 'Hidden', 'IsHidden': 1},
            '2': {'appid': 0x81000001, 'appname': 'Noita', 'tags': {'0': 'favorite'}}}}))
        self.write(self.steam / f'userdata/41/config/grid/{app_id}p.png', b'png')
        games = self.scan()['games']
        self.assertEqual([g['name'] for g in games], ['VHOLUME', 'Noita'])
        self.assertEqual(games[0]['appId'], app_id)
        self.assertEqual(games[0]['launch'], {'kind': 'steam', 'gameId': str((app_id << 32) | 0x02000000)})
        self.assertTrue(games[0]['art']['portrait'].endswith(f'{app_id}p.png'))

    def test_heroic_gog_epic_and_side_loaded_games_with_cached_art(self):
        heroic = self.program('heroic')
        config = self.root / 'home/.config/heroic'
        art = 'https://images.gog.com/daggerfall.jpg?namespace=gamesdb'
        self.write(config / 'images-cache' / hashlib.sha256(art.encode()).hexdigest(), b'jpg')
        self.write(config / 'store_cache/gog_library.json', json.dumps({'games': [
            {'app_name': '1435829353', 'title': 'The Elder Scrolls II: Daggerfall', 'art_square': art}]}))
        self.write(config / 'gog_store/installed.json', json.dumps({'installed': [
            {'appName': '1435829353', 'install_path': '/g/Daggerfall', 'is_dlc': False},
            {'appName': '999', 'is_dlc': True}]}))
        self.write(config / 'legendaryConfig/legendary/installed.json', json.dumps({
            '8769e24080ea413b8ebca3f1b8c50951': {'title': 'Grand Theft Auto V Enhanced', 'install_path': '/g/GTAV'}}))
        self.write(config / 'sideload_apps/library.json', json.dumps({'games': [
            {'app_name': 'wWesoora8c7anN1KhEiAKv', 'title': 'Kenshi', 'is_installed': True}]}))
        games = {g['name']: g for g in self.scan()['games']}
        self.assertEqual(set(games), {'The Elder Scrolls II: Daggerfall', 'Grand Theft Auto V Enhanced', 'Kenshi'})
        daggerfall = games['The Elder Scrolls II: Daggerfall']
        self.assertEqual(daggerfall['launch']['argv'],
                         [heroic, '--no-gui', 'heroic://launch?appName=1435829353&runner=gog'])
        self.assertTrue(daggerfall['art']['portrait'])
        self.assertIn('runner=sideload', games['Kenshi']['launch']['argv'][-1])
        for game in games.values():
            self.assertTrue(0x40000000 <= game['appId'] <= 0x7FFFFFFF)

    def test_heroic_and_lutris_are_skipped_when_their_program_is_gone(self):
        self.write(self.root / 'home/.config/heroic/gog_store/installed.json',
                   json.dumps({'installed': [{'appName': '1', 'is_dlc': False}]}))
        self.write(self.root / 'home/.local/share/lutris/pga.db', b'')
        self.assertEqual(self.scan(), {'games': [], 'problems': []})

    def test_installed_lutris_games(self):
        lutris = self.program('lutris')
        database = self.root / 'home/.local/share/lutris/pga.db'
        database.parent.mkdir(parents=True)
        with sqlite3.connect(database) as connection:
            connection.execute('CREATE TABLE games (id INTEGER, name TEXT, slug TEXT, installed INTEGER, lastplayed INTEGER)')
            connection.executemany('INSERT INTO games VALUES (?, ?, ?, ?, ?)',
                                   [(1, 'EA App', 'ea-app', 1, 0), (2, 'Removed', 'removed', 0, 0)])
        connection.close()
        self.write(self.root / 'home/.cache/lutris/coverart/ea-app.jpg', b'jpg')
        (game,) = self.scan()['games']
        self.assertEqual((game['name'], game['launch']['argv']), ('EA App', [lutris, 'lutris:rungameid/1']))
        self.assertTrue(game['art']['portrait'])

    def test_emulators_and_hand_added_profiles(self):
        pcsx2 = self.program('pcsx2-qt')
        profile = self.root / 'profile'
        key = 'a36a636d543354a0b0546339ecaa40e2'
        self.write(profile / 'game-profiles.json', json.dumps({key: {'name': 'GTA VI', 'executable': '/bin/gta'},
                                                               '../escape': {'name': 'Bad'}}))
        games = {g['name']: g for g in self.scan(profile)['games']}
        self.assertEqual(set(games), {'PCSX2 (PlayStation 2)', 'GTA VI'})
        self.assertEqual(games['PCSX2 (PlayStation 2)']['launch']['argv'], [pcsx2, '-bigpicture', '-fullscreen'])
        self.assertEqual(games['GTA VI']['launch'], {'kind': 'profile', 'profile': key})

    def test_a_broken_store_is_reported_and_the_rest_still_show(self):
        self.write(self.steam / 'steamapps/appmanifest_105600.acf', manifest(105600, 'Terraria'))
        self.write(self.steam / 'userdata/41/config/shortcuts.vdf', b'\x00shortcuts\x00\x09bad\x00')
        result = self.scan()
        self.assertEqual([g['name'] for g in result['games']], ['Terraria'])
        self.assertEqual(result['problems'], [])  # an unreadable shortcuts file is skipped quietly
        original = game_library.SCANNERS
        game_library.SCANNERS = original + (('broken', lambda environment: 1 / 0),)
        self.addCleanup(setattr, game_library, 'SCANNERS', original)
        result = self.scan()
        self.assertEqual(len(result['games']), 1)
        self.assertEqual(result['problems'], ['broken: ZeroDivisionError: division by zero'])

    def test_a_shortcut_borrows_the_art_of_the_same_game_from_a_store(self):
        self.write(self.steam / 'steamapps/appmanifest_4348910.acf', manifest(4348910, 'Probably Stolen'))
        cover = self.write(self.steam / 'appcache/librarycache/4348910/library_600x900.jpg', b'jpg')
        self.write(self.steam / 'userdata/41/config/shortcuts.vdf', binary_vdf({'shortcuts': {
            '0': {'appid': 0x82000000, 'AppName': 'Probably Stolen.exe'}, '1': {'appid': 0x83000000, 'AppName': 'Other'}}}))
        games = {g['id']: g for g in self.scan()['games']}
        self.assertEqual(games[f'shortcut:{0x82000000}']['art']['portrait'], str(cover))
        self.assertEqual(games[f'shortcut:{0x83000000}']['art']['portrait'], '')

    def test_app_ids_are_stable_and_never_shared(self):
        self.assertEqual(game_library.stable_app_id('lutris:1'), game_library.stable_app_id('lutris:1'))
        games = [{'id': 'a', 'appId': 7, 'lastPlayed': 0, 'name': 'A'}, {'id': 'b', 'appId': 7, 'lastPlayed': 0, 'name': 'B'}]
        original = game_library.SCANNERS
        game_library.SCANNERS = (('fixed', lambda environment: [dict(g) for g in games]),)
        self.addCleanup(setattr, game_library, 'SCANNERS', original)
        first, second = self.scan()['games']
        self.assertEqual(first['appId'], 7)
        self.assertNotEqual(second['appId'], 7)


if __name__ == '__main__':
    unittest.main()
