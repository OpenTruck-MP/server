#!/usr/bin/env python3
"""Offline test of what the server does with strangers (docs/04): the player key is required, sessions per IP, rate limits,
prop roles, broken STATE numbers. Stdlib only. Starts its own servers on 43101.. at the same time (about 15 s).

  python -I tools/guard_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
JOIN, WELCOME, REFUSE, LEAVE, KEEPALIVE, PLAYER_ADD, PLAYER_REMOVE, INFO_REQ, INFO = 1, 2, 3, 4, 5, 6, 7, 8, 9
STATE, ACCESSORIES, PROP_SET, PROP_REMOVE, PROP_LIST, PROP_LAYOUT, CHAT_SEND = 0x10, 0x11, 0x14, 0x15, 0x16, 0x17, 0x60
HDR = struct.Struct('<HBBIHH')
fails, lock = [], threading.Lock()


def check(ok, what):
    with lock:
        print('PASS' if ok else 'FAIL', what, flush=True)
        if not ok:
            fails.append(what)


class Peer:
    def __init__(self, port, name, key=None, nonce=None):
        self.srv, self.name, self.key = ('127.0.0.1', port), name.encode(), key
        self.nonce = nonce or int.from_bytes(os.urandom(4), 'little') | 1
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        self.s.settimeout(0.02)
        self.id, self.seq, self.got = 0, 0, []

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, self.srv)

    def pump(self, secs, until=None):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            _, _, typ, _, pid, _ = HDR.unpack_from(d)
            b = d[HDR.size:]
            self.got.append((typ, pid, b))
            if typ == WELCOME:
                self.id = pid
            if typ == AUTH_CHALLENGE and self.key:
                self.send(AUTH_PROOF, self.key.proof(b))
            if until and typ == until:
                return True
        return False

    def join(self, secs=1.5):
        """In = the server sent the prop list, which only joined players get."""
        self.send(JOIN, struct.pack('<IHB', self.nonce, 1, len(self.name)) + self.name)
        return self.pump(secs, PROP_LIST)

    def has(self, typ, pid=None):
        return any(t == typ and (pid is None or p == pid) for t, p, _ in self.got)

    def count(self, typ, pid=None):
        return sum(t == typ and (pid is None or p == pid) for t, p, _ in self.got)

    def refusal(self):
        return next((b for t, _, b in self.got if t == REFUSE), None)


def state(x=1.0, qw=1.0, vel=0.0):
    return struct.pack('<IB3d4f3ffffI', 0, 4, x, 0, 0, qw, 0, 0, 0, vel, 0, 0, 0, 0, 0, 0)


def prop(pid=0, path=b'/model/a.pmd'):
    return struct.pack('<I3d4fQQBB', pid, 1, 2, 3, 1, 0, 0, 0, 0, 0, 0, len(path)) + path


def server(port, *args, roles=''):
    tmp = tempfile.mkdtemp(prefix='ot_guard_')
    if roles:
        with open(os.path.join(tmp, '_roles.txt'), 'w') as f:
            f.write(roles)
    cmd = os.path.join(tmp, 'cmd.txt')
    out = open(os.path.join(tmp, 'server.log'), 'w')
    p = subprocess.Popen([EXE, '--port', str(port), '--http', 'off', '--plugins', 'off', '--layouts', tmp, '--cmd', cmd, *args],
                         stdout=out, stderr=out)
    time.sleep(0.7)
    return p, cmd


def command(path, line):
    with open(path + '.new', 'w') as f:
        f.write(line + '\n')
    os.replace(path + '.new', path)
    time.sleep(0.9)


def test_auth():
    srv, cmd = server(43101)
    try:
        key = Key()
        a = Peer(43101, 'alice', key)
        check(a.join(), 'a player with a key gets in')
        ghost = Peer(43101, 'nokey')
        check(not ghost.join(1), 'no key: no roster')
        ghost.send(STATE, state())
        ghost.send(CHAT_SEND, struct.pack('<IB', 1, 2) + b'hi')
        a.pump(0.5)
        check(not a.has(PLAYER_ADD) and not a.has(STATE), 'no key: nobody sees them')
        liar = Peer(43101, 'liar')
        liar.send(JOIN, struct.pack('<IHB', liar.nonce, 1, 4) + b'liar')
        liar.pump(0.3)
        liar.send(AUTH_PROOF, key.public + bytes(64))
        check(not liar.pump(0.5, PROP_LIST), 'a wrong signature does not get in')
        b = Peer(43101, 'bob', Key())
        b.send(JOIN, struct.pack('<IHB', b.nonce, 1, 3) + b'bob')
        b.pump(0.5, WELCOME)
        path = b'/def/vehicle/truck/fake.truck/chassis.sii'
        b.send(ACCESSORIES, struct.pack('<IBBBB', 5, 0, 0, 1, 1) + bytes([len(path)]) + path)  # before the proof went out
        check(b.pump(1.5, PROP_LIST), 'the second player gets in')
        a.pump(0.5)
        check(a.has(PLAYER_ADD, b.id) and a.has(ACCESSORIES, b.id), 'early accessories arrive once the key is proven')
        for bad in (state(x=float('nan')), state(qw=float('inf')), state(vel=float('nan'))):
            b.send(STATE, bad)
        a.pump(0.4)
        check(not a.has(STATE, b.id), 'broken STATE numbers are not relayed')
        b.send(STATE, state())
        a.pump(0.4)
        check(a.has(STATE, b.id), 'a good STATE is relayed')
        command(cmd, f'kick {b.id} test')
        again = Peer(43101, 'bobby', b.key)
        again.join(1)
        check(again.refusal() is not None and again.refusal()[0] == 5, 'a kick holds for the key in a new session')
        command(cmd, f'ban key {key.id} bye')
        again = Peer(43101, 'alice2', key)
        again.join(1)
        check(again.refusal() is not None and again.refusal()[0] == 4, 'a banned key is refused')
        end = time.monotonic() + 11
        while time.monotonic() < end and not ghost.refusal():
            ghost.send(KEEPALIVE)
            ghost.pump(0.5, REFUSE)
        check(ghost.refusal() is not None and b'player key' in ghost.refusal(), 'no key: told why after 10 s')
    finally:
        srv.kill()


def test_limits():
    srv, _ = server(43102, '--max-per-ip', '3')
    try:
        peers = [Peer(43102, f'p{i}', Key()) for i in range(4)]
        joined = [p.join(1) for p in peers]
        check(joined == [True, True, True, False] and peers[3].refusal() is not None, 'the 4th session from one address is refused')
        a, b = peers[:2]
        b.send(KEEPALIVE)  # or it times out while it listens
        b.got.clear()
        for i in range(1200):
            a.send(STATE, state())
            if i % 50 == 0:
                b.pump(0.001)
        b.pump(0.6)
        n = b.count(STATE, a.id)
        check(100 < n < 500, f'a STATE flood is cut ({n} of 1200 relayed)')
        time.sleep(2.2)
        for who in (a, b):
            who.send(KEEPALIVE)
        b.got.clear()
        for _ in range(60):
            a.send(STATE, state())
            b.pump(0.016)
        b.pump(0.3)
        n = b.count(STATE, a.id)
        check(n == 60, f'a client at 60 Hz loses nothing ({n} of 60)')
        c = Peer(43102, 'info')
        for i in range(300):
            c.send(INFO_REQ, struct.pack('<I', i) + bytes(16))
        c.pump(0.6)
        n = c.count(INFO)
        check(0 < n < 80, f'an INFO_REQ flood is cut ({n} of 300 answered)')
    finally:
        srv.kill()


def test_props():
    staff, player = Key(), Key()
    srv, _ = server(43103, roles=f'role Admin #ff0000\nplayer {staff.id} Admin - boss\n')
    try:
        a, p = Peer(43103, 'boss', staff), Peer(43103, 'visitor', player)
        check(a.join() and p.join(), 'staff and a visitor join')
        a.send(PROP_SET, prop())
        p.pump(0.5)
        check(p.has(PROP_SET), 'staff places a prop')
        pid = next(struct.unpack_from('<I', b)[0] for t, _, b in p.got if t == PROP_SET)
        a.pump(0.2)
        for who in (a, p):
            who.got.clear()
        p.send(PROP_SET, prop(path=b'/model/evil.pmd'))
        p.send(PROP_SET, prop(pid, b'/model/moved.pmd'))
        p.send(PROP_REMOVE, struct.pack('<I', pid))
        p.send(PROP_REMOVE, struct.pack('<I', 0))
        p.send(PROP_LAYOUT, bytes([1, 4]) + b'evil')
        a.pump(0.6)
        p.pump(0.3)
        check(not a.has(PROP_REMOVE) and not any(t == PROP_SET and b'/model/a.pmd' not in b for t, _, b in a.got),
              'a visitor cannot place, move or remove props')
        check(p.has(PROP_SET), "the visitor's game gets the prop back")
        a.send(PROP_REMOVE, struct.pack('<I', pid))
        p.pump(0.4)
        check(p.has(PROP_REMOVE), 'staff removes the prop')
    finally:
        srv.kill()


threads = [threading.Thread(target=t) for t in (test_auth, test_limits, test_props)]
crashed = []
threading.excepthook = lambda e: (crashed.append(e), sys.__excepthook__(e.exc_type, e.exc_value, e.exc_traceback))
for t in threads:
    t.start()
for t in threads:
    t.join()
print(f'{len(fails)} failed' + (f', {len(crashed)} crashed' if crashed else ''))
sys.exit(len(fails) + len(crashed))
