"""Run actual panel/HUD widgets in an isolated GNOME Shell, with synthetic text.

Requires GNOME Shell 50 and graphics access. Does not modify the live session.
Run: python3 tests/shell_ui_smoke/run.py
"""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[2]
root = Path(tempfile.mkdtemp(prefix='sasayaku-shell-test-'))
for name in ['config', 'data', 'cache', 'runtime', 'state']:
    (root / name).mkdir(mode=0o700)
extensions = root / 'data' / 'gnome-shell' / 'extensions'
extensions.mkdir(parents=True)
shutil.copytree(repo / 'gnome-extension' / 'sasayaku@wmeddie.github', extensions / 'sasayaku@wmeddie.github')
shutil.copytree(repo / 'tests' / 'shell_ui_smoke', extensions / 'sasayaku-ui-test@local', ignore=shutil.ignore_patterns('__pycache__'))
env = dict(os.environ,
           XDG_CONFIG_HOME=str(root / 'config'), XDG_DATA_HOME=str(root / 'data'),
           XDG_CACHE_HOME=str(root / 'cache'), XDG_STATE_HOME=str(root / 'state'),
           XDG_RUNTIME_DIR=str(root / 'runtime'), GSETTINGS_BACKEND='keyfile',
           SASAYAKU_SHELL_TEST_OUTPUT=str(root), XDG_CURRENT_DESKTOP='GNOME')
for key in ['DISPLAY', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS', 'SESSION_MANAGER']:
    env.pop(key, None)
subprocess.run(['gsettings', 'set', 'org.gnome.shell', 'enabled-extensions', "['sasayaku-ui-test@local']"], env=env, check=True)
subprocess.run(['gsettings', 'set', 'org.gnome.shell', 'disable-user-extensions', 'false'], env=env, check=True)
with (root / 'shell.log').open('w') as log:
    process = subprocess.Popen(['dbus-run-session', '--', 'gnome-shell', '--wayland', '--headless', '--no-x11', '--virtual-monitor=1280x900', '--mode=user'],
                               env=env, stdout=log, stderr=log, start_new_session=True)
    try:
        process.wait(timeout=35)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGTERM)
        process.wait(timeout=5)
result_file = root / 'result.json'
print(f'Native Shell test artifacts: {root}')
if not result_file.exists():
    raise RuntimeError((root / 'shell.log').read_text()[-6000:])
result = json.loads(result_file.read_text())
assert result['success'], result['error']
print('Native menu, HUD one-shot, retry, duplicate click, dismissal and disable tests passed')
