#!/usr/bin/env python3
"""Offline test of the votes plugin (../plugins/votes): who may start and answer one, what it takes to pass, the kick, the weather and
the time. Stdlib only, starts its own server (about 45 s). Skipped when the plugins repo isn't next to this one.

  python -I tools/votes_test.py [server exe]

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
PORT = 43202
JOIN, WELCOME, LEAVE, STATE, WORLD_TIME, SERVER_TEXT, CHAT_SEND, CHAT_MSG = 1, 2, 4, 0x10, 0x12, 0x18, 0x60, 0x61
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_votes_')
source = os.path.join(os.path.dirname(os.path.dirname(TOOLS)), 'plugins', 'votes')
if not os.path.isdir(source):
    print('no votes plugin next to this repo, 0 failures')
    sys.exit(0)
shutil.copytree(source, os.path.join(tmp, 'plugins', 'votes'))
os.makedirs(os.path.join(tmp, 'plugin_settings'))
with open(os.path.join(tmp, 'plugin_settings', 'votes.toml'), 'w') as f:
    f.write('enabled = true\nseconds = 10\nwait = 0\n')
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
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, 100, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))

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

    def answer(self, yes_or_no):  # the number is ignored, it only makes the line a new one: the server refuses the same line within 3 s
        return self.chat(f'/{yes_or_no} {self.cid}')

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
    server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', 'off', '--rain-chance', '0',
                               '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.8)
    ann, bob, cat, dan = Player('Ann'), Player('Bob'), Player('Cat'), Player('Dan')
    run(1)
    check('no vote right now' in heard(ann.answer('yes'), 'Ann'), 'nothing to answer')
    check('Usage: /vote kick <player>, /vote rain' in heard(ann.chat('/vote pizza'), 'Ann'), 'usage')
    check('vote yourself' in heard(ann.chat('/vote kick ann'), 'Ann'), 'not yourself')
    check("No player 'zed'" in heard(ann.chat('/vote kick zed'), 'Ann'), 'nobody by that name')

    got = ann.chat('/vote kick Dan')
    check('Ann wants to kick Dan' in heard(got, 'Dan') and 'Ann wants to kick Dan' in heard(got, 'Bob'), 'a vote starts', got)
    check('a vote already' in heard(bob.chat('/vote rain'), 'Bob'), 'one at a time')
    check('about yourself' in heard(dan.answer('no'), 'Dan'), "the target can't vote")
    bob.answer('yes')
    got = cat.answer('no')
    check('Vote failed: kick Dan. 2 yes, 1 no, it needs 3 yes' in heard(got, 'Ann'), 'two yes are too few, and it ends when everyone answered', got)

    ann.chat('/vote kick dan'), bob.answer('no'), bob.answer('yes')
    got = cat.answer('yes')
    run(0.5)
    check('Vote passed: kick Dan. 3 yes, 0 no' in heard(got, 'Ann'), 'three pass, and Bob could change his mind', got)
    check('kick' in text() and 'The players voted you out' in text(), 'Dan is kicked')
    players.remove(dan)

    ann.chat('/vote rain'), bob.answer('yes')
    check('Vote passed' in heard(cat.answer('yes'), 'Ann'), 'rain passes')
    now = console('weather')
    check('weather: rain,' in now, 'and it rains', now)
    ann.chat('/vote night'), bob.answer('yes')
    cat.answer('yes')
    run(0.5)
    check(ann.day and 22 <= ann.day / 3600 < 22.1, 'night', ann.day)

    key = bob.key
    ann.chat('/vote clear'), bob.answer('yes')
    bob.leave()
    bob = Player('Bob2', key)
    run(1)
    got = heard(bob.answer('yes'), 'Ann')
    ann.said.clear()
    run(8.5)
    check('2 yes, 0 no' in ' '.join(l[3] for l in ann.said), 'coming back is not a second vote, and time runs out', ann.said)

    console('role define mod #ff0000')
    console(f'role set {cat.id} mod')
    check('is staff' in heard(ann.chat('/vote kick cat'), 'Ann'), 'staff is safe')
    check('main.luau:' not in text(), 'no plugin errors')
finally:
    if fails:
        print(text())
    server.kill()
    server.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
