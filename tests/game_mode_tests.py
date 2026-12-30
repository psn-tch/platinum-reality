"""scripts/game_mode.py: what a Game Mode profile turns into, and what it refuses (docs/game-mode.md).
The session supervisor's side (the desktop closes, the game runs, a new desktop) is in
restart_desktop_tests.py."""
import importlib.util
import json
import os
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('game_mode', Path(__file__).resolve().parents[1] / 'scripts/game_mode.py')
game_mode = importlib.util.module_from_spec(spec)
spec.loader.exec_module(game_mode)

OPTIONS = {'--adaptive-sync', '--hdr-enabled', '--expose-wayland', '--steam', '--mangoapp'}


class GameModeTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.root = Path(self.folder.name)
        self.addCleanup(self.folder.cleanup)
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        for name in ('steam', 'wine', 'gamemoderun', 'game'):
            (self.bin / name).write_text('#!/bin/sh\n')
            (self.bin / name).chmod(0o755)
        self.environment = {'PATH': str(self.bin), 'HOME': str(self.root), 'XDG_DATA_HOME': str(self.root / 'data'),
                            'XDG_DATA_DIRS': str(self.root / 'none')}

    def build(self, **profile):
        return game_mode.build(game_mode.validate({'name': 'Game', **profile}), self.environment, OPTIONS, '/gs')

    def test_a_plain_program_runs_at_the_screens_size_without_scaling(self):
        command, extra = self.build(executable='game', arguments=['-windowed'])
        self.assertEqual(command, ['/gs', '--fullscreen', '--expose-wayland', '--', str(self.bin / 'game'), '-windowed'])
        self.assertEqual(extra, {})

    def test_a_smaller_game_resolution_is_fitted_and_only_upscaled_when_asked(self):
        command, _ = self.build(executable='game', render='1280x720', fps=40)
        self.assertEqual(command[1:10], ['--fullscreen', '-w', '1280', '-h', '720', '-S', 'fit', '-F', 'linear'])
        self.assertEqual(command[10:12], ['-r', '40'])
        command, _ = self.build(executable='game', render='1280x720', upscaler='nis')
        self.assertIn('nis', command)

    def test_steam_wine_and_feral_gamemode(self):
        command, _ = self.build(kind='steam', executable='1174180')
        self.assertIn('--steam', command)
        self.assertEqual(command[command.index('--') + 1:],
                         [str(self.bin / 'steam'), '-gamepadui', 'steam://rungameid/1174180'])
        exe = self.root / 'Games/game.exe'
        exe.parent.mkdir()
        exe.write_text('')
        (self.root / 'prefix').mkdir()
        command, extra = self.build(kind='wine', executable='~/Games/game.exe', wineprefix='~/prefix', gamemode=True)
        self.assertEqual(command[command.index('--') + 1:], [str(self.bin / 'gamemoderun'), str(self.bin / 'wine'), str(exe)])
        self.assertEqual(extra, {'WINEPREFIX': str(self.root / 'prefix')})

    def test_the_overlay_uses_mangoapp_or_the_mangohud_layer(self):
        with self.assertRaisesRegex(game_mode.GameModeError, 'MangoHud'):
            self.build(executable='game', overlay=True)
        layer = self.root / 'data/vulkan/implicit_layer.d'
        layer.mkdir(parents=True)
        (layer / 'MangoHud.x86_64.json').write_text('{}')
        command, extra = self.build(executable='game', overlay=True)
        self.assertEqual(extra, {'MANGOHUD': '1'})
        (self.bin / 'mangoapp').write_text('#!/bin/sh\n')
        (self.bin / 'mangoapp').chmod(0o755)
        command, extra = self.build(executable='game', overlay=True)
        self.assertIn('--mangoapp', command)
        self.assertEqual(extra, {})

    def test_a_profile_from_the_first_game_mode_still_plays(self):
        old = {'name': 'GTA VI (Dedicated Gamescope)', 'kind': 'native', 'executable': str(self.bin / 'game'),
               'arguments': [], 'render': '1280x720', 'output': '', 'fps': 0, 'upscaler': 'linear',
               'vrr': False, 'hdr': False, 'overlay': False}
        command, _ = game_mode.build(game_mode.validate(old), self.environment, OPTIONS, '/gs')
        self.assertEqual(command, ['/gs', '--fullscreen', '-w', '1280', '-h', '720', '-S', 'fit', '-F', 'linear',
                                   '--expose-wayland', '--', str(self.bin / 'game')])

    def test_refusals_say_what_to_fix(self):
        cases = [({'kind': 'flatpak'}, 'Program, Steam or Wine'), ({'render': '720p'}, '1280x720'),
                 ({'fps': 45}, '30, 40 or 60'), ({'upscaler': 'dlss'}, 'scaling'), ({'vrr': 'yes'}, 'vrr'),
                 ({'arguments': 'one'}, 'arguments')]
        for change, message in cases:
            with self.assertRaisesRegex(game_mode.GameModeError, message):
                game_mode.validate({'name': 'Game', 'executable': 'game', **change})
        for change, message in [({'executable': 'missing'}, 'could not be found'),
                                ({'executable': 'relative/game'}, 'full path'),
                                ({'kind': 'steam', 'executable': 'Portal'}, 'App ID'),
                                ({'kind': 'wine', 'executable': '/nowhere.exe'}, '.exe'),
                                ({'executable': 'game', 'hdr': True}, None)]:
            if message is None:
                with self.assertRaisesRegex(game_mode.GameModeError, '--hdr-enabled'):
                    game_mode.build(game_mode.validate({'name': 'G', **change}), self.environment, set(), '/gs')
                continue
            with self.assertRaisesRegex(game_mode.GameModeError, message):
                self.build(**change)

    def test_the_game_gets_no_session_controls(self):
        clean = game_mode.game_environment({'PLATINUM_SESSION_CONTROL': '/run/x', 'PLATINUM_GAME_MODE': '76',
                                            'HOME': '/home/me'}, {'MANGOHUD': '1'})
        self.assertEqual(clean, {'HOME': '/home/me', 'MANGOHUD': '1'})

    def test_a_request_is_used_once(self):
        (self.root / game_mode.REQUEST).write_text(json.dumps({'profile': 'a' * 32}))
        self.assertEqual(game_mode.take_request(self.root)['profile'], 'a' * 32)
        self.assertFalse((self.root / game_mode.REQUEST).exists())
        with self.assertRaisesRegex(game_mode.GameModeError, 'not asked'):
            game_mode.take_request(self.root)
        # Without a profile, Game Mode opens on its library; a malformed key is still refused.
        (self.root / game_mode.REQUEST).write_text(json.dumps({'memAvailable': 5}))
        self.assertNotIn('profile', game_mode.take_request(self.root))
        (self.root / game_mode.REQUEST).write_text(json.dumps({'profile': '../x'}))
        with self.assertRaisesRegex(game_mode.GameModeError, 'No game'):
            game_mode.take_request(self.root)
        os.symlink('/etc/hostname', self.root / game_mode.REQUEST)
        with self.assertRaises(OSError):
            game_mode.take_request(self.root)

    def test_the_launcher_runs_inside_one_steam_mode_gamescope(self):
        command = game_mode.launcher_command('/gs', OPTIONS, '/lib/platinum-game-mode', '/p', '/lib/game_library.py',
                                             start='profile:' + 'a' * 32, control='/run/s/game-mode.sock')
        self.assertEqual(command[:4], ['/gs', '--fullscreen', '--steam', '--expose-wayland'])
        self.assertEqual(command[command.index('--') + 1:],
                         ['/lib/platinum-game-mode', '--profile', '/p', '--library', '/lib/game_library.py',
                          '--game-mode-script', str(Path(game_mode.__file__).resolve()), '--close-steam',
                          '--start', 'profile:' + 'a' * 32, '--control-socket', '/run/s/game-mode.sock'])

    def test_a_hand_added_game_s_own_command_for_the_launcher(self):
        game, extra = game_mode.game_command(game_mode.validate({'kind': 'steam', 'executable': '1174180'}),
                                             self.environment)
        self.assertEqual(game, [str(self.bin / 'steam'), 'steam://rungameid/1174180'])
        game, _ = game_mode.game_command(game_mode.validate({'executable': 'game', 'gamemode': True}), self.environment)
        self.assertEqual(game, [str(self.bin / 'gamemoderun'), str(self.bin / 'game')])


if __name__ == '__main__':
    unittest.main()
