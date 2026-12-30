#!/usr/bin/env python3
"""Offline test of the options and server_config.toml (src/options.cpp). Stdlib only, starts its own servers.

  python tools/config_test.py [path to opentruck_server.exe]

Checks: a file is used, the command line wins, true/false, lists, "", _ or - in names, UTF-8, the file next to the exe (with a
copy of the exe in a temp folder), what it says about mistakes, and the file it makes on the first start, also with every
example line switched on.
"""
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43161, 43162
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_config_')
exe = os.path.join(tmp, 'app', os.path.basename(EXE))  # on its own, so no other config file is next to it
os.mkdir(os.path.dirname(exe))
shutil.copy(EXE, exe)
beside = os.path.join(tmp, 'app', 'server_config.toml')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def write(path, text):
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)
    return path


def run(*args):
    """Runs until the port is open or it stops: (exit code or None, what it printed, /api/status)."""
    log = os.path.join(tmp, 'log')
    with open(log, 'wb') as out:
        p = subprocess.Popen([exe, *args], stdout=out, stderr=out, cwd=tmp)
    status, end = None, time.monotonic() + 5
    while status is None and p.poll() is None and time.monotonic() < end:
        try:
            ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/status', headers={'Authorization': 'Bearer test'})
            status = json.load(urllib.request.urlopen(ask, timeout=1))
        except OSError:
            time.sleep(0.05)
    code = p.poll()
    if code is None:
        p.terminate()
        p.wait()
    with open(log, encoding='utf-8', errors='replace') as f:
        return code, f.read(), status


def refused(text, want, *args):
    code, out, _ = run('--config', write(os.path.join(tmp, 'bad.toml'), text), *args)
    check(code == 2 and want in out, f'{text!r}: {want}' + ('' if want in out else f', got {out[:200]!r}'))


BASE = f'port = {PORT}\nhttp = "127.0.0.1:{HTTP}"\nadmin-token = "test"\nplugins = false\nlayouts = "layouts"\n'
write(beside, '\ufeff# mine\r\n' + BASE + 'name = "Nachtschicht für alle"  # a comment\nmax = 7\nhz = 12\nrate = 2.5\ntime = "08:30"\nweather = "rain"\n'
      'traffic = "shared"\nhandover = false\nprop-roles = ["owner", "helper"]\nmax_per_ip = 0\ndescription = ""\nallowlist = true\n')
code, out, s = run()
check(s is not None, 'server_config.toml next to the exe is used' + ('' if s else f', got {out[:300]!r}'))
s = s or {}
check(s.get('name') == 'Nachtschicht für alle', f"name, UTF-8 ({s.get('name')})")
check((s.get('max'), s.get('state_hz'), s.get('time_rate')) == (7, 12, 2.5), 'numbers')
check(s.get('time_known') and 30600 <= s.get('day_secs', 0) < 30700 and s.get('rain'), 'time and weather')
check(s.get('traffic_shared') and not s.get('handover'), 'traffic, and false = off')
check('allowlist: it' in out, 'true = on')
check('config: 17 options from ' in out and 'command line decides' not in out, 'the log says where they came from')
_, out, s = run('--max', '9', '--name', 'mine')
check(s and s['max'] == 9 and s['name'] == 'mine' and s['state_hz'] == 12, 'the command line wins, the rest stays')
check('the command line decides max, name' in out, 'and the log says so')
_, _, s = run('--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test', '--plugins', 'off')
check(s and s['max'] == 32 and s['name'] == 'opentruck server', '--config off')
other = write(os.path.join(tmp, 'other.toml'), BASE + 'max = 5\n')
_, _, s = run('--config', other)
check(s and s['max'] == 5 and s['state_hz'] == 20, '--config <file> instead of the one next to the exe')

refused('maxx = 5\n', "there is no option 'maxx'")
refused('max = 0\n', 'bad max (1..255)')
refused('max = 1.5\n', 'bad max (1..255)')
refused('port = "abc"\n', 'bad port (1..65535)')
refused('port = 70000\n', 'bad port (1..65535)')
refused('bind = "myserver.example"\n', 'bad bind (an address like 0.0.0.0)')
refused('name = My server\n', "line 1: bad value 'My' (strings need quotes)")
refused('hz = 20\n[world]\n', 'line 2: tables are not supported')
refused('max-per-ip = 1\nmax_per_ip = 2\n', 'max-per-ip is in there twice')
refused('mode = ["convoy"]\n', 'mode takes one value, not a list')
refused('traffic = "on"\n', 'bad traffic (off|local|shared|auto)')
refused('allowlist = true\nauth = "optional"\n', 'needs --auth required')
code, out, _ = run('--config', os.path.join(tmp, 'nosuch.toml'))
check(code == 2 and 'cannot read' in out, '--config with a file that is not there')
for args, want in ((['--max', 'x'], 'bad --max (1..255)'), (['--max'], '--max: needs a value'), (['--nosuch', '1'], '--nosuch: no such option')):
    code, out, _ = run('--config', 'off', *args)
    check(code == 2 and want in out, f"{' '.join(args)}: {want}")

# the file it makes
mine = ['--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test']


def made(*args):
    os.remove(beside)
    _, out, s = run(*mine, *args)
    with open(beside, encoding='utf-8') as f:
        return out, s, f.read()


out, s, text = made()
check(s and 'config: made ' in out and os.listdir(os.path.dirname(beside)).count('server_config.toml') == 1, 'no file: the first start makes one')
check('bind = "127.0.0.1"' in text and s['name'] == 'opentruck server', 'started with options, it is the same server as without a file')
out, s, text = made('--bind', '127.0.0.1', '--name', 'The "best" \\o/')
check(s and s['name'] == 'The "best" \\o/' and 'name = "The \\"best\\" \\\\o/"' in text, 'bind and name from the command line go into it')
_, out, s = run(*mine)
check(s and s['name'] == 'The "best" \\o/' and 'config: 2 options' in out, 'the next start reads it')
with open(beside, encoding='utf-8') as f:
    check(f.read() == text, "and doesn't write it again")
check(not [f for f in os.listdir(os.path.dirname(beside)) if f.endswith('.tmp')], 'nothing else left behind')
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as busy:  # a double-click. The port stops it, or it would be open to everyone
    try:
        busy.bind(('0.0.0.0', 42870))
    except OSError:
        pass  # something else has it, just as good
    os.remove(beside)
    code, out, _ = run()
    with open(beside, encoding='utf-8') as f:
        text = f.read()
    check(code == 1 and 'bind 0.0.0.0:42870 failed' in out and 'bind = "0.0.0.0"' in text and 'name = "My server"' in text, 'started without any option, it is for everyone')
full = re.sub(r'(?m)^# ([a-z-]+ = )', r'\1', text)
_, out, s = run('--config', write(other, full), *mine, '--bind', '127.0.0.1')
count = len(re.findall(r'(?m)^[a-z-]+ = ', full))
check(s and s['max'] == 16 and f'config: {count} options' in out and count > 15, f'and with all {count} lines switched on' + ('' if s else f', got {out[:200]!r}'))
print(f'{fails} failures' + (f', see {tmp}' if fails else ''))
if not fails:
    shutil.rmtree(tmp, ignore_errors=True)
sys.exit(fails)
