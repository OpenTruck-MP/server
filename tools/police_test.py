#!/usr/bin/env python3
"""Offline test of the police plugin (../plugins/police), p:fine and onFine (docs/18 "Fines"). Stdlib only, starts its own server
(about 25 s). Skipped when the plugins repo isn't next to this one.

  python -I tools/police_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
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
PORT = 43205
JOIN, WELCOME, LEAVE, STATE, WORLD_TIME, SERVER_TEXT, CHAT_SEND, CHAT_MSG = 1, 2, 4, 0x10, 0x12, 0x18, 0x60, 0x61
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_police_')
source = os.path.join(os.path.dirname(os.path.dirname(TOOLS)), 'plugins', 'police')
if not os.path.isdir(source):
    print('no police plugin next to this repo, 0 failures')
    sys.exit(0)
shutil.copytree(source, os.path.join(tmp, 'plugins', 'police'))
os.makedirs(os.path.join(tmp, 'plugin_settings'))
with open(os.path.join(tmp, 'plugin_settings', 'police.toml'), 'w') as f:
    f.write('enabled = true\nwait = 3\nannounce = true\n')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'fines'), os.path.join(tmp, 'plugins', 'fines'))
log = os.path.join(tmp, 'server.log')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, name, key=None):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.key, self.id, self.seq, self.cid = name, key or Key(), 0, 0, 0
        self.x, self.speed = 100, 0
        self.said, self.mids, self.sent_at, self.day = [], set(), 0, None
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)
        run(0.5)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def step(self):
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            typ, body = d[3], d[HDR.size:]
            if typ == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == WORLD_TIME:
                self.day = struct.unpack_from('<d', body)[0]
            elif typ == SERVER_TEXT:  # p:send
                self.said.append((2, '', '', body[1:1 + body[0]].decode()))
            elif typ == CHAT_MSG:
                mid, kind, _, _, _, name, role, size = struct.unpack_from('<IBHIIBBB', body)
                if mid not in self.mids:
                    self.mids.add(mid)
                    parts = body[18:18 + name], body[18 + name:18 + name + role], body[18 + name + role:18 + name + role + size]
                    self.said.append((kind, *(p.decode() for p in parts)))
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, self.x, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, self.speed, 600, 7))

    def chat(self, line):
        """Sends a line and returns what every player got after it: {name: [(kind, from, role, text)]}."""
        run(max(0, self.sent_at + 1.55 - time.monotonic()))
        self.sent_at = time.monotonic()
        for p in players:
            p.said.clear()
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(line)) + line.encode())
        run(0.35)
        return {p.name: list(p.said) for p in players}

    def leave(self):
        self.send(LEAVE)
        players.remove(self)
        run(0.3)


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in list(players):
            p.step()
        time.sleep(0.03)


def console(line):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.new'), 'w') as f:
        f.write(line + '\n')
    os.replace(os.path.join(tmp, 'cmd.new'), os.path.join(tmp, 'cmd.txt'))
    run(0.9)
    return text()[at:]


def heard(got, name):
    return ' / '.join(line[3] for line in got[name])


with open(log, 'w') as out:
    server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', 'off',
                               '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.8)
    cop, bob, far = Player('Cop'), Player('Bob'), Player('Far')
    bob.x, bob.speed, far.x = 220, 25, 2000
    run(1)
    check('for the police' in heard(cop.chat('/radar'), 'Cop'), 'not without the permission')
    for line in ('role define police #3b82f6', 'role allow police police.duty', f'role set {cop.id} police', f'money set {bob.id} 700'):
        console(line)
    got = heard(cop.chat('/radar now'), 'Cop')
    check(f'Bob ({bob.id}): 90 km/h, 120 m away' in got and 'Far' not in got, 'radar', got)
    check('Usage: /fine' in heard(cop.chat('/fine Bob'), 'Cop'), 'usage')
    check('yourself' in heard(cop.chat(f'/fine {cop.id} 5 x'), 'Cop'), 'not yourself')
    check('A fine is 1 to 5000' in heard(cop.chat(f'/fine {bob.id} 9999 x'), 'Cop'), 'the highest fine')
    check('too far away' in heard(cop.chat(f'/fine {far.id} 50 x'), 'Cop'), 'only near you')

    got = cop.chat(f'/fine {bob.id} 500 speeding')
    check('You were fined 500, and you have 200 left. speeding (by Cop)' in heard(got, 'Bob'), 'Bob hears why', got['Bob'])
    check('Bob paid 500' in heard(got, 'Cop') and 'Bob was fined 500: speeding' in heard(got, 'Far'), 'the others too', got)
    check('onFine Bob 500 500 police speeding (by Cop)' in text(), 'other plugins get onFine')
    check('a moment ago' in heard(cop.chat(f'/fine {bob.id} 500 again'), 'Cop'), 'not twice in a row')
    run(2)
    check('only had 200 of 500' in heard(cop.chat(f'/fine {bob.id} 500 and again'), 'Cop'), 'no more than they have')
    check('has 0' in console(f'money {bob.id}'), 'the balance is 0')
    check('PASS bad' in text() and 'FAIL bad' not in text(), 'wrong amounts and reasons are errors')
    check('main.luau:' not in text() and 'init.luau:' not in text(), 'no plugin errors')
finally:
    if fails:
        print(text())
    server.kill()
    server.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
