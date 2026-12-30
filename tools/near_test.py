#!/usr/bin/env python3
"""--near (src/parked.cpp): trucks that are far apart hear from each other every 2.2 s. Stdlib only, starts its own servers on 43160
and 43161 (about 20 s).

  python tools/near_test.py [server exe]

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


class Driver(OldPlayer):
    x, valid, t0 = 0.0, 4, time.monotonic()

    def drive(self):
        ms = int((time.monotonic() - self.t0) * 1000)
        self.send(STATE, struct.pack('<IB3d4f3ffffI', ms, self.valid, self.x, 0, 0, 1, 0, 0, 0, 20, 0, 0, 0, 20, 900, 0))


def run(players, secs):
    """Everybody drives, 20 states a second. Gives {(who, from whom): [times]}."""
    for p in players:
        p.got.clear()
        p.s.settimeout(0)
    heard, end, due = {}, time.monotonic() + secs, time.monotonic()
    while time.monotonic() < end:
        if time.monotonic() >= due:
            due += 0.05
            for p in players:
                p.x += 1
                p.drive()
        for p in players:
            try:
                while True:
                    d = p.s.recv(2048)
                    if d[3] == STATE:
                        heard.setdefault((p.name, struct.unpack_from('<H', d, 8)[0]), []).append(time.monotonic())
            except (BlockingIOError, ConnectionResetError):
                pass
        time.sleep(0.002)
    return heard


def group(port):
    players = [Driver(port, name, Key()) for name in ('anna', 'ben', 'carl', 'watcher')]
    for p, x in zip(players, (0, 2900, 6000, 0)):
        p.join()
        p.x = float(x)
    return players


on, off = Server(43160, '--max-per-ip', '0'), Server(43161, '--max-per-ip', '0', '--near', '0')
try:
    a, b, c, w = players = group(43160)
    w.drive = lambda: w.send(5)  # never has a position
    heard = run(players, 3)
    check(len(heard.get((a.name, c.id), [])) > 40, 'somebody who just joined gets everything for 5 s')
    run(players, 3)
    heard = run(players, 7)
    near, far = heard.get((a.name, b.id), []), heard.get((a.name, c.id), [])
    check(len(near) > 120, 'close by: the full rate (%d in 7 s)' % len(near))
    gaps = [y - x for x, y in zip(far, far[1:])]
    check(gaps and all(2.1 < g < 2.5 for g in gaps), 'far away: every 2.2 s (%s)' % ', '.join('%.2f' % g for g in gaps))
    check(len(heard.get((b.name, c.id), [])) < 6 and len(heard.get((c.name, a.id), [])) < 6, 'both ways, and 3.1 km is far')
    check(len(heard.get((w.name, c.id), [])) > 120, 'who has no position gets everything')
    c.x = a.x + 500
    heard = run(players, 2)
    check(len(heard.get((a.name, c.id), [])) > 30, 'coming closer: the full rate again')
    d = group(43161)
    heard = run(d, 6.5)
    check(len(heard.get((d[0].name, d[2].id), [])) > 110, '--near 0: always everything')
finally:
    for srv in started:
        srv.stop()
        shutil.rmtree(srv.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
