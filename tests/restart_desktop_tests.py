"""Restart Desktop in the session supervisor (Lily Hewitt, 2026-11-12): a desktop that exits with
RESTART_DESKTOP_EXIT is replaced by a new one in the same session, without Log In; any other exit
ends the session as before. Runs scripts/standalone-session.py nested in an owned headless Sway
(private runtime directory, no input devices), with a stand-in desktop: native-probe full screen.
Never touches a user's session.
"""
import json
import os
from pathlib import Path
import shutil
import socket
import signal
import subprocess
import sys
import tempfile
import time
import unittest

PROJECT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get('FRANKENSTEIN_BUILD_DIR', PROJECT / 'build'))

# The stand-in desktop: full screen until `exit-code` appears in its folder, then it exits with the
# code written there (once). Each start is counted in `starts`.
LAUNCHER = """#!/usr/bin/env python3
import os, signal, subprocess, sys, time
here = os.path.dirname(os.path.abspath(__file__))
# As the real desktop's Startup Items, first thing: a once-per-login note in the supervisor's folder.
control = os.environ.get('PLATINUM_SESSION_CONTROL')
if control:
    try:
        open(os.path.join(os.path.dirname(control), 'startup-items-started'), 'x').close()
    except FileExistsError:
        pass
with open(os.path.join(here, 'starts'), 'a') as starts:
    starts.write('%d %s %s\\n' % (os.getpid(), os.environ.get('PLATINUM_DESKTOP_RESTART', '-'),
                                   os.environ.get('PLATINUM_GAME_MODE', '-')))
# native-probe registers on a session bus; like the real launcher, each desktop has its own.
probe = subprocess.Popen(['dbus-run-session', '--', {probe!r}, 'Desktop', '--start-fullscreen'],
                         start_new_session=True)
order = os.path.join(here, 'exit-code')
while probe.poll() is None:
    if os.path.exists(order):
        code = int(open(order).read())
        os.remove(order)
        os.killpg(probe.pid, signal.SIGTERM)
        probe.wait(5)
        sys.exit(code)
    time.sleep(0.05)
sys.exit(probe.returncode)
"""


# Game Mode's stand-ins: Gamescope records how it was run and runs the game; powerprofilesctl keeps
# its profile in a file, never the computer's.
GAMESCOPE = """#!/usr/bin/env python3
import json, os, subprocess, sys
if sys.argv[1:] == ['--help']:
    sys.stderr.write('  --adaptive-sync\\n  --hdr-enabled\\n  --expose-wayland\\n  --steam\\n')
    sys.exit(0)
with open({record!r}, 'w') as record:
    json.dump({{'argv': sys.argv[1:], 'environment': dict(os.environ)}}, record)
code = subprocess.run(sys.argv[sys.argv.index('--') + 1:]).returncode
# As NVIDIA's Gamescope did on 2026-12-31: dies with SIGSEGV on its way out, after the launcher left.
if os.path.exists({crash!r}):
    import signal
    os.kill(os.getpid(), signal.SIGSEGV)
sys.exit(code)
"""
# The Game Mode launcher's stand-in: records how it was started, answers on its control socket as
# platinum-game-mode does, chooses a power profile as it does for a game, and leaves on "return".
GAME_LAUNCHER = """#!/usr/bin/env python3
import json, os, socket, subprocess, sys
arguments = sys.argv[1:]
with open({record!r}, 'w') as record:
    json.dump({{'argv': arguments, 'environment': dict(os.environ)}}, record)
subprocess.run(['powerprofilesctl', 'set', 'performance'])
server = socket.socket(socket.AF_UNIX)
server.bind(arguments[arguments.index('--control-socket') + 1])
server.listen()
while True:
    peer, _ = server.accept()
    line = peer.recv(64)
    peer.sendall(b'ok\\n')
    with open({commands!r}, 'a') as commands:
        commands.write(line.decode())
    if line == b'return\\n':
        # As platinum-game-mode's Return to Desktop: the mark the session reads, then leave.
        with open(arguments[arguments.index('--control-socket') + 1] + '.leaving', 'w') as leaving:
            leaving.write('1\\n')
        sys.exit(0)
"""
POWER = """#!/bin/sh
case "$1" in get) cat {state!r} ;; set) printf %s "$2" > {state!r} ;; *) exit 2 ;; esac
"""


def wait(condition, timeout, step=0.05):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = condition()
        if value:
            return value
        time.sleep(step)
    return condition()


class RestartDesktopTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        for tool in ('sway', 'swaymsg', 'swaylock', 'swayidle'):
            if not shutil.which(tool):
                raise unittest.SkipTest(tool + ' is not installed')
        if not (BUILD / 'native-probe').is_file():
            raise unittest.SkipTest('native-probe is not built')
        # KEEP_RESTART_TEST=1 keeps the folder (its evidence) for a look afterwards.
        cls.directory = (tempfile.TemporaryDirectory() if not os.environ.get('KEEP_RESTART_TEST')
                         else __import__('types').SimpleNamespace(name=tempfile.mkdtemp(), cleanup=lambda: None))
        root = Path(cls.directory.name)
        cls.runtime = root / 'runtime'
        cls.runtime.mkdir(mode=0o700)
        (root / 'sway.conf').write_text('xwayland disable\nswaybg_command -\nswaynag_command -\n'
                                        'output HEADLESS-1 resolution 1024x700 position 0 0\n')
        environment = {k: v for k, v in os.environ.items()
                       if k not in ('WAYLAND_DISPLAY', 'DISPLAY', 'SWAYSOCK', 'I3SOCK', 'XDG_SESSION_ID',
                                    'WAYLAND_SOCKET', 'QT_QPA_PLATFORM', 'QT_PLUGIN_PATH', 'QT_STYLE_OVERRIDE')}
        environment.update(XDG_RUNTIME_DIR=str(cls.runtime), WLR_BACKENDS='headless', WLR_HEADLESS_OUTPUTS='1',
                           WLR_LIBINPUT_NO_DEVICES='1', WLR_RENDERER='pixman')
        cls.log = open(root / 'sway.txt', 'wb')
        cls.sway = subprocess.Popen(['sway', '--config', str(root / 'sway.conf')], env=environment,
                                    stdin=subprocess.DEVNULL, stdout=cls.log, stderr=subprocess.STDOUT,
                                    start_new_session=True)
        if not wait(lambda: [p for p in cls.runtime.glob('wayland-*') if p.is_socket()], 15) or cls.sway.poll() is not None:
            cls.tearDownClass()
            raise RuntimeError('Owned headless Sway did not start; see ' + str(root / 'sway.txt'))
        display = [p for p in cls.runtime.glob('wayland-*') if p.is_socket()][0]
        cls.environment = dict(environment, WAYLAND_DISPLAY=str(display), QT_QUICK_BACKEND='software',
                               FRANKENSTEIN_NATIVE_TEST='1',
                               HOME=str(root / 'home'), XDG_CONFIG_HOME=str(root / 'config'),
                               XDG_DATA_HOME=str(root / 'data'), XDG_STATE_HOME=str(root / 'state'),
                               XDG_CACHE_HOME=str(root / 'cache'))
        for key in ('WLR_BACKENDS', 'WLR_HEADLESS_OUTPUTS', 'WLR_LIBINPUT_NO_DEVICES', 'WLR_RENDERER'):
            cls.environment.pop(key)
        for part in ('home', 'config', 'data', 'state', 'cache'):
            (root / part).mkdir()

    @classmethod
    def tearDownClass(cls):
        if getattr(cls, 'sway', None) and cls.sway.poll() is None:
            os.killpg(cls.sway.pid, signal.SIGTERM)
            cls.sway.wait(10)
        if getattr(cls, 'log', None):
            cls.log.close()
        cls.directory.cleanup()

    def supervise(self, name, prepare=None, through_link=False):
        stage = Path(self.directory.name) / name
        stage.mkdir()
        environment = prepare(stage) if prepare else self.environment
        launcher = stage / 'platinum-reality'
        launcher.write_text(LAUNCHER.format(probe=str(BUILD / 'native-probe')))
        launcher.chmod(0o755)
        evidence = stage / 'evidence'
        script = PROJECT / 'scripts/standalone-session.py'
        if through_link:
            # As Log In's installed-package folder starts it (Lily's session, 2026-12-30): a link to
            # the script with nothing else beside it.
            (stage / 'installed-package').mkdir()
            (stage / 'installed-package/standalone-session.py').symlink_to(script)
            script = stage / 'installed-package/standalone-session.py'
        child = subprocess.Popen([sys.executable, '-B', str(script),
                                  '--nested-check', '--launcher', str(launcher), '--evidence', str(evidence),
                                  '--profile', str(stage / 'profile')],
                                 env=environment, stdin=subprocess.DEVNULL,
                                 stdout=(stage / 'supervisor-out.txt').open('wb'), stderr=subprocess.STDOUT)
        self.addCleanup(lambda: child.poll() is None and (child.send_signal(signal.SIGTERM), child.wait(20)))
        return child, stage, evidence / 'session.json'

    @staticmethod
    def read(path):
        try:
            return json.loads(path.read_text())
        except (OSError, ValueError):
            return {}

    def test_restart_starts_a_new_desktop_in_the_same_session(self):
        child, stage, state = self.supervise('restart')
        first = wait(lambda: (s := self.read(state)).get('ready') and s, 30)
        self.assertTrue(first, 'The first desktop never became ready')
        backend = first['backend_pid']
        (stage / 'exit-code').write_text('75')
        second = wait(lambda: (s := self.read(state)).get('desktop_restarts') == 1 and s.get('ready') and s, 30)
        self.assertTrue(second, self.read(state))
        self.assertNotEqual(second['launcher_pid'], first['launcher_pid'])
        self.assertEqual(second['backend_pid'], backend)  # the same Sway: no new session, no Log In
        self.assertNotIn('desktop_exit', second)
        self.assertIsNone(child.poll())
        starts = (stage / 'starts').read_text().splitlines()
        self.assertEqual(len(starts), 2)
        # Each desktop is told this supervisor can restart it.
        self.assertTrue(all(line.split()[1] == '75' for line in starts), starts)
        self.assertIn('desktop: restart 1 requested', (stage / 'evidence/supervisor.txt').read_text())
        # Any other exit still ends the session.
        (stage / 'exit-code').write_text('0')
        # Log Out ends the session with 0 (SDDM reads a 1 as an authentication error and then never
        # shows its login screen again), and the desktop's startup-items-started is cleaned up. The
        # stand-ins' own folders (dconf, at-spi) keep this test's runtime folder from going.
        self.assertEqual(child.wait(30), 0)
        self.assertFalse((Path(self.read(state)['control']).parent / 'startup-items-started').exists())
        self.assertEqual(self.read(state).get('desktop_exit'), 0)
        self.assertTrue(self.read(state).get('finished'))
        self.assertEqual(len((stage / 'starts').read_text().splitlines()), 2)

    def game_mode_tools(self, stage):
        tools = stage / 'bin'
        tools.mkdir()
        (tools / 'gamescope').write_text(GAMESCOPE.format(record=str(stage / 'gamescope.json'), crash=str(stage / 'gamescope-crashes')))
        (tools / 'powerprofilesctl').write_text(POWER.format(state=str(stage / 'power')))
        (stage / 'power').write_text('balanced')
        (stage / 'game').write_text('#!/bin/sh\nexec sleep 600\n')
        for path in (tools / 'gamescope', tools / 'powerprofilesctl', stage / 'game'):
            path.chmod(0o755)
        return dict(self.environment, PATH=str(tools) + ':' + self.environment['PATH'])

    def launcher_tools(self, stage):
        environment = self.game_mode_tools(stage)
        launcher = stage / 'platinum-game-mode'
        launcher.write_text(GAME_LAUNCHER.format(record=str(stage / 'launcher.json'), commands=str(stage / 'launcher-commands')))
        launcher.chmod(0o755)
        return dict(environment, PLATINUM_GAME_MODE_LAUNCHER=str(launcher))

    def choose_game(self, stage, profile):
        folder = stage / 'profile'
        folder.mkdir(exist_ok=True)
        (folder / 'game-profiles.json').write_text(json.dumps({'0' * 32: profile}))
        (folder / 'game-mode-request.json').write_text(json.dumps({'profile': '0' * 32, 'memAvailable': 1024}))
        # The desktop's note of what to reopen, as written when it closed long ago.
        (folder / 'reopen-after-restart.json').write_text(json.dumps({'shell': ['calculator'],
                                                                       'written': int(time.time()) - 3600}))
        (stage / 'exit-code').write_text('76')

    def control(self, state, command):
        return subprocess.run([sys.executable, '-B', str(PROJECT / 'scripts/standalone-session.py'),
                               '--control', self.read(state)['control'], command],
                              env=self.environment, capture_output=True, timeout=20)

    def test_game_mode_runs_the_game_alone_then_a_new_desktop(self):
        child, stage, state = self.supervise('game', self.game_mode_tools)
        first = wait(lambda: (s := self.read(state)).get('ready') and s, 30)
        self.assertTrue(first, 'The first desktop never became ready')
        self.assertEqual((stage / 'starts').read_text().split()[2], '76')  # Game Mode is offered
        self.choose_game(stage, {'name': 'Test Game', 'kind': 'program', 'executable': str(stage / 'game'),
                                 'arguments': ['--level', 'one two'], 'render': '1280x720', 'fps': 30,
                                 'upscaler': 'fsr', 'performance': True})
        playing = wait(lambda: (s := self.read(state)).get('game_mode') and s, 30)
        self.assertTrue(playing, (stage / 'evidence/supervisor.txt').read_text())
        self.assertEqual(playing['backend_pid'], first['backend_pid'])  # the same Sway, still locked by it
        run = wait(lambda: self.read(stage / 'gamescope.json'), 10)
        self.assertEqual(run['argv'], ['--fullscreen', '-w', '1280', '-h', '720', '-S', 'fit', '-F', 'fsr',
                                       '-r', '30', '--expose-wayland', '--', str(stage / 'game'),
                                       '--level', 'one two'])
        # The game can't reach the closed desktop's session control, and has the person's runtime.
        self.assertNotIn('PLATINUM_SESSION_CONTROL', run['environment'])
        self.assertEqual(run['environment']['XDG_RUNTIME_DIR'], str(self.runtime))
        self.assertEqual((stage / 'power').read_text(), 'performance')
        self.assertFalse((stage / 'profile/game-mode-request.json').exists())  # used once
        self.assertEqual(len((stage / 'starts').read_text().splitlines()), 1)  # no desktop meanwhile
        # Command-Option-Escape, or the same from another terminal.
        self.assertEqual(self.control(state, 'exit-game').returncode, 0)
        back = wait(lambda: (s := self.read(state)).get('ready') and not s.get('game_mode')
                    and len((stage / 'starts').read_text().splitlines()) == 2 and s, 30)
        self.assertTrue(back, (stage / 'evidence/supervisor.txt').read_text())
        self.assertEqual((stage / 'power').read_text(), 'balanced')
        last = self.read(stage / 'profile/game-mode-last.json')
        self.assertEqual((last['profile'], last['ended']), ('Test Game', 'control request'))
        # Dated as the game ended, so the new desktop reopens the applications after a long game.
        reopen = self.read(stage / 'profile/reopen-after-restart.json')
        self.assertLess(abs(reopen['written'] - time.time()), 60)
        self.assertEqual(reopen['shell'], ['calculator'])
        self.assertIsNone(child.poll())

    def test_game_mode_runs_the_launcher_in_steam_mode_gamescope_then_a_new_desktop(self):
        child, stage, state = self.supervise('launcher', self.launcher_tools, through_link=True)
        self.assertTrue(wait(lambda: self.read(state).get('ready'), 30))
        # Offered though the supervisor was started through a link, as Lily's session starts it.
        self.assertEqual((stage / 'starts').read_text().split()[2], '76')
        folder = stage / 'profile'
        folder.mkdir(exist_ok=True)
        # Special > Game Mode: no game named, so the launcher opens on its library.
        (folder / 'game-mode-request.json').write_text(json.dumps({'memAvailable': 1024}))
        (folder / 'reopen-after-restart.json').write_text(json.dumps({'shell': ['calculator'], 'written': 0}))
        (stage / 'exit-code').write_text('76')
        playing = wait(lambda: (s := self.read(state)).get('game_mode') and s, 30)
        self.assertTrue(playing, (stage / 'evidence/supervisor.txt').read_text())
        run = wait(lambda: self.read(stage / 'gamescope.json'), 10)
        self.assertEqual(run['argv'][:3], ['--fullscreen', '--steam', '--expose-wayland'])
        launched = wait(lambda: self.read(stage / 'launcher.json'), 10)
        arguments = launched['argv']
        self.assertEqual(arguments[arguments.index('--profile') + 1], str(folder))
        self.assertTrue(arguments[arguments.index('--library') + 1].endswith('scripts/game_library.py'))
        self.assertIn('--close-steam', arguments)
        self.assertNotIn('--start', arguments)
        socket_path = arguments[arguments.index('--control-socket') + 1]
        self.assertNotIn('PLATINUM_SESSION_CONTROL', launched['environment'])
        self.assertEqual(launched['environment']['XDG_RUNTIME_DIR'], str(self.runtime))
        self.assertEqual(wait(lambda: (stage / 'power').read_text() == 'performance', 10), True)
        self.assertTrue(wait(lambda: os.path.exists(socket_path), 10))
        # Command-Q, or the same from another terminal: the launcher quits its game and stays.
        self.assertEqual(self.control(state, 'quit-game').returncode, 0)
        self.assertEqual((stage / 'launcher-commands').read_text(), 'quit-game\n')
        self.assertTrue(self.read(state).get('game_mode'))
        # Return to Desktop: the launcher leaves, Gamescope ends (here dying on its way out, as on
        # potato's NVIDIA card), the power profile comes back, and the game ended as asked.
        (stage / 'gamescope-crashes').write_text('1')
        with socket.socket(socket.AF_UNIX) as peer:
            peer.connect(socket_path)
            peer.sendall(b'return\n')
            self.assertEqual(peer.recv(8), b'ok\n')
        back = wait(lambda: (s := self.read(state)).get('ready') and not s.get('game_mode')
                    and len((stage / 'starts').read_text().splitlines()) == 2 and s, 30)
        self.assertTrue(back, (stage / 'evidence/supervisor.txt').read_text())
        self.assertEqual((stage / 'power').read_text(), 'balanced')
        last = self.read(stage / 'profile/game-mode-last.json')
        self.assertEqual(last['profile'], 'Game Mode')
        self.assertEqual((last['exit'], last['gamescopeSignal'], last['ended']), (0, 11, 'returned to the desktop'))
        self.assertFalse(os.path.exists(socket_path + '.leaving'))
        self.assertLess(abs(self.read(stage / 'profile/reopen-after-restart.json')['written'] - time.time()), 60)
        self.assertIsNone(child.poll())

    def test_a_game_that_cannot_start_brings_the_desktop_back(self):
        child, stage, state = self.supervise('no-game', self.game_mode_tools)
        self.assertTrue(wait(lambda: self.read(state).get('ready'), 30))
        self.choose_game(stage, {'name': 'Missing', 'kind': 'program', 'executable': str(stage / 'nowhere')})
        self.assertTrue(wait(lambda: len((stage / 'starts').read_text().splitlines()) == 2
                             and self.read(state).get('ready'), 30), (stage / 'evidence/supervisor.txt').read_text())
        last = self.read(stage / 'profile/game-mode-last.json')
        self.assertIn('could not be found', last.get('error', ''))
        self.assertEqual((stage / 'power').read_text(), 'balanced')
        self.assertFalse(self.read(state).get('game_mode'))
        self.assertIsNone(child.poll())

    def test_a_failing_desktop_is_not_restarted(self):
        child, stage, state = self.supervise('failure')
        self.assertTrue(wait(lambda: self.read(state).get('ready'), 30))
        (stage / 'exit-code').write_text('1')
        self.assertNotEqual(child.wait(30), 0)
        self.assertEqual(self.read(state).get('desktop_exit'), 1)
        self.assertNotIn('desktop_restarts', self.read(state))


if __name__ == '__main__':
    unittest.main()
