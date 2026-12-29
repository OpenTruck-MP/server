#!/usr/bin/env python3
"""Offline test of the server's admin HTTP API and kick/ban (docs/04 "Admin"). Stdlib only.

Start a test server first (not the live one), e.g.:
  build\\server\\Release\\opentruck_server.exe --port 42871 --http 127.0.0.1:42881 --admin-token test --auth optional --layouts <temp dir>
then:
  python tools/admin_test.py [--port 42871] [--http 127.0.0.1:42881] [--token test]

It joins fake players over UDP, checks the player list (position, speed), kicks one (notice + 60 s rejoin refusal), bans
one by id and one by name (refused on rejoin), unbans, and checks the token is required. Leaves no bans behind.
"""
import argparse
import json
import random
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

MAGIC, VERSION = 0x544F, 1
JOIN, WELCOME, REFUSE, KEEPALIVE, PLAYER_REMOVE, STATE = 0x01, 0x02, 0x03, 0x05, 0x07, 0x10
HDR = struct.Struct('<HBBIHH')
STATE_B = struct.Struct('<IB3d4f3f3fI')
failures = 0


def check(cond, what):
    global failures
    print(('PASS ' if cond else 'FAIL ') + what)
    if not cond:
        failures += 1


class Player:
    def __init__(self, host, port, name, nonce=None):
        self.srv = (host, port)
        self.name = name
        self.nonce = nonce or random.getrandbits(32) | 1
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.2)
        self.seq = 0
        self.id = 0

    def send(self, typ, body=b''):
        self.seq += 1
        self.sock.sendto(HDR.pack(MAGIC, VERSION, typ, self.seq, self.id, 0) + body, self.srv)

    def recv_until(self, want, secs=2.0, about=None):
        """First packet of a type in `want` (about player `about`, if given) -> (type, header.player, body), or None."""
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                d, _ = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            if len(d) < HDR.size:
                continue
            _, _, typ, _, pid, _ = HDR.unpack_from(d)
            if typ in want and (about is None or pid == about):
                return typ, pid, d[HDR.size:]
        return None

    def join(self):
        n = self.name.encode()
        self.send(JOIN, struct.pack('<IHB', self.nonce, VERSION, len(n)) + n)
        r = self.recv_until((WELCOME, REFUSE))
        if r and r[0] == WELCOME:
            self.id = r[1]
        return r

    def state(self, pos, speed):
        self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 4, *pos, 1, 0, 0, 0, 0, 0, -speed, 0, speed, 0, 0))


def text(body):
    return body[2:2 + body[1]].decode() if len(body) >= 2 and len(body) >= 2 + body[1] else ''


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--host', default='127.0.0.1')
    ap.add_argument('--port', type=int, default=42871)
    ap.add_argument('--http', default='127.0.0.1:42881')
    ap.add_argument('--token', default='test')
    a = ap.parse_args()
    base = 'http://' + a.http

    def api(path, params=None, token=a.token):
        data = urllib.parse.urlencode(params).encode() if params is not None else None
        req = urllib.request.Request(base + path, data=data)
        if token:
            req.add_header('Authorization', 'Bearer ' + token)
        try:
            with urllib.request.urlopen(req, timeout=3) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    st, body = api('/', token=None)
    check(st == 200 and b'opentruck admin' in body, 'GET / serves the admin page')
    st, _ = api('/api/players', token=None)
    check(st == 401, 'API without a token -> 401')
    st, _ = api('/api/players', token='wrong')
    check(st == 401, 'API with a wrong token -> 401')
    st, _ = api('/api/kick')
    check(st == 405, 'GET on /api/kick -> 405')

    tag = '%03d' % random.randint(0, 999)
    alice = Player(a.host, a.port, 'alice' + tag)
    bob = Player(a.host, a.port, 'bob' + tag)
    check(alice.join()[0] == WELCOME and bob.join()[0] == WELCOME, 'two players join')
    alice.state((1000.5, 50.0, -2000.25), 25.0)
    time.sleep(0.3)
    st, body = api('/api/players')
    pl = {p['name']: p for p in json.loads(body)} if st == 200 else {}
    p = pl.get(alice.name)
    check(p is not None and p['state'] and abs(p['x'] - 1000.5) < 0.01 and abs(p['z'] + 2000.25) < 0.01
          and abs(p['speed_ms'] - 25) < 0.01 and p['ip'] == '127.0.0.1', 'player list has position, speed and IP')
    check(bob.name in pl and not pl[bob.name]['state'], 'a player without STATE is listed with state=false')

    # kick alice: notice with reason, then her JOINs (same nonce) are refused for 60 s
    st, _ = api('/api/kick', {'id': alice.id, 'reason': 'test kick ü'})
    check(st == 200, 'POST /api/kick -> 200')
    r = alice.recv_until((PLAYER_REMOVE,), about=alice.id)
    check(r and r[1] == alice.id and r[2][0] == 4 and text(r[2]) == 'test kick ü', 'kicked player gets RM_KICKED + reason')
    alice.state((0, 0, 0), 0)  # a stray packet after the kick: the notice is repeated
    r = alice.recv_until((PLAYER_REMOVE,), about=alice.id)
    check(r and r[2][0] == 4, 'stray packet from the kicked session repeats the notice')
    alice.id = 0
    r = alice.join()
    check(r and r[0] == REFUSE and r[2][0] == 5 and text(r[2]) == 'test kick ü', 'rejoin within 60 s -> REFUSE RF_KICKED + reason')
    st, body = api('/api/players')
    check(alice.name not in [x['name'] for x in json.loads(body)], 'kicked player is gone from the list')
    st, _ = api('/api/kick', {'id': 65000})
    check(st == 404, 'kick of an unknown id -> 404')

    # ban bob by id: he has no key, so his IP for 7 days; a fresh session is refused
    st, body = api('/api/ban', {'id': bob.id, 'reason': 'test ban'})
    ban_id = json.loads(body)['ban']['id'] if st == 200 else 0
    check(st == 200 and ban_id, 'POST /api/ban id -> 200')
    r = bob.recv_until((PLAYER_REMOVE,), about=bob.id)
    check(r and r[2][0] == 5 and text(r[2]) == 'test ban (ends in 7 d)', 'banned player gets RM_BANNED + reason')
    r = Player(a.host, a.port, bob.name).join()
    check(r and r[0] == REFUSE and r[2][0] == 4 and text(r[2]) == 'test ban (ends in 7 d)', 'banned player rejoining -> REFUSE RF_BANNED + reason')
    st, body = api('/api/bans')
    check(st == 200 and any(b['id'] == ban_id and b['ip'] == '127.0.0.1' for b in json.loads(body)), 'ban listed with IP')
    st, _ = api('/api/unban', {'ban': ban_id})
    check(st == 200, 'POST /api/unban -> 200')
    r = Player(a.host, a.port, bob.name).join()
    check(r and r[0] == WELCOME, 'after unban the player can join again')

    # ban by name (case-insensitive); an IP ban of a bad address is rejected
    st, body = api('/api/ban', {'name': 'Evil' + tag, 'reason': ''})
    name_ban = json.loads(body)['ban']['id'] if st == 200 else 0
    check(st == 200, 'ban by name -> 200')
    r = Player(a.host, a.port, 'evil' + tag).join()
    check(r and r[0] == REFUSE and r[2][0] == 4, 'name ban matches case-insensitively')
    st, _ = api('/api/ban', {'ip': '999.1.1.1'})
    check(st == 400, 'ban of a bad IP -> 400')
    api('/api/unban', {'ban': name_ban})
    st, _ = api('/api/ban', {'name': 'x' + tag, 'duration': 'soon'})
    check(st == 400, 'ban with a bad duration -> 400')
    st, body = api('/api/ban', {'name': 'x' + tag, 'duration': '12h'})
    ban = json.loads(body)['ban'] if st == 200 else {}
    check(st == 200 and ban['until'] - ban['when'] == 12 * 3600, 'ban for 12h')
    api('/api/unban', {'ban': ban.get('id', 0)})

    print('%d failure(s)' % failures)
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
