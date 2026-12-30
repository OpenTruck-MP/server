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
JOIN, WELCOME, LEAVE, STATE, CHAT_SEND = 0x01, 0x02, 0x04, 0x10, 0x60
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
        self.name, self.id, self.seq, self.x, self.cid = name, 0, 0, 9000.0, 0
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
            p.send(STATE, struct.pack('<IB3d4f3ffffI', 0, 4, p.x, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))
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
    expect(['again false you already have a zone with this id', 'zero radius false', 'unknown field false', 'count 2'],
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
    with open(cmd + '.new', 'w') as f:
        f.write('plugin reload zones\n')
    os.replace(cmd + '.new', cmd)
    got = run(1.2)
    check('count 2' in got and not any('enter' in x or 'exit' in x for x in got), 'a reload starts over with its own zones')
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
