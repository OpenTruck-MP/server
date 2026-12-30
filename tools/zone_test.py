#!/usr/bin/env python3
"""Offline test of plugin zones (docs/18 "Zones"): who gets onZoneEnter / onZoneExit and when. Stdlib only. Starts its own server
with tools/plugin_tests/zones as the only plugin and reads what that logs (about 10 s).

  python -I tools/zone_test.py [server exe]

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
PORT = 43120
JOIN, WELCOME, LEAVE, STATE, CHAT_SEND, GHOST, RULES = 0x01, 0x02, 0x04, 0x10, 0x60, 0x70, 0x77
HDR = struct.Struct('<HBBIHH')
fails = 0


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


class Player:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.name, self.id, self.seq, self.x, self.z, self.cid = name, 0, 0, 9000.0, 0.0, 0
        self.ghosts = None  # None = never heard, False = the games decide, else a set of ids
        self.rules = None  # None = never heard, else {rule id: value}
        for _ in range(20):
            self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
            try:
                while not self.id:
                    d = self.s.recv(2048)
                    if HDR.unpack_from(d)[2] == WELCOME:
                        self.id = HDR.unpack_from(d)[4]
            except (socket.timeout, ConnectionResetError):
                continue
            return
        raise SystemExit(f'FAIL {name} could not join')

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def listen(self):
        self.s.setblocking(False)
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                return
            if d[3] == RULES:
                self.rules = dict(struct.unpack_from('<BH', d, HDR.size + 1 + 3 * i) for i in range(d[HDR.size]))
            if d[3] == GHOST:
                body = d[HDR.size:]
                self.ghosts = set(struct.unpack_from(f'<{body[1]}H', body, 2)) if body[0] else False

    def command(self, text):
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(text)) + text.encode())


tmp = tempfile.mkdtemp(prefix='ot_zones_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'zones'), os.path.join(tmp, 'plugins', 'zones'))
log_path, cmd = os.path.join(tmp, 'server.log'), os.path.join(tmp, 'cmd.txt')
with open(log_path, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'),
                            '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=out)
players, seen = [], 0


def run(secs):
    """Everyone keeps sending where they are; returns the plugin's new log lines."""
    global seen
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.listen()
            p.send(STATE, struct.pack('<IB3d4f3ffffI', 0, 4, p.x, 0, p.z, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))
        time.sleep(0.05)
    with open(log_path, encoding='utf-8', errors='replace') as f:
        lines = [x.split('[zones] ', 1)[1].strip() for x in f if '[zones] ' in x]
    new, seen = lines[seen:], len(lines)
    return new


def expect(want, what, secs=0.5):
    got = run(secs)
    check(got == want, what if got == want else f'{what}: got {got}, want {want}')


try:
    time.sleep(0.7)
    expect(['again false you already have a zone with this id', 'zero radius false', 'unknown field false', 'bad shapes []', 'count 2'],
           'bad zones are refused', 0.1)
    a, b = Player('ann'), Player('bo')
    players += [a, b]
    expect([], 'nothing while they are outside')
    a.x = 50
    expect(['enter town ann visits 1 in [ann]'], 'driving in: one enter')
    b.x = -99
    expect(['enter town bo visits 2 in [ann,bo]'], 'a second player, and data keeps its changes')
    a.x = 101.5
    expect([], 'just past the edge is still in')
    a.x = 103
    expect(['exit town ann online true in [bo]'], 'further out: one exit')
    a.x = 101
    expect([], 'back at the edge is still out')
    a.x = 480
    expect([], 'on to the gate')
    a.x = 520
    expect(['enter gate ann visits - in []', 'exit gate ann online true in []'], 'through a small zone between two checks')
    a.x = 5000
    run(0.3)
    a.x = -5000
    expect([], 'a teleport does not count as driving through')
    a.command('/move -5000')
    expect(['moved true', 'enter town ann visits 3 in [ann]', 'exit town bo online true in [ann]'], 'a moved zone')
    players.remove(a)
    a.send(LEAVE)
    expect(['exit town ann online false in []'], 'leaving the server is an exit')
    b.x = -5000
    expect(['enter town bo visits 4 in [bo]'], 'the next one in')
    b.command('/drop town')
    expect(['dropped true false nil'], 'a removed zone is gone, without an exit')

    ann = Player('ann')
    players.append(ann)
    expect([], 'back outside', 1.5)
    b.command('/yard')
    expect(['yard true', 'corners 6 2100 nil true'], 'a zone with corners', 1.6)
    ann.x, ann.z = 2075, 75
    expect([], 'the part that is cut out is outside')
    ann.x = 2045
    expect(['enter yard ann visits - in [ann]'], 'round the corner is inside')
    check(ann.ghosts == b.ghosts == {ann.id}, f'and makes them a ghost for everyone (got {b.ghosts})')
    b.command('/solid')
    expect(['solid true false'], 'the ghost effect taken off', 1.6)
    check(ann.ghosts is False, f'they are solid again (got {ann.ghosts})')
    b.command('/ghosts')
    expect(['ghosts true'], 'and put back on', 1.6)
    check(b.ghosts == {ann.id}, f'a ghost again without driving in (got {b.ghosts})')
    ann.command('/who')
    expect(['who ann true'], 'p.ghost knows', 1.6)
    ann.x = 2051.5
    expect([], 'just past the edge is still in')
    ann.x = 2060
    expect(['exit yard ann online true in []'], 'driving out')
    check(b.ghosts is False, f'and solid (got {b.ghosts})')
    ann.x, ann.z = 2075, 60
    run(0.3)
    ann.z = -10
    expect(['enter yard ann visits - in []', 'exit yard ann online true in []'], 'through a part of it between two checks')
    ann.x, ann.z = 2110, 60
    run(0.3)
    ann.x, ann.z = 2060, 110
    expect([], 'past the cut out part is not through it')
    ann.x, ann.z = 2075, 75
    run(0.3)
    b.command('/round')
    expect(['round false true', 'round true', 'enter yard ann visits - in [ann]'], 'corners to a circle, a bad change changes nothing', 1.6)
    check(b.ghosts == {ann.id}, f'it kept its ghost effect (got {b.ghosts})')
    check(ann.rules is None and b.rules is None, f'no limits so far: no RULES (got {ann.rules})')
    ann.x, ann.z = 7050, 0
    b.command('/slow')
    expect(['slow 30 nil', 'enter road ann visits - in [ann]', 'exit yard ann online true in []'], 'two zones with a speed limit, one in the other', 1.6)
    check(ann.rules == {6: 60} and not b.rules, f'only who is in it gets the limit (got {ann.rules}, {b.rules})')
    ann.x = 7005
    run(0.4)
    check(ann.rules == {6: 30}, f'in both the lowest counts (got {ann.rules})')
    ann.x = 7050
    run(0.4)
    check(ann.rules == {6: 60}, f'and back (got {ann.rules})')
    b.command('/fast')
    expect(['fast true'], 'the limit taken off', 1.6)
    check(ann.rules == {}, f'no limit again (got {ann.rules})')
    ann.x = 7005
    run(0.4)
    with open(cmd + '.new', 'w') as f:
        f.write('plugin unload zones\n')
    os.replace(cmd + '.new', cmd)
    run(1.2)
    check(b.ghosts is False and ann.rules == {}, f'unloading the plugin ends both (got {b.ghosts}, {ann.rules})')
    with open(cmd + '.new', 'w') as f:
        f.write('plugin load zones\n')
    os.replace(cmd + '.new', cmd)
    got = run(1.2)
    check('count 2' in got and not any('enter' in x or 'exit' in x for x in got), 'loading it again starts over with its own zones')
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
with open(log_path, encoding='utf-8', errors='replace') as f:
    check('error' not in f.read().lower(), 'no plugin errors')
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
