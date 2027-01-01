#!/usr/bin/env python3
"""Offline test of zone labels (ZONE_LABEL, docs/04 "Host zones", src/zone_label.cpp): who gets which label, from the host's zones and a
plugin's. Stdlib only, starts its own server (about 25 s).

  python tools/zone_label_test.py [path to opentruck_server.exe]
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

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43320
JOIN, WELCOME, LEAVE, STATE, ZONE_LABEL = 1, 2, 4, 0x10, 0x7A
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_label_')
zones, cmd, log = (os.path.join(tmp, name) for name in ('_zones.txt', 'cmd.txt', 'server.log'))
PLUGIN = '''local ot = require("@opentruck")
ot.zones.create({ id = "town", shape = { circle = { x = 5000, z = 0, r = 500 } }, effects = { label = "Big town", speedLimit = 50 } })
ot.zones.create({ id = "mid", shape = { circle = { x = 5000, z = 0, r = 50 } }, effects = { label = "Middle", ghost = true } })
print("label is", ot.zones.get("town").effects.label, ot.zones.get("mid").effects.speedLimit)
print("long", pcall(ot.zones.update, "town", { effects = { label = string.rep("x", 49) } }))
print("number", pcall(ot.zones.update, "town", { effects = { label = 5 } }))
ot.onZoneEnter(function(p, z)
    if z.id == "mid" then ot.zones.update("mid", { effects = { label = "Changed" } }) end
end)
'''


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, name, x):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.x, self.id, self.seq, self.labels = x, 0, 0, []
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def step(self):
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == ZONE_LABEL:
                flags, limit, n = d[HDR.size:HDR.size + 3]
                text = d[HDR.size + 3:]
                self.labels.append((text.decode(), limit, flags) if len(text) == n else 'bad')
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, self.x, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))

    def go(self, x):
        self.x, self.labels = x, []
        run(0.6)
        return self.labels


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.04)


def console(line):
    before = len(read(log))
    with open(cmd + '.new', 'w', encoding='utf-8') as f:
        f.write(line + '\n')
    os.replace(cmd + '.new', cmd)
    run(0.9)
    return read(log)[before:]


players = []
os.makedirs(os.path.join(tmp, 'plugins', 'labels', 'server'))
with open(os.path.join(tmp, 'plugins', 'labels', 'plugin.toml'), 'w') as f:
    f.write('id = "labels"\nname = "Label test"\nversion = "1"\napi = 1\n')
with open(os.path.join(tmp, 'plugins', 'labels', 'server', 'init.luau'), 'w') as f:
    f.write(PLUGIN)
with open(zones, 'w', encoding='utf-8') as f:
    f.write('city 0 0 1000 speed 60 | | | Dallas City\ndepot 0 0 100 ghost | Slow down | Bye | The depot\nplain 2000 0 100 | Hi | Bye\n'
            'long 9000 0 100 | | | ' + 'x' * 49 + '\n')
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--auth', 'optional', '--public-map', 'off',
                            '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=subprocess.STDOUT)
try:
    time.sleep(0.7)
    text = read(log)
    check('zones: 3 from' in text and 'line 4 ignored' in text, 'labels are read from the file, one that is too long is named')
    check('label is Big town nil' in text.replace('\t', ' '), 'a plugin reads its label back')
    check('48 bytes' in text and 'must be a string' in text, 'a label that is too long or a number is an error')
    ann, bo = Player('ann', 3000), Player('bo', 3000)
    run(0.8)
    check(ann.id and bo.id and not ann.labels, 'outside: nothing is sent')
    got = ann.go(500)
    check(got == [('Dallas City', 60, 0)] * 2 and not bo.labels, 'driving in: that player gets the label with its limit, twice', got)
    got = ann.go(50)
    check(got == [('The depot', 0, 1)] * 2, 'a smaller zone inside counts, and it is a ghost zone', got)
    got = ann.go(500)
    check(got == [('Dallas City', 60, 0)] * 2, 'out of it: the big one again', got)
    ann.labels = []
    run(5.2)
    check(ann.labels and set(ann.labels) == {('Dallas City', 60, 0)} and len(ann.labels) <= 2, 'repeated about every 5 s', ann.labels)
    got = ann.go(2000)
    check(got == [('', 0, 0)] * 2, 'a zone without a label is none', got)
    got = ann.go(5300)
    check(got == [('Big town', 50, 0)] * 2, "a plugin's zone", got)
    got = ann.go(5010)
    check(got[-1:] == [('Changed', 0, 0)] and ('Dallas City', 60, 0) not in got, 'it changes the label of the zone they are in', got)
    got = console('zone label plain Café Nord')
    check('plain, label: Café Nord' in got, 'the console sets one', got)
    check(ann.go(2000) == [('Café Nord', 0, 0)] * 2 and '| Hi | Bye | Café Nord' in read(zones), 'it works and is saved', read(zones))
    ann.labels = []
    got = console('zone label plain')
    check('label: nothing' in got and ann.labels == [('', 0, 0)] * 2 and read(zones).count('| Hi | Bye\n') == 1, 'and takes it away again', (got, ann.labels))
    check('too long' in console('zone label plain ' + 'x' * 49), 'too long: refused')
    check('can\'t have |' in console('zone label plain a | b'), 'so is a |')
    console('zone label depot')
    console('zone leave depot')
    check('depot 0.0 0.0 100 ghost | Slow down\n' in read(zones), 'a line only keeps the parts it needs', read(zones))
    check('label: Dallas City' in console('zones'), 'zones lists it')
    check(not bo.labels, 'the other player never got anything', bo.labels)
finally:
    srv.kill()
    srv.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
