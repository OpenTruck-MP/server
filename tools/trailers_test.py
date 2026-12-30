#!/usr/bin/env python3
"""Doubles and triples (shared/PROTOCOL.md, STATE flag 32 and ACCESSORIES kinds 2 and 3) through a real server. Stdlib only, starts its
own server on 43167 (about 5 s).

  python tools/trailers_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from secure_test import ACCESSORIES, STATE, WELCOME, Player, Server, check, fails, started  # noqa: E402

TRAILER, VALID, EXTRAS, DRIVE, MORE = 2, 4, 8, 16, 32
POSE = struct.Struct('<3d4f')


def state(ms, flags, more=b''):
    body = struct.pack('<IB3d4f3f3fI', ms, flags, 100.0, 0, 0, 1, 0, 0, 0, 20, 0, 0, 0, 20, 900, 7)
    body += POSE.pack(90, 0, 0, 1, 0, 0, 0) if flags & TRAILER else b''
    return body + (bytes(5) if flags & EXTRAS else b'') + (bytes(16) if flags & DRIVE else b'') + more


def parts(kind, name):
    path = ('/def/vehicle/trailer_owned/scs.box/%s.sii' % name).encode()
    return struct.pack('<IBBBB', 77 + kind, kind, 0, 1, 1) + bytes([len(path)]) + path


Server(43167, '--max-per-ip', '0')
try:
    a, b = Player(43167, 'anna', Key()), Player(43167, 'ben', Key())
    check(a.join() and b.join(), 'two players')
    check(next(x for t, _, x in a.got if t == WELCOME)[5] & 16, 'WELCOME says it takes more trailers')
    one, two = POSE.pack(80, 0, 0, 1, 0, 0, 0), POSE.pack(70, 0, 0, 1, 0, 0, 0)
    everything = VALID | TRAILER | EXTRAS | DRIVE | MORE
    good = [state(1, everything, b'\1' + one), state(2, everything, b'\2' + one + two), state(3, VALID | TRAILER | MORE, b'\2' + one + two), state(4, VALID | TRAILER)]
    bad = [state(10, everything), state(11, everything, b'\0'), state(12, everything, b'\3' + one * 3), state(13, everything, b'\2' + one),
           state(14, everything, b'\1' + one[:-1]), state(15, VALID | MORE, b'\1' + one), state(16, everything, b'\1' + POSE.pack(float('nan'), 0, 0, 1, 0, 0, 0)),
           state(17, everything, b'\1' + POSE.pack(1, 0, 0, float('inf'), 0, 0, 0))]
    for body in good + bad:
        a.send(STATE, body)
    b.pump(0.5)
    check([x for t, p, x in b.got if t == STATE and p == a.id] == good, 'the good ones arrive unchanged, the broken ones not at all')
    for kind in (1, 2, 3):
        a.send(ACCESSORIES, parts(kind, 'part%d' % kind))
    b.pump(0.5)
    kinds = lambda p: sorted(x[4] for t, who, x in p.got if t == ACCESSORIES and who == a.id)
    check(kinds(b) == [1, 2, 3], 'the lists of all three trailers arrive')
    c = Player(43167, 'carl', Key())
    c.join()
    c.pump(0.5)
    check(kinds(c) == [1, 2, 3], 'and who joins later gets them too')
    a.send(ACCESSORIES, parts(4, 'part4'))
    b.pump(0.3)
    check(kinds(b) == [1, 2, 3] and 'strike 1' in started[0].text(), 'a fourth trailer is refused')
finally:
    for s in started:
        s.stop()
        shutil.rmtree(s.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
