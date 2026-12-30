#!/usr/bin/env python3
"""Offline test of the host's own zones (docs/04 "Host zones", src/host_zones.cpp): the file, the `zone` command, /zone, the texts
and who is a ghost. Stdlib only, starts its own server (about 55 s).

  python tools/host_zone_test.py [path to opentruck_server.exe]
"""
import json
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43176, 43177
JOIN, WELCOME, LEAVE, KEEPALIVE, STATE, CHAT_SEND, CHAT_MSG, GHOST = 1, 2, 4, 5, 0x10, 0x60, 0x61, 0x70
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
PAUSED = 1
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_hostzone_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'hostzone'), os.path.join(tmp, 'plugins', 'hostzone'))
zones, cmd, log = (os.path.join(tmp, name) for name in ('_zones.txt', 'cmd.txt', 'server.log'))


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def read(path):
    with open(path, encoding='utf-8', errors='replace', newline='') as f:
        return f.read()


class Player:
    def __init__(self, name, x):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.x, self.z, self.flags, self.id, self.seq, self.cid = name, x, 0, 0, 0, 0, 0
        self.said, self.mids, self.ghosts = [], set(), None  # ghosts: None = never heard, False = their own rule, else a set of names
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
            typ, body = d[3], d[HDR.size:]
            if typ == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif typ == GHOST:
                ids = struct.unpack_from(f'<{body[1]}H', body, 2)
                self.ghosts = {p.name for p in players if p.id in ids} if body[0] else False
            elif typ == CHAT_MSG:
                mid, _, _, _, _, name, role, text = struct.unpack_from('<IBHIIBBB', body)
                if mid not in self.mids:
                    self.mids.add(mid)
                    self.said.append(body[18 + name + role:18 + name + role + text].decode())
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, self.flags, self.x, 5, self.z, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))

    def chat(self, text):
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(text)) + text.encode())
        run(1.6)  # one line per 1.5 s

    def new(self):
        out, self.said = self.said, []
        return out


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.04)


def console(line):
    """Runs it and returns what the log says after it."""
    before = len(read(log))
    with open(cmd + '.new', 'w') as f:
        f.write(line + '\n')
    os.replace(cmd + '.new', cmd)
    run(0.9)
    return read(log)[before:]


players = []
with open(zones, 'w', newline='') as f:
    f.write('# my zones\r\nDepot 0 0 100 ghost | Slow down, busy depot | Drive safe\r\nbad 1 2\r\ndepot 5 5 50\r\nsmall 0 0 3\r\n'
            'typo 0 0 50 gohst\r\nflat corners 0 0 50 0 100 0\r\ntwo corners 0 0 50 0 ghost\r\nport 1000 0 50 | Welcome to the port # not this\r\n')
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test', '--auth', 'optional',
                            '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=subprocess.STDOUT)
try:
    time.sleep(0.7)
    text = read(log)
    check('zones: 2 from' in text and all(f'zones: line {n} ignored' in text for n in (3, 4, 5, 6, 7, 8)), 'good lines are used, the six bad ones are named')
    ann, bo = Player('ann', 300), Player('bo', 500)
    run(0.8)
    check(ann.id and bo.id and not ann.new() and ann.ghosts is None, 'outside: no text, no ghost list')
    ann.x = 90
    run(0.5)
    check(ann.new() == ['Slow down, busy depot'] and not bo.new(), 'driving in: only that player gets the text')
    check(ann.ghosts == bo.ghosts == {'ann'}, 'and is a ghost for everyone', bo.ghosts)
    bo.flags = PAUSED
    run(0.5)
    check(ann.ghosts == {'ann', 'bo'}, 'a paused player outside stays a ghost too', ann.ghosts)
    bo.flags = 0
    run(0.5)
    check(ann.ghosts == {'ann'}, 'until they are back', ann.ghosts)
    ann.x = 101.5
    run(0.4)
    check(not ann.new() and ann.ghosts == {'ann'}, 'just past the edge is still in')
    ann.x = 105
    run(0.5)
    check(ann.new() == ['Drive safe'], 'driving out has its own text')
    check(ann.ghosts is False and bo.ghosts is False, 'nobody in it: the games use their own rule again', bo.ghosts)
    for ann.x in (90, 105, 90, 105):
        run(0.3)
    check(not ann.new(), 'driving in and out again right away says nothing')
    ann.x = 1000
    run(0.5)
    check(ann.new() == ['Welcome to the port'] and ann.ghosts is False, 'a zone without ghost, and a comment after the text')

    out = console('zone add Yard 80 %d' % bo.id)
    check('added yard: 80 m around 500, 0' in out, 'zone add around a player', out)
    check(read(zones).startswith('# my zones\r\nDepot 0 0 100') and read(zones).endswith('\r\nyard 500.0 0.0 80\r\n') and 'bad 1 2\r\n' in read(zones),
          'it is a new line in the file, the rest stays the same', read(zones))
    console('zone enter yard Hello | there')
    console('zone enter yard Hello  there')
    check('yard 500.0 0.0 80 | Hello  there\r\n' in read(zones), 'a text, without |', read(zones))
    check(not bo.new(), 'who is in it already is not greeted')
    console('zone ghost yard on')
    check(ann.ghosts == {'bo'}, 'zone ghost on counts right away', ann.ghosts)
    check('map' not in read(zones), 'a new zone is not on the public map')
    console('zone map yard on')
    check('yard 500.0 0.0 80 ghost map | Hello  there\r\n' in read(zones), 'until zone map puts it there', read(zones))
    for line, want in (('zone add yard 50 0 0', 'is a zone yard already'), ('zone add x 5 0 0', 'the radius has to be'), ('zone add a.b 50 0 0', 'the name can have'), ('zone add x 50 99', 'no player with this id'),
                       ('zone add x nan 0 0', 'usage'), ('zone remove nope', 'no zone nope'), ('zone', 'usage')):
        out = console(line)
        check(want in out, f'refused: {line}', out)
    ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/zones', headers={'Authorization': 'Bearer test'})
    api = {z['name']: z for z in json.load(urllib.request.urlopen(ask, timeout=3))}
    check(list(api) == ['depot', 'port', 'yard'] and api['yard']['ghost'] and api['yard']['map'] and not api['depot']['map'] and api['yard']['players'] == 1 and api['yard']['enter'] == 'Hello  there', 'the admin page has them', api)

    ann.new()
    ann.chat('/zone add mine 30')
    check('Unknown command' in ''.join(ann.new()), '/zone is unknown to players')
    console('role allow member server.zones')
    ann.x = 3000
    run(0.3)
    ann.new()
    ann.chat('/zone add mine 40')
    check(ann.new() == ['Added mine: 40 m around 3000, 0'], '/zone add where they are, with server.zones')
    ann.chat('/zone remove mine')
    check(ann.new() == ['Removed mine'] and 'mine' not in read(zones), '/zone remove')

    said = []
    for ann.x, ann.z in ((4000, 0), (4100, 0), (4100, 50)):
        run(1.6)  # chat drops the same line within 3 s
        ann.chat('/zone corner lot')
        said += ann.new()
    check(said == ['Lot has 1 corner, it needs 3', 'Lot has 2 corners, it needs 3', 'Added lot: 3 corners around 4050, 25'], '/zone corner at three places makes a zone', said)
    for more in ('4050 50', '4050 100', '4000 101', 'undo', '4000 100'):  # an L, without x > 4050, z > 50
        console('zone corner lot ' + more)
    check('lot corners 4000.0 0.0 4100.0 0.0 4100.0 50.0 4050.0 50.0 4050.0 100.0 4000.0 100.0\r\n' in read(zones), 'more corners, and undo takes the last one off', read(zones))
    console('zone ghost lot on')
    console('zone enter lot The lot')
    ann.x, ann.z = 4075, 75
    run(0.4)
    ann.new()
    check(ann.ghosts == {'bo'}, 'the part that is cut out is outside', ann.ghosts)
    ann.x = 4040
    run(0.4)
    check(ann.ghosts == {'ann', 'bo'} and ann.new() == ['The lot'], 'inside: ghost and text', ann.ghosts)
    api = {z['name']: z for z in json.load(urllib.request.urlopen(ask, timeout=3))}
    check(api['lot']['corners'] == [4000, 0, 4100, 0, 4100, 50, 4050, 50, 4050, 100, 4000, 100] and api['depot']['corners'] == [], 'the admin page gets the corners', api['lot'])
    for line, want in (('zone corner yard 1 2', 'yard is a circle'), ('zone corner lot 4000 100.5', 'where the last corner is'), ('zone corner lot', 'usage'), ('zone corner lot 99', 'no player with this id'),
                       ('zone corner nope undo', 'no zone nope'), ('zone corner a.b 1 2', 'the name can have'), ('zone corner lot 4080 -50', 'Its edges cross'), ('zone corner lot undo', 'changed lot: 6 corners')):
        out = console(line)
        check(want in out, f'corners: {line}', out)
    out = console('zone corner row 0 9000') + console('zone corner row 50 9000') + console('zone corner row 100 9000')
    check('in one line. Add another one' in out and 'row' not in read(zones), 'three in one line are kept, but not a zone yet', out)
    out = console('zone corner row 100 9050')
    check('added row: 4 corners' in out, 'the fourth makes it one', out)
    console('zone corner gone 1 1')
    for line, want in (('zone speed port 40', 'changed port: 50 m around 1000, 0, 40 km/h (25 mph)'), ('zone speed port 30 mph', '48 km/h (30 mph)'), ('zone speed port 10', 'has to be 20 to 200'),
                       ('zone speed port', 'has to be'), ('zone speed port player', 'has to be'), ('zone speed nope 50', 'no zone nope')):
        out = console(line)
        check(want in out, f'speed: {line}', out)
    check('port 1000.0 0.0 50 speed 48 | ' in read(zones), 'the limit is in the file', read(zones))
    check('port 1000.0 0.0 50 | ' in (console('zone speed port off'), read(zones))[1], 'and out of it again', read(zones))
    check('removed gone' in console('zone remove gone') and 'removed lot' in console('zone remove lot'), 'both kinds can be removed')
    ann.x, ann.z = 3000, 0
    run(0.3)

    ann.chat('/mine')
    check(ann.ghosts == {'bo'} and '[hostzone] mine false' in read(log), 'a plugin takes over ghosts: who is in the zone still is one', ann.ghosts)
    ann.chat('/ghost')
    check(ann.ghosts == {'ann', 'bo'}, 'plus who the plugin says', ann.ghosts)
    bo.x = 2000
    run(0.5)
    check(ann.ghosts == {'ann'}, 'out of the zone only the plugin decides', ann.ghosts)
    ann.chat('/back')
    check(ann.ghosts is False, 'and nobody after it gives that back', ann.ghosts)

    with open(zones, 'w') as f:
        f.write('far 2000 0 60 ghost | Far out\n')
    run(5)
    check('zones: the file changed, 1 zones' in read(log) and bo.new()[-1:] == ['Far out'] and ann.ghosts == {'bo'}, 'an edited file counts after a few seconds', ann.ghosts)
    bo.send(LEAVE)
    players.remove(bo)
    run(0.5)
    check(ann.ghosts is False, 'who leaves the server is no ghost any more', ann.ghosts)
    with open(zones, 'w', newline='') as f:
        f.write('far 2000 0 70\n')
    out = console('zone add near 50 1 2')
    check(read(zones) == 'far 2000 0 70\nnear 1.0 2.0 50\n', "a command keeps what the host saved a moment ago", read(zones))
    os.remove(zones)
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
    if fails:
        print(read(log)[-5000:])
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
