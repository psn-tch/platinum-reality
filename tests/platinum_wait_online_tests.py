#!/usr/bin/env python3
"""platinum-wait-online over a stand-in /sys/class/net and a stand-in systemd-networkd-wait-online that
answers "routable" only for the devices named in a file: a Wi-Fi card that appears after the helper
starts, a network that never comes, and a computer with no network devices yet."""
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import time
import unittest

HELPER = Path(__file__).resolve().parents[1] / 'scripts/platinum-wait-online'


class WaitOnlineTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        root = Path(self.folder.name)
        self.net, self.routable, self.calls = root / 'net', root / 'routable', root / 'calls'
        self.net.mkdir()
        self.routable.write_text('')
        waiter = root / 'waiter'
        waiter.write_text(f"""#!/bin/sh
echo "$@" >> {self.calls}
for argument in "$@"; do
    case "$argument" in --interface=*) grep -qx "${{argument#--interface=}}" {self.routable} && exit 0 ;; esac
done
sleep 0.3
exit 1
""")
        waiter.chmod(0o755)
        self.environment = dict(os.environ, PLATINUM_WAIT_ONLINE_NET=str(self.net),
                                PLATINUM_WAIT_ONLINE_WAITER=str(waiter), PLATINUM_WAIT_ONLINE_SECONDS='4')

    def tearDown(self):
        self.folder.cleanup()

    def device(self, name, real=True):
        (self.net / name).mkdir()
        if real:
            (self.net / name / 'device').mkdir()

    def run_helper(self):
        started = time.monotonic()
        result = subprocess.run(['/bin/sh', str(HELPER)], env=self.environment, capture_output=True, text=True, timeout=20)
        return result, time.monotonic() - started

    def test_a_wifi_card_that_appears_later_is_waited_for(self):
        self.device('enp4s0')
        self.device('lo', real=False)

        def wifi_arrives():
            time.sleep(1.2)
            self.device('wlan0')
            self.routable.write_text('wlan0\n')
        arrival = threading.Thread(target=wifi_arrives)
        arrival.start()
        result, seconds = self.run_helper()
        arrival.join()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertLess(seconds, 4)  # before the deadline, with room for a loaded machine
        calls = self.calls.read_text().splitlines()
        self.assertEqual(calls[0], '--any --operational-state=routable --timeout=1 --interface=enp4s0')
        self.assertIn('--interface=wlan0', calls[-1])
        self.assertNotIn('--interface=lo', self.calls.read_text())

    def test_no_network_gives_up_at_the_deadline(self):
        self.device('enp4s0')
        result, seconds = self.run_helper()
        self.assertEqual(result.returncode, 1)
        self.assertIn('within 4 seconds', result.stderr)
        # The whole wait, however far into a second it began (it once counted whole seconds).
        self.assertGreaterEqual(seconds, 3.95)
        self.assertLess(seconds, 7)

    def test_no_devices_yet_waits_without_calling_the_waiter(self):
        result, seconds = self.run_helper()
        self.assertEqual(result.returncode, 1)
        self.assertFalse(self.calls.exists())

    def test_an_already_routable_network_returns_at_once(self):
        self.device('wlan1')
        self.routable.write_text('wlan1\n')
        result, seconds = self.run_helper()
        self.assertEqual(result.returncode, 0)
        self.assertLess(seconds, 2)  # no waiting (the deadline is 4 s), with room for a loaded machine


if __name__ == '__main__':
    unittest.main()
