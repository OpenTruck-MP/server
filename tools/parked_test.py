#!/usr/bin/env python3
"""Offline test of --slow-parked (docs/04 "Parked trucks", src/parked.cpp): a truck that stands still is passed on every 2.2 s, and
at the full rate again with the first change. Stdlib only, starts its own servers (about 45 s, both next to each other).

  python tools/parked_test.py [path to opentruck_server.exe]
"""
import json
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
ON, OFF, HTTP = 43171, 43172, 43173
JOIN, WELCOME, KEEPALIVE, STATE = 1, 2, 5, 0x10
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
TRAILER, EXTRAS = 2, 8
STILL = {'x': 1000.0, 'q': (1, 0, 0, 0), 'v': 0.0, 'steer': 0.1, 'rpm': 600, 'acc': 7, 'lights': 3, 'horn': 0, 'tx': 990.0, 'flags': 4}
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_parked_')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


class Player(threading.Thread):
    """Joins; with `truck` set it sends that 20 times a second. `got` = (time, x, lights) of every state about someone else."""

    def __init__(self, port, name, truck=None):
        super().__init__(daemon=True)
        self.to, self.name_, self.truck, self.id, self.got = ('127.0.0.1', port), name.encode(), truck, 0, []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.005)
        self.start()

    def run(self):
        t0, seq, next_state, next_alive, wobble = time.monotonic(), 0, 0, 0, 0
        while True:
            now = time.monotonic()
            send = []
            if now >= next_alive:
                next_alive = now + 0.5
                send.append((KEEPALIVE, b'') if self.id else (JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(self.name_)) + self.name_))
            if self.truck and self.id and now >= next_state:
                next_state = max(next_state + 0.05, now - 0.05)
                t, wobble = dict(self.truck), -wobble or 0.004  # an idling engine shakes it a little
                body = STATE_B.pack(int((now - t0) * 1000), t['flags'] | TRAILER | EXTRAS, t['x'] + wobble, 5, -20, *t['q'], t['v'], 0, 0, t['steer'], t['v'],
                                    t['rpm'] + wobble * 5000, t['acc'])
                send.append((STATE, body + struct.pack('<3d4fIB', t['tx'], 5, -20, 1, 0, 0, 0, t['lights'], t['horn'])))
            for typ, body in send:
                seq += 1
                self.sock.sendto(HDR.pack(0x544F, 1, typ, seq, self.id, 0) + body, self.to)
            try:
                d = self.sock.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == STATE:
                s = STATE_B.unpack_from(d, HDR.size)
                self.got.append((time.monotonic(), s[2], struct.unpack_from('<I', d, HDR.size + STATE_B.size + 40)[0]))

    def rate(self, secs):
        n = len(self.got)
        time.sleep(secs)
        return (len(self.got) - n) / secs


servers = []
for port, args in ((ON, ['--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test']), (OFF, ['--http', 'off', '--slow-parked', 'off'])):
    folder = os.path.join(tmp, str(port))
    os.mkdir(folder)
    servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--plugins', 'off', '--auth', 'optional', '--max-per-ip', '0', '--layouts', folder,
                                     '--cmd', os.path.join(folder, 'cmd.txt'), *args], stdout=subprocess.DEVNULL))


def parked():
    ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/players', headers={'Authorization': 'Bearer test'})
    return [p['parked'] for p in json.load(urllib.request.urlopen(ask, timeout=3)) if p['name'].startswith('truck')]


try:
    time.sleep(0.7)
    # one truck for each kind of change, so they can all park at the same time
    changes = {'moves 5 cm': {'x': 1000.05}, 'turns 1 degree': {'q': (0.99996, 0, 0.00873, 0)}, 'starts to roll': {'v': 0.3}, 'turns the wheel': {'steer': 0.2},
               'revs up': {'rpm': 900}, 'other parts': {'acc': 8}, 'switches the lights': {'lights': 7}, 'honks': {'horn': 1},
               'trailer moves': {'tx': 990.05}, 'pauses': {'flags': 5}}
    trucks = {what: Player(ON, f'truck{i}', dict(STILL, x=1000.0 + i * 100)) for i, what in enumerate(changes)}
    watcher = Player(ON, 'watcher')
    off_truck, off_watcher = Player(OFF, 'truck', dict(STILL)), Player(OFF, 'watcher')
    check(watcher.rate(4) > 15 * len(trucks), 'just stopped: everything is passed on')
    check(not any(parked()), 'and none of them counts as parked')
    time.sleep(8)
    check(all(parked()), 'after 10 s they do')
    n = len(watcher.got)
    time.sleep(6.7)
    seen = {}
    for at, x, _ in watcher.got[n:]:
        seen.setdefault(round(x / 100), []).append(at)
    gaps = [b - a for times in seen.values() for a, b in zip(times, times[1:])]
    check(len(seen) == len(trucks) and all(2.1 < g < 2.5 for g in gaps), f'each one every 2.2 s ({min(gaps):.2f} to {max(gaps):.2f})' if gaps else 'nothing arrives')
    check(off_watcher.rate(1) > 15, '--slow-parked off: always everything')

    late = Player(ON, 'late')
    time.sleep(1.5)
    check(len(late.got) > 10 * len(trucks), 'somebody who just joined gets everything right away')
    time.sleep(5)
    check(late.rate(3) < 10, 'and is treated like the others after 5 s')

    n = len(watcher.got)
    for i, (what, change) in enumerate(changes.items()):
        t = trucks[what].truck
        t.update({k: v + i * 100 if k == 'x' else v for k, v in change.items()})
    changed = time.monotonic()
    time.sleep(1)
    for i, what in enumerate(changes):
        times = [at for at, x, _ in watcher.got[n:] if round((x - 1000) / 100) == i and at > changed]
        # `pauses` and the others that stay changed must get the full rate from the first one on
        check(len(times) > 14 and times[0] - changed < 0.15, f'{what}: at once, at the full rate again ({len(times)} in 1 s)')
finally:
    for s in servers:
        s.terminate()
        s.wait()
print(f'{fails} failures')
shutil.rmtree(tmp, ignore_errors=True)
sys.exit(fails)
