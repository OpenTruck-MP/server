#!/usr/bin/env python3
"""AI cars that move to another player (src/traffic_handover.cpp): when packets get lost, and when their owner pauses. Stdlib only,
starts its own servers on 43165 to 43167 (about 25 s).

  python tools/handover_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import struct
import sys
import threading
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from secure_test import OldPlayer, STATE, Server, check, fails, started  # noqa: E402

CREATE, TSTATE, REMOVE, OWNER, CAPS, HANDOVER = 0x19, 0x1A, 0x1B, 0x18, 0x1C, 0x1E
OFFER, DONE, NO = 0, 1, 2
H = struct.Struct('<BHII')


class Trucker(OldPlayer):
    x, cars, caps, paused, gives = 0.0, (), 0x1C, 0, 7

    def beat(self):
        ms = int(time.monotonic() * 1000) & 0xFFFFFFFF
        self.send(STATE, struct.pack('<IB3d4f3ffffI', ms, 4 | self.paused, self.x, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 900, 0))
        self.send(CAPS, bytes([self.gives]))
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


def packets_lost():
    srv = Server(43165, '--max-per-ip', '0', '--traffic', 'shared')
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


def owner_pauses():  # --handover-pause: anna pauses right next to her cars
    srv = Server(43166, '--max-per-ip', '0', '--traffic', 'shared')
    a, b, c = players = [Trucker(43166, n, Key()) for n in ('anna', 'ben', 'carl')]
    check(all(p.join() for p in players), 'three players, --handover-pause is on by default')
    a.x, b.x, c.x, a.cars = 0.0, 200.0, 250.0, (1, 2, 3, 4)
    go(players, 3)
    check(not any(heard(p) for p in players), 'nothing moves while she drives')
    b.paused = 1
    go(players, 0.3)
    a.paused = 1
    go(players, 0.5)
    check(len(heard(c)) == 4, 'all four are on offer within half a second')
    check(not heard(b), 'a paused player gets no cars')
    check(sorted(o[3] for o in heard(c)) == [1, 2, 3, 4] and not heard(a), 'the one who plays gets all four')
    for n in (1, 2, 3):
        c.send(HANDOVER, H.pack(DONE, a.id, n, 100 + n))
    c.send(HANDOVER, H.pack(NO, a.id, 4, 0))
    c.pump(0.1)
    a.cars = (4,)
    go(players, 0.5)
    check({(c.id, DONE, a.id, n, 100 + n) for n in (1, 2, 3)} <= set(heard(a)), 'she hears who has them')
    c.cars = (101, 102, 103)
    end = time.monotonic() + 8
    asked = 0
    while time.monotonic() < end and not any(h[1] == NO for h in heard(a)):
        go(players, 0.3)
        for h in heard(c):
            asked += 1
            c.send(HANDOVER, H.pack(NO, a.id, h[3], 0))
    check((0, NO, a.id, 4, 0) in heard(a) and 7 <= asked <= 12, 'nobody can take the fourth: she is told to stop sending it (after %d more offers)' % asked)
    a.cars = ()
    a.send(REMOVE, struct.pack('<BHI', 0, 1, 4))
    go(players, 1)
    c.paused = 1
    go(players, 2)
    check(not heard(a) and not heard(b), 'all three paused: the cars stay')
    a.paused = 0
    go(players, 1.5)
    check(sorted(o[3] for o in heard(a)) == [101, 102, 103], 'anna is back: now they go to her')
    b.paused = c.paused = 0
    c.cars = ()
    go(players, 1)
    a.cars = tuple(range(20, 30))
    b.x = c.x = 100.0
    go(players, 3)
    a.paused = 1
    go(players, 1.5)  # (unanswered offers come again after 2 s)
    check(len(heard(b)) == len(heard(c)) == 5, 'two next to her: half each (%d and %d)' % (len(heard(b)), len(heard(c))))
    a.paused = 0
    go(players, 1)
    a.gives, a.cars = 3, (40,)
    go(players, 3)
    a.paused = 1
    go(players, 2)
    check(not any(o[3] == 40 for p in (b, c) for o in heard(p)), 'an older client keeps its cars')


def pause_option_off():
    srv = Server(43167, '--max-per-ip', '0', '--traffic', 'shared', '--handover-pause', 'off')
    a, b = players = [Trucker(43167, n, Key()) for n in ('anna', 'ben')]
    check(all(p.join() for p in players), 'two players, --handover-pause off')
    a.x, b.x, a.cars = 0.0, 50.0, (1,)
    go(players, 3)
    a.paused = 1
    go(players, 3)
    check(not heard(b), 'off: a pause moves nothing')


def run(part):
    try:
        part()
    except Exception:
        traceback.print_exc()
        check(False, '%s finished' % part.__name__)


parts = [threading.Thread(target=run, args=(part,)) for part in (packets_lost, owner_pauses, pause_option_off)]
try:
    for part in parts:
        part.start()
    for part in parts:
        part.join()
finally:
    for srv in started:
        srv.stop()
        shutil.rmtree(srv.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
