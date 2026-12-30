#!/usr/bin/env python3
"""JOB_LIST (all jobs a player has, src/jobs.cpp) and MAP_STYLE_MORE (more coloured players than fit into a packet, src/mapstyle.cpp).
Stdlib only, starts its own servers on 43162 and 43163 (about 40 s).

  python tools/lists_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import socket
import struct
import sys
import tempfile
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import Key  # noqa: E402
from secure_test import CHAT_SEND, KEEPALIVE, OldPlayer, Server, check, fails, started  # noqa: E402

JOB_POST, JOB_LIST, JOB_REMOVE, MAP_STYLE, MAP_STYLE_MORE = 0x30, 0x32, 0x31, 0x75, 0x79
PLAYERS, FIT = 200, 194


def server(port, *args):
    folder = tempfile.mkdtemp(prefix='ot_lists_')
    shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'lists'), os.path.join(folder, 'plugins', 'lists'))
    return Server(port, '--max-per-ip', '0', '--timeout', '100000', '--plugins', os.path.join(folder, 'plugins'), *args, folder=folder)


def say(player, text, cid=[0]):
    cid[0] += 1
    player.send(CHAT_SEND, struct.pack('<IB', cid[0], len(text)) + text.encode())


def listen(player, secs):
    """[(type, body)] of the next secs."""
    out, end = [], time.monotonic() + secs
    player.s.settimeout(0.05)
    beat = 0
    while time.monotonic() < end:
        if time.monotonic() > beat:
            beat = time.monotonic() + 1
            player.send(KEEPALIVE)
        try:
            d = player.s.recv(2048)
            out.append((d[3], d[12:]))
        except (TimeoutError, ConnectionResetError):
            pass
    return out


def job_lists(got):
    out = []
    for typ, body in got:
        if typ == JOB_LIST:
            count, = struct.unpack_from('<H', body)
            out.append(struct.unpack_from('<%dI' % count, body, 2) if len(body) == 2 + 4 * count else 'bad size')
    return out


def jobs():
    srv = server(43162)
    a, b = OldPlayer(43162, 'anna', Key()), OldPlayer(43162, 'ben', Key())
    a.join()
    b.join()
    check(() in job_lists(listen(a, 11)), 'jobs: none, and the list says so')
    srv.cmd('job post sf_port san_francisc port_la los_angeles milk')
    say(b, '/offer')
    results = {}
    both = [threading.Thread(target=lambda p=p: results.update({p.name: listen(p, 11.5)})) for p in (a, b)]
    [t.start() for t in both]
    [t.join() for t in both]
    la, lb = job_lists(results[a.name])[-1:], job_lists(results[b.name])[-1:]
    check(la and len(la[0]) == 1, 'jobs: one for everyone (%s)' % la)
    check(lb and len(lb[0]) == 2 and set(la[0]) < set(lb[0]), "jobs: an offer is only in its player's list (%s)" % lb)
    srv.cmd('job remove all')
    check(job_lists(listen(b, 11))[-1:] == [()], 'jobs: empty again after a remove')


def styles_of(body):
    return [struct.unpack_from('<H', body, 1 + 6 * i)[0] for i in range(body[0])] if len(body) == 1 + 6 * body[0] else 'bad size'


def own_address(i):  # 10 logins a second is the limit for one
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('127.0.1.%d' % (i + 1), 0))
    return s


def styles():
    server(43163, '--max', '255')
    crowd = [OldPlayer(43163, 'p%d' % i, Key(), sock=own_address(i)) for i in range(PLAYERS)]
    check(all(p.join() is not False and p.id for p in crowd), 'styles: %d players in' % PLAYERS)
    first = crowd[0]
    for count in (FIT - 1, FIT, PLAYERS):
        listen(first, 0.3)
        say(first, '/paint %d' % count)
        got = listen(first, 7)
        last = [styles_of(b) for t, b in got if t == MAP_STYLE][-1:]
        more = [styles_of(b) for t, b in got if t == MAP_STYLE_MORE][-1:]
        want = [] if count < FIT else [count - FIT]
        check(last and len(last[0]) == min(count, FIT) and [len(m) for m in more] == want, 'styles: %d coloured, %s in the second packet' % (count, want))
        check(last and len(set(last[0] + (more[0] if more else []))) == count, 'styles: everybody once')


try:
    parts = [threading.Thread(target=f) for f in (jobs, styles)]
    [t.start() for t in parts]
    [t.join() for t in parts]
finally:
    for s in started:
        s.stop()
        shutil.rmtree(s.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
