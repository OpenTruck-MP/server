#!/usr/bin/env python3
"""Offline test of new props with a request id (PROP_SET + PROP_ACK, shared/PROTOCOL.md): repeats, refusals, cut packets, and clients
that send none. Stdlib only, starts its own server (about 5 s).

  python -I tools/prop_request_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43210
JOIN, WELCOME, KEEPALIVE, PROP_SET, PROP_REMOVE, PROP_LIST, PROP_ACK = 1, 2, 5, 0x14, 0x15, 0x16, 0x20
HDR = struct.Struct('<HBBIHH')
fails = 0


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


class Peer:
    def __init__(self, name, key):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind(('127.0.0.1', 0))
        self.s.settimeout(0.02)
        self.key, self.id, self.seq, self.features, self.inside, self.props, self.known, self.acks = key, 0, 0, None, False, set(), set(), []
        self.send(JOIN, struct.pack('<IHB', int.from_bytes(os.urandom(4), 'little') | 1, 1, len(name)) + name.encode())
        self.pump(1.5, lambda: self.inside)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def pump(self, secs=0.4, until=lambda: False):
        end = time.monotonic() + secs
        while time.monotonic() < end and not until():
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            typ, pid, b = HDR.unpack_from(d)[2], HDR.unpack_from(d)[4], d[HDR.size:]
            if typ == WELCOME:
                self.id, self.features = pid, struct.unpack_from('<I', b, 5)[0]
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(b))
            elif typ == PROP_LIST:
                self.inside = True
            elif typ == PROP_SET:
                self.props.add(struct.unpack_from('<I', b)[0])
            elif typ == PROP_ACK:
                self.acks.append(struct.unpack('<II', b))

    def ask(self, request, path=b'/model/a.pmd', attach=b'', x=1.0, pid=0, times=1):
        """What the server made of it: (new prop ids, answers). The server also sends every prop again each 5 s."""
        self.pump(0.05)
        self.known |= self.props
        self.props.clear()
        self.acks.clear()
        body = struct.pack('<I3d4fQQBB', pid, x, 2, 3, 1, 0, 0, 0, 0, 0, 1 if attach else 0, len(path)) + path + attach
        for _ in range(times):
            self.send(PROP_SET, body + (b'' if request is None else struct.pack('<I', request)))
        self.pump()
        return sorted(self.props - self.known), self.acks[:]


folder = tempfile.mkdtemp(prefix='ot_request_')
boss, guest = Key(), Key()
with open(os.path.join(folder, '_roles.txt'), 'w') as f:
    f.write(f'role Admin #ff0000\nplayer {boss.id} Admin - boss\n')
server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', 'off', '--public-map', 'off', '--layouts', folder,
                           '--cmd', os.path.join(folder, 'cmd.txt')], stdout=subprocess.DEVNULL)
try:
    time.sleep(0.7)
    a, b = Peer('boss', boss), Peer('guest', guest)
    check(a.inside and a.features & 1, 'the server says it answers')
    ids, acks = a.ask(77, times=3)
    check(len(ids) == 1 and acks == [(77, ids[0])] * 3, 'three copies make one prop and three answers', (ids, acks))
    first = ids[0]
    b.pump(0.1)
    ids, acks = a.ask(77)
    check(not ids and first in a.props and acks == [(77, first)], 'a late repeat gets the same prop', (ids, acks))
    ids, acks = a.ask(78)
    check(len(ids) == 1 and ids != [first] and acks == [(78, ids[0])], 'another number makes another prop', (ids, acks))
    a.send(PROP_REMOVE, struct.pack('<I', first))
    a.pump(0.2)
    ids, acks = a.ask(77)
    check(not ids and acks == [(77, first)], "a repeat doesn't bring back a removed one", (ids, acks))
    attach = struct.pack('<HBB3f4f', a.id, 1, 0, 0, 1, 0, 1, 0, 0, 0)
    ids, acks = a.ask(79, attach=attach, times=2)
    check(len(ids) == 1 and acks == [(79, ids[0])] * 2, 'on a truck, the number comes after the attachment', (ids, acks))
    for what, kw in (('a path with a space', {'path': b'/model/a b.pmd'}), ('a broken position', {'x': float('nan')})):
        ids, acks = a.ask(80 + len(what), **kw)
        check(not ids and [x[1] for x in acks] == [0], f'{what}: refused, and told so', (ids, acks))
    ids, acks = b.ask(77)
    check(not ids and acks == [(77, 0)], 'numbers are per player, and who may not place props is told', (ids, acks))
    ids, acks = a.ask(None, times=2)
    check(len(ids) == 2 and not acks, 'without a number (older clients): as before', (ids, acks))
    ids, acks = a.ask(0)
    check(len(ids) == 1 and not acks, '0 is no number', (ids, acks))
    moved = ids[0]
    ids, acks = a.ask(90, pid=moved)
    check(not ids and moved in a.props and not acks, 'moving a prop needs none', (ids, acks))
    whole = struct.pack('<I3d4fQQBB', 0, 1, 2, 3, 1, 0, 0, 0, 0, 0, 0, 12) + b'/model/a.pmd' + struct.pack('<I', 91)
    a.pump(0.05)
    a.known |= a.props
    a.acks.clear()
    for n in range(74):  # shorter than the path
        a.send(PROP_SET, whole[:n])
        time.sleep(0.05)  # under the rate limit
    a.pump()
    check(server.poll() is None and not a.props - a.known and not a.acks, 'cut packets do nothing', (a.props, a.acks))
finally:
    server.kill()
    server.wait()
shutil.rmtree(folder, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
