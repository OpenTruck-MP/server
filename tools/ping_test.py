#!/usr/bin/env python3
"""PING, PONG and PINGS against a real server. Stdlib only, starts its own on 43155 (about 8 s).

  python tools/ping_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from secure_test import OldPlayer, Player, Server, WELCOME, check, fails, started  # noqa: E402

PING, PONG, PINGS = 0x0A, 0x0B, 0x0C


def pings(p):
    body = next((b for t, _, b in reversed(p.got) if t == PINGS), b'\0')
    return dict(struct.unpack_from('<HH', body, 1 + 4 * i) for i in range(body[0]))


srv = Server(43155, '--max-per-ip', '0')
try:
    a, b, quiet = Player(43155, 'anna'), OldPlayer(43155, 'ben', Key()), Player(43155, 'quiet')
    check(a.join() and b.join() and quiet.join(), 'three players')
    check(next(struct.unpack_from('<I', x, 5)[0] for t, _, x in a.got if t == WELCOME) & 4, 'the server says it can')
    a.send(PING, struct.pack('<IH', 0xfffffffe, 0xffff))
    a.pump(0.5, PONG)
    check([x for t, _, x in a.got if t == PONG] == [struct.pack('<I', 0xfffffffe)], 'the clock comes back')
    a.pump(2.2)
    check(a.id not in pings(a), "a player without a ping yet isn't in the list")
    a.send(PING, struct.pack('<IH', 5, 42) + b'newer')
    b.send(PING, struct.pack('<IH', 6, 130))
    a.send(PING, b'\1\2\3')
    a.pump(2.3), b.pump(0.3), quiet.pump(0.3)
    check(pings(a) == {a.id: 42, b.id: 130} == pings(b), 'everyone who sends one hears about all of them')
    check(not quiet.has(PINGS), "who doesn't ask gets nothing (older clients)")
finally:
    srv.stop()
    shutil.rmtree(srv.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
