#!/usr/bin/env python3
"""Offline test of the rules a server sends (docs/04 "Rules", src/rules.cpp): options, the `rule` command, ot.rules and the tags in
INFO. Stdlib only, starts its own servers on 43193.. (about 20 s).

  python -I tools/rules_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
JOIN, WELCOME, KEEPALIVE, INFO_REQ, INFO, CHAT_SEND, RULES = 1, 2, 5, 8, 9, 0x60, 0x77
FATIGUE, FINES, FUEL, LIMIT, DENSITY, GAME_JOBS = 1, 2, 3, 4, 5, 7
HDR = struct.Struct('<HBBIHH')
fails, servers = 0, []
tmp = tempfile.mkdtemp(prefix='ot_rules_')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def start(port, *args, plugins='off'):
    folder = os.path.join(tmp, str(port))
    os.makedirs(folder)
    out = open(os.path.join(folder, 'log'), 'w')
    servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--auth', 'optional', '--http', 'off', '--plugins', plugins, '--layouts', folder,
                                     '--cmd', os.path.join(folder, 'cmd.txt'), *args], stdout=out, stderr=out))


def log(port):
    with open(os.path.join(tmp, str(port), 'log'), encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, port):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.port, self.id, self.seq, self.cid, self.alive = port, 0, 0, 0, 0
        self.rules, self.lists = None, 0  # None = never heard
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, 3) + b'ann')
        self.run(0.6)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', self.port))

    def run(self, secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            if self.id and time.monotonic() - self.alive > 1:
                self.alive = time.monotonic()
                self.send(KEEPALIVE)
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == RULES:
                body = d[HDR.size:]
                self.rules = dict(struct.unpack_from('<BH', body, 1 + 3 * i) for i in range(body[0])) if len(body) == 1 + 3 * body[0] else 'broken'
                self.lists += 1

    def chat(self, text):
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(text)) + text.encode())
        self.run(1.6)

    def console(self, line):
        at, path = len(log(self.port)), os.path.join(tmp, str(self.port), 'cmd.txt')
        with open(path + '.new', 'w') as f:
            f.write(line + '\n')
        os.replace(path + '.new', path)
        self.run(0.9)
        return log(self.port)[at:]


def flags(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(2)
    s.sendto(HDR.pack(0x544F, 1, INFO_REQ, 0, 0, 0) + struct.pack('<I', 7), ('127.0.0.1', port))
    d = s.recv(2048)
    return d[HDR.size + 9 + d[HDR.size + 8] + 1] & 0xf0


shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'rules'), os.path.join(tmp, 'plugins', 'rules'))
start(43193)
start(43194, '--fatigue', 'off', '--fines', 'on', '--fuel', 'player', '--speed-limit', '65mph', '--traffic-density', '5', plugins=os.path.join(tmp, 'plugins'))
try:
    for args in (('--fatigue', 'maybe'), ('--speed-limit', '5'), ('--speed-limit', '0'), ('--speed-limit', '90 miles'), ('--traffic-density', '11'), ('--traffic-density', '2.5'), ('--traffic-density', 'off'), ('--game-jobs', '2')):
        got = subprocess.run([EXE, '--config', 'off', '--port', '43195', *args], capture_output=True, text=True, timeout=5)
        check(got.returncode == 2 and 'bad ' + args[0] in got.stdout, 'refused: ' + ' '.join(args), got.stdout)
    config = os.path.join(tmp, 'c.toml')
    with open(config, 'w') as f:
        f.write('fatigue = false\nspeed-limit = 90\ntraffic-density = 0\ngame-jobs = false\nport = 43195\nauth = "optional"\nhttp = false\nplugins = false\n')
    servers.append(subprocess.Popen([EXE, '--config', config, '--layouts', tmp, '--cmd', os.path.join(tmp, 'c.txt')], stdout=subprocess.DEVNULL))
    time.sleep(0.7)
    plain, ann, conf = Player(43193), Player(43194), Player(43195)
    check(conf.rules == {FATIGUE: 0, LIMIT: 90, DENSITY: 0, GAME_JOBS: 0}, 'the same from the settings file', conf.rules)
    check(plain.id and plain.rules is None and flags(43193) == 0, 'a server without rules says nothing', plain.rules)
    check(ann.rules == {FATIGUE: 0, FINES: 1, LIMIT: 105, DENSITY: 5}, 'on joining: the ones that are set, mph as km/h', ann.rules)
    check(flags(43194) == 32 | 128, 'the server list gets the ones that are on', flags(43194))
    check('start false 105 nil 5' in log(43194) and 'bad []' in log(43194), 'ot.rules.get, and set refuses wrong values', log(43194))

    out = plain.console('rule fuel on')
    check(plain.rules == {FUEL: 1} and plain.lists >= 2 and 'fuel is on until' in out and flags(43193) == 64, 'the rule command counts right away, sent twice', (plain.rules, plain.lists))
    out = plain.console('rule speed-limit 80 km/h')
    check(plain.rules == {FUEL: 1, LIMIT: 80} and '80 km/h (50 mph)' in out, 'a speed limit', out)
    for line, want in (('rule', 'traffic-density: player'), ('rules', 'speed-limit: 80 km/h (50 mph)'), ('rule nope on', 'usage'), ('rule fuel', 'fuel takes on|off|player'), ('rule fuel 3', 'takes')):
        out = plain.console(line)
        check(want in out, f'console: {line}', out)
    plain.console('rule game-jobs off')
    check(plain.rules == {FUEL: 1, LIMIT: 80, GAME_JOBS: 0}, 'only the server\'s jobs', plain.rules)
    plain.console('rule game-jobs player')
    plain.console('rule speed-limit off')
    check(plain.rules == {FUEL: 1, LIMIT: 0}, 'off is a rule too: no limiter', plain.rules)
    plain.console('rule fuel player')
    plain.console('rule speed-limit player')
    lists = plain.lists
    check(plain.rules == {} and flags(43193) == 0, 'player gives them back', plain.rules)
    plain.run(5.5)
    check(plain.lists > lists and plain.rules == {}, 'and it is said again every 5 s, one can get lost', plain.lists - lists)

    ann = Player(43194)
    ann.chat('/race')
    check(ann.rules == {FATIGUE: 0, FINES: 1, FUEL: 1, LIMIT: 0, DENSITY: 0} and 'race true true true' in log(43194) and 'now false true 0' in log(43194), 'a plugin sets rules on top', ann.rules)
    ann.chat('/nojobs')
    check(ann.rules.get(GAME_JOBS) == 0 and 'nojobs true false' in log(43194), "a plugin hides the game's jobs", ann.rules)
    out = ann.console('rule speed-limit 100')
    check(ann.rules.get(LIMIT) == 0 and 'plugin rules decides it now' in out, 'the plugin wins over the console', out)
    ann.chat('/over')
    check(ann.rules.get(LIMIT) == 100 and 'over true 100' in log(43194), "nil takes the plugin's back", ann.rules)
    ann.console('plugin unload rules')
    check(ann.rules == {FATIGUE: 0, FINES: 1, LIMIT: 100, DENSITY: 5}, 'unloading takes back the rest', ann.rules)
    check(all(s.poll() is None for s in servers), 'servers still running')
finally:
    for s in servers:
        s.kill()
        s.wait()
if fails:
    print('logs:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
