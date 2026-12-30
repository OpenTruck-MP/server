#!/usr/bin/env python3
"""AI cars that move to another player (src/traffic_handover.cpp) when packets get lost. Stdlib only, starts its own server on 43165
(about 20 s).

  python tools/handover_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from secure_test import OldPlayer, STATE, Server, check, fails, started  # noqa: E402

CREATE, TSTATE, REMOVE, OWNER, CAPS, HANDOVER = 0x19, 0x1A, 0x1B, 0x18, 0x1C, 0x1E
OFFER, DONE, NO = 0, 1, 2
H = struct.Struct('<BHII')


class Trucker(OldPlayer):
    x, cars, caps = 0.0, (), 0x1C

    def beat(self):
        ms = int(time.monotonic() * 1000) & 0xFFFFFFFF
        self.send(STATE, struct.pack('<IB3d4f3ffffI', ms, 4, self.x, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 900, 0))
        self.send(CAPS, bytes([3]))
        if self.cars:
            self.send(TSTATE, struct.pack('<IB', ms, len(self.cars)) + b''.join(struct.pack('<I3i4hHI', c, 0, 0, 0, 32767, 0, 0, 0, 0, 0) for c in self.cars))


def go(players, secs):
    for p in players:
        p.got.clear()
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.beat()
            p.pump(0.03)


def heard(p):
    return [(pid, *H.unpack_from(b)) for t, pid, b in p.got if t == HANDOVER]


srv = Server(43165, '--max-per-ip', '0', '--traffic', 'shared')
try:
    a, b, c = players = [Trucker(43165, n, Key()) for n in ('anna', 'ben', 'carl')]
    check(all(p.join() for p in players), 'three players')
    a.x, b.x, c.x, a.cars = 900.0, 50.0, 5000.0, (7,)
    go(players, 5.5)
    offers = heard(b)
    check(1 <= len(offers) and all(o == (0, OFFER, a.id, 7, 0) for o in offers), 'the car is offered to who is next to it (%d times)' % len(offers))
    go(players, 2.5)
    check(heard(b) == [(0, OFFER, a.id, 7, 0)], 'no answer: again after 2 s')
    b.send(HANDOVER, H.pack(DONE, a.id, 7, 55))
    b.pump(0.15)  # an offer that was on its way
    a.cars, was = (), a.cars
    go(players, 3)
    done = (b.id, DONE, a.id, 7, 55)
    check(heard(a) == [done] * 2 and heard(c) == [done] * 2, 'the others hear it twice, in case one gets lost')
    check(not heard(b), 'and it is not offered again')
    a.cars = was  # both got lost: it goes on with the car
    a.send(CREATE, struct.pack('<IBB', 7, 0, 0))
    go(players, 3.2)
    check(2 <= len(heard(a)) <= 4 and set(heard(a)) == {done}, 'an owner who still has it hears it again, once a second')
    check(not heard(b) and not any(t == CREATE for t, _, _ in c.got), 'its car is neither offered nor made again')
    b.send(4)  # leaves
    a.cars = (8,)
    go([a, c], 1)
    d = Trucker(43165, 'dora', Key())
    d.join()
    d.x = 10.0
    go([a, c, d], 5)
    check((0, OFFER, a.id, 8, 0) in heard(d), 'the next car is offered as always')
    d.send(HANDOVER, H.pack(NO, a.id, 8, 0))
    go([a, c, d], 2.5)
    check(not heard(d) and not heard(a), 'no means no')
finally:
    for srv in started:
        srv.stop()
        shutil.rmtree(srv.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
