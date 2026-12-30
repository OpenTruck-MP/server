#!/usr/bin/env python3
"""Offline test of the public map feed (docs/04 "Public map"). Stdlib only. A small web server plays the site, the game servers
run on 43180.. and the fake clients join them (about 25 s).

  python -I tools/map_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
fails, got, answer = 0, [], {'/map': 200, '/down': 500}
tmp = tempfile.mkdtemp(prefix='ot_map_')
running = []


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


class Site(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        raw = self.rfile.read(int(self.headers['Content-Length']))
        got.append((time.monotonic(), self.path, self.headers['X-OT-Token'], raw.decode()))
        self.send_response(answer[self.path])
        self.send_header('Content-Length', '0')
        self.end_headers()

    def log_message(self, *args):
        pass


site = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Site)
threading.Thread(target=site.serve_forever, daemon=True).start()
URL = f'http://127.0.0.1:{site.server_port}'


def start(port, *args):
    folder = os.path.join(tmp, str(port))
    os.makedirs(folder, exist_ok=True)
    out = open(os.path.join(folder, 'log'), 'a')
    p = subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--http', 'off', '--plugins', 'off', '--layouts', folder, '--auth', 'optional',
                          '--cmd', os.path.join(folder, 'cmd.txt'), *args], stdout=out, stderr=out)
    running.append(p)
    return p


def join(port, name, *args):
    running.append(subprocess.Popen([sys.executable, '-I', os.path.join(TOOLS, 'fake_client.py'), '--port', str(port), '--name', name, *args],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))


def log(port):
    with open(os.path.join(tmp, str(port), 'log'), encoding='utf-8', errors='replace') as f:
        return f.read()


def bodies(path='/map'):
    return [json.loads(raw) for _, p, _, raw in list(got) if p == path]


try:
    bad = subprocess.run([EXE, '--config', 'off', '--port', '43189', '--public-map', 'maybe'], capture_output=True, text=True, timeout=5)
    check(bad.returncode == 2 and 'bad --public-map' in bad.stdout, 'a wrong value is refused')
    for value in ('', 'a b', 'http://x.com', 'x.com:', 'x.com:0', 'x.com:70000', 'x.com:1x', '-x.com', '<b>', 'x:1:2'):
        bad = subprocess.run([EXE, '--config', 'off', '--port', '43189', '--map-address', value], capture_output=True, text=True, timeout=5)
        check(bad.returncode == 2 and 'bad --map-address' in bad.stdout, f'the address {value!r} is refused')
    for port in (43180, 43184):
        os.makedirs(os.path.join(tmp, str(port)))
        with open(os.path.join(tmp, str(port), '_zones.txt'), 'w') as f:
            f.write('yard 100.4 -200.6 80 ghost map | Slow down\nsecret 5000 6000 70 ghost\nlot corners 0 0 100 0 100 -60.4 map\n')
    start(43180, '--name', 'Night "haul"', '--max', '16', '--public-map', URL + '/map', '--zones-on-map', 'on')
    start(43181)  # only this PC can join: off
    start(43182, '--public-map', 'off')
    start(43183, '--public-map', URL + '/down')
    start(43184, '--public-map', 'minimal ' + URL + '/map', '--name', 'Counts only', '--mode', 'convoy', '--traffic', 'shared', '--map-address', 'play.example.com:42871')
    time.sleep(1)
    join(43180, 'Shown', '--map', 'on', 'line', '--center', '1000,5,-2000', '--heading', '270', '--speed', '15')
    join(43184, 'Counted', '--map', 'on', 'idle')
    join(43180, 'Hidden', '--map', 'off', 'idle')
    join(43180, 'Old client', 'idle')
    time.sleep(1)
    with open(os.path.join(tmp, '43180', 'cmd.txt'), 'w') as f:
        f.write('zone add fresh 50 1 2\nzone add shy 50 3 4\nzone map shy off\n')
    time.sleep(13)
    full = [b for b in bodies() if b['online'] == 3]
    check(bool(full), f'{len(full)} updates with all three players')
    last = full[-1] if full else {'players': []}
    check([p['name'] for p in last['players']] == ['Shown'], 'only the player who said yes is in it')
    check(last.get('name') == 'Night "haul"' and last.get('max') == 16 and last.get('game') == 'ats' and last.get('locked') is False, 'the server itself')
    check(last.get('zones') == [{'name': 'yard', 'x': 100, 'z': -201, 'r': 80, 'ghost': True}, {'name': 'lot', 'x': 50, 'z': -30, 'r': 58, 'ghost': False, 'corners': [0, 0, 100, 0, 100, -60]},
                                 {'name': 'fresh', 'x': 1, 'z': 2, 'r': 50, 'ghost': False}],
          f"zones with map on, new ones start with it under --zones-on-map on: {last.get('zones')}")
    p = last['players'][0] if last['players'] else {}
    check(p.get('x', 0) > 1000 and abs(p.get('z', 0) + 2000) <= 1 and abs(p.get('heading', 0) - 90) <= 1 and abs(p.get('speed', 0) - 15) < 0.5, f'position, heading east, speed: {p}')
    check(set(p) == {'id', 'name', 'x', 'z', 'heading', 'speed', 'trailer'}, 'nothing else about the player')
    text = ''.join(raw for _, _, _, raw in got)
    check('127.0.0.1' not in text and 'Hidden' not in text and 'Old client' not in text and 'secret' not in text and 'Slow down' not in text,
          'no addresses, no hidden names, no hidden zones anywhere')
    small = [b for b in bodies() if b['name'] == 'Counts only' and b['online'] == 1]
    check(bool(small) and all(b['players'] == [] and b['zones'] == [] for b in small) and 'Counted' not in text, 'minimal: how many are on, no names, positions or zones')
    check(bool(small) and all((b['mode'], b['traffic'], b['address']) == ('convoy', True, 'play.example.com:42871') for b in small), 'mode, AI traffic and the address it was given')
    check(bool(full) and all('address' not in b and (b['mode'], b['traffic'], b['plugins'], b['password'], b['allowlist']) == ('none', False, False, False, False) for b in full),
          'no address without --map-address')
    times = [t for t, path, _, raw in got if path == '/map' and json.loads(raw)['online'] == 3]
    gaps = [b - a for a, b in zip(times, times[1:])]
    check(bool(gaps) and all(4 < g < 7 for g in gaps), f'every five seconds: {[round(g, 1) for g in gaps]}')
    tokens = {token for _, path, token, raw in got if path == '/map' and 'Counts only' not in raw}
    check(len(tokens) == 1 and re.fullmatch('[0-9a-f]{32}', next(iter(tokens))) is not None, 'one token')
    check('public map' not in log(43181) and 'public map: off' in log(43182), 'off for a local server, and with --public-map off')
    check('the site said 500' in log(43183) and len(bodies('/down')) == 1, 'a broken site: one line, and it waits before the next try')
    running[0].kill()
    running[0].wait()
    before = len(got)
    start(43180, '--public-map', URL + '/map', '--allowlist', 'on', '--auth', 'required')
    time.sleep(2.5)
    again = [g for g in got[before:] if g[1] == '/map' and 'Counts only' not in g[3]]
    check(bool(again) and again[0][2] in tokens and json.loads(again[0][3])['locked'] is True and json.loads(again[0][3])['allowlist'] is True, 'after a restart: the same token, and an allowlist server is sent too')
    check('has an allowlist and is shown too' in log(43180), 'the log says so')
finally:
    for r in running:
        r.kill()
        r.wait()
    site.shutdown()
if fails:
    print('logs:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
