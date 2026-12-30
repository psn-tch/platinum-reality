#!/usr/bin/env python3
"""Live-only boot receipt on the VM serial console; no network or input control."""
import json
from pathlib import Path
import time

runs = Path('/home/liveuser/.local/state/platinum-reality/session-runs')
deadline = time.monotonic() + 180
while time.monotonic() < deadline:
    for path in sorted(runs.glob('*/session.json'), reverse=True):
        try:
            if path.is_symlink() or path.stat().st_size > 262144:
                continue
            state = json.loads(path.read_text())
        except (OSError, ValueError):
            continue
        # Outside the read's try: a console that refuses the line must not look like "not ready yet".
        if state.get('ready') is True:
            print('PLATINUM_LIVE_READY ' + json.dumps({
                'ready': True, 'uptime_seconds': float(Path('/proc/uptime').read_text().split()[0]),
                'source': 'packaged supervisor session.json'}), flush=True)
            raise SystemExit(0)
    time.sleep(.5)
print('PLATINUM_LIVE_FAILED no ready session within 180 seconds', flush=True)
# Why, on the same console: the newest session run's logs and the units that failed (a live VM
# has nothing personal in them).
latest = sorted((p for p in runs.glob('*') if p.is_dir() and not p.is_symlink()), reverse=True)[:1]
for run in latest:
    for name in ('supervisor.txt', 'backend.txt', 'desktop.txt'):
        try:
            lines = (run / name).read_text(errors='replace').splitlines()[-40:]
        except OSError:
            continue
        for line in lines:
            print('PLATINUM_LIVE_LOG ' + name + ': ' + line[:300], flush=True)
if not latest:
    print('PLATINUM_LIVE_LOG no session run was started', flush=True)
try:
    import subprocess
    failed = subprocess.run(['systemctl', '--failed', '--no-legend', '--plain'], capture_output=True, text=True, timeout=10)
    for line in failed.stdout.splitlines()[:20]:
        print('PLATINUM_LIVE_LOG failed unit: ' + line[:300], flush=True)
    journal = subprocess.run(['journalctl', '-b', '-p', 'err', '--no-pager', '-o', 'short-monotonic', '-n', '40'],
                             capture_output=True, text=True, timeout=10)
    for line in journal.stdout.splitlines():
        print('PLATINUM_LIVE_LOG journal: ' + line[:300], flush=True)
except (OSError, subprocess.SubprocessError):
    pass
raise SystemExit(1)
