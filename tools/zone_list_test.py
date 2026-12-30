#!/usr/bin/env python3
"""Offline test of the zones the players' own maps get (ZONES, docs/04 "Host zones", src/zone_list.cpp): the values, pages, changes,
someone new and the repeats. Stdlib only, starts its own servers on 43262..43264 (about 15 s).

  python -I tools/zone_list_test.py [server exe]
"""
import math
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
JOIN, WELCOME, KEEPALIVE, ZONES = 1, 2, 5, 0x78
HDR, MAX_BODY = struct.Struct('<HBBIHH'), 1168
fails, servers, players, limits = 0, [], [], {}  # limits: the last one seen, by zone name
tmp = tempfile.mkdtemp(prefix='ot_zonelist_')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def path(port, name):
    return os.path.join(tmp, str(port), name)


def start(port, zones):
    os.makedirs(os.path.join(tmp, str(port)))
    with open(path(port, '_zones.txt'), 'w') as f:
        f.write(zones)
    out = open(path(port, 'log'), 'w')
    servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--auth', 'optional', '--http', 'off', '--plugins', 'off',
                                     '--layouts', os.path.join(tmp, str(port)), '--cmd', path(port, 'cmd.txt')], stdout=out, stderr=out))


def parse(body):
    """One page: version, page, pages and its zones {name: (ghost, x, z, r, corners)}. Raises when a byte is left or missing."""
    version, page, pages, count = struct.unpack_from('<IBBB', body)
    at, zones = 7, {}
    for _ in range(count):
        size = body[at]
        one = body[at + 1:at + 1 + size]
        assert len(one) == size
        flags, name_len, corners, limit, x, z, r = struct.unpack_from('<BBBBfff', one)
        assert size == 16 + name_len + 8 * corners
        points = struct.unpack_from(f'<{2 * corners}f', one, 16 + name_len)
        limits[one[16:16 + name_len].decode()] = limit
        zones[one[16:16 + name_len].decode()] = (flags, x, z, r, list(zip(points[::2], points[1::2])))
        at += 1 + size
    assert at == len(body)
    return version, page, pages, zones


class Player:
    def __init__(self, port):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.port, self.id, self.seq, self.alive = port, 0, 0, 0
        self.got, self.longest = [], 0  # every page as it came
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, 3) + b'ann')
        players.append(self)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', self.port))

    def step(self):
        if self.id and time.monotonic() - self.alive > 1:
            self.alive = time.monotonic()
            self.send(KEEPALIVE)
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                return
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == ZONES:
                self.longest = max(self.longest, len(d) - HDR.size)
                self.got.append(parse(d[HDR.size:]))

    def zones(self):
        """The newest list, None unless every page of it is here."""
        if not self.got:
            return None
        version, pages = self.got[-1][0], {p[1]: p[3] for p in self.got if p[0] == self.got[-1][0]}
        return {k: v for p in pages.values() for k, v in p.items()} if len(pages) == self.got[-1][2] else None


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.01)


def console(port, line):
    with open(path(port, 'new'), 'w') as f:
        f.write(line + '\n')
    os.replace(path(port, 'new'), path(port, 'cmd.txt'))
    run(0.9)


many = {f'zone{i:03}_{"x" * 16}'[:24]: i for i in range(200)}
ring = [(round(500 * math.cos(k * math.pi / 12), 1), round(500 * math.sin(k * math.pi / 12), 1)) for k in range(24)]
start(43262, 'depot -83250.5 13750 100 ghost speed 50 | hello\nyard corners 0 0 100 0 100 200 map\n')
start(43263, '')
start(43264, ''.join(f'{name} corners {" ".join(f"{x + 2000 * i} {z}" for x, z in ring)}\n' if i % 2 else f'{name} {i * 10} -{i} {10 + i}\n' for name, i in many.items()))
try:
    time.sleep(0.8)
    two, none, full = Player(43262), Player(43263), Player(43264)
    run(1.5)
    z = two.zones() or {}
    check(set(z) == {'depot', 'yard'} and z['depot'] == (1, -83250.5, 13750, 100, []), 'on joining: a circle with its place, size and ghost', z)
    flags, x, y, r, corners = z.get('yard', (9, 0, 0, 0, []))
    check(flags == 0 and corners == [(0, 0), (100, 0), (100, 200)] and all(math.dist((x, y), c) <= r + 0.1 for c in corners), 'a zone with corners, all inside its circle', z.get('yard'))
    check(none.id and not none.got, 'no zones: nothing is sent', none.got)
    z = full.zones() or {}
    check(set(z) == set(many) and all(len(v[4]) == (24 if many[k] % 2 else 0) for k, v in z.items()), '200 zones with long names come whole', len(z))
    check(full.got[-1][2] > 10 and full.longest <= MAX_BODY, f'in {full.got[-1][2]} pages that fit a packet ({full.longest} bytes)')

    late = Player(43264)
    run(1.2)
    check(late.zones() == full.zones(), 'someone who joins later gets them all too')

    check(limits['depot'] == 50 and limits['yard'] == 0, 'speed limits', limits.get('depot'))
    n, version = len(two.got), two.got[-1][0]
    console(43262, 'zone ghost yard on')
    check(two.zones()['yard'][0] == 1 and two.got[-1][0] != version and len(two.got) > n, 'a change is sent right away, as a new version')
    console(43262, 'zone speed yard 30mph')
    check(limits['yard'] == 48, 'a new speed limit too', limits['yard'])
    console(43262, 'zone remove yard')
    console(43262, 'zone remove depot')
    check(two.zones() == {} and two.got[-1][3] == {}, 'the last zone gone: an empty list', two.got[-1:])
    console(43263, 'zone add gate 50 1 2')
    check(none.zones() == {'gate': (0, 1, 2, 50, [])}, 'the first zone reaches who was already there', none.got)

    n = len(none.got), len(full.got)
    run(5.3)
    check(1 <= len(none.got) - n[0] <= 2, 'one page is said again every 5 s', len(none.got) - n[0])
    check(4 <= len(full.got) - n[1] <= 7 and len({p[1] for p in full.got[n[1]:]}) >= 4, 'several pages take turns, one per second', len(full.got) - n[1])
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
