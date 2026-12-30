#!/usr/bin/env python3
"""Offline test of settings per plugin (docs/18 "Settings"). Stdlib only. Starts its own server with tools/plugin_tests/settings as
the only plugin, edits its settings file and reloads it (about 10 s).

  python -I tools/settings_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_settings_')
folder = os.path.join(tmp, 'plugins', 'settings')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'settings'), folder)
log, mine = os.path.join(tmp, 'server.log'), os.path.join(tmp, 'plugin_settings', 'settings.toml')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


def write(path, value):
    with open(path, 'wb') as f:
        f.write(value.encode())


def reload(want, what):
    at = len(read(log))
    write(os.path.join(tmp, 'cmd.txt'), 'plugin reload settings\n')
    end = time.monotonic() + 4
    while time.monotonic() < end and want not in read(log)[at:]:
        time.sleep(0.05)
    check(want in read(log)[at:], f'{what}: {want}')
    return read(log)[at:]


with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', '43134', '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                            '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(1)
    check('got 3 o"ne false a+b nil nil' in read(log), 'the defaults')
    check('locked true' in read(log), "a plugin can't change them")
    made = read(mine)
    print(made)
    check(all(x in made.splitlines() for x in ('#enabled = false', '# How many', '#count = 3', '#loud = false', '#words = ["a", "b"]')),
          'the file is made with everything commented out')
    reload('got 3 o"ne false a+b nil nil', 'the new file changes nothing')
    write(mine, made.replace('#count = 3', 'count = 5').replace('#words = ["a", "b"]', 'words = []'))
    reload('got 5 o"ne false  nil nil', 'changed settings')
    write(os.path.join(folder, 'settings.toml'), 'count = 4\nname = "new"\nloud = true\nwords = ["z"]\nextra = 1\n')
    reload('got 5 new true  nil nil', 'an update: changes stay, new defaults for the rest')
    check(read(mine) == made.replace('#count = 3', 'count = 5').replace('#words = ["a", "b"]', 'words = []'), 'and the file is left alone')
    write(mine, '\ufeffcount = -1.5 # mine\r\nloud = false\r\nold = 1\r\n')
    got = reload('got -1.5 new false z nil nil', 'from Notepad, and a setting it lost')
    check("has 'old', which this plugin doesn't know" in got, 'an unknown setting is only told')
    for bad, why in (('count = "5"', 'count must be a number'), ('count = lots', "line 1: bad value 'lots'"), ('words = "a"', 'words must be a list'),
                     ('enabled = 0', 'enabled must be true or false'), ('count 5', 'line 1: expected key = value')):
        write(mine, bad + '\n')
        check('got ' not in reload('failed: plugin_settings/settings.toml', f'refused: {bad}') and why in read(log), f'  {why}')
    write(mine, 'enabled = false\n')
    reload('off (enabled = false in plugin_settings/settings.toml)', 'turned off')
    toml = os.path.join(folder, 'plugin.toml')
    write(toml, read(toml) + 'enabled = false\n')
    write(mine, '')
    reload('off (enabled = false in plugin.toml)', 'off by default')
    write(mine, 'enabled = true\n')
    reload('got 4 new true z nil nil', 'turned on')
    write(os.path.join(folder, 'settings.toml'), 'enabled = 1\n')
    reload("settings.toml can't have a setting named enabled", 'the name enabled is taken')
    os.remove(os.path.join(folder, 'settings.toml'))
    os.remove(mine)
    reload('off (enabled = false in plugin.toml)', 'a plugin without settings')
    check('#enabled = false' in read(mine), 'gets a file too')
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
