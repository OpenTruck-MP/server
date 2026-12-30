#!/usr/bin/env python3
"""Offline test of playtime and guests (docs/04 "Playtime", src/playtime.cpp): what counts as driving, --guest-hours, trust, and
that it's still there after a restart. Stdlib only, starts its own server (about 25 s).

  python -I tools/playtime_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
import re
import shutil
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43196
JOIN, WELCOME, LEAVE, STATE, PROP_SET, CHAT_SEND, CHAT_MSG, GHOST = 1, 2, 4, 0x10, 0x14, 0x60, 0x61, 0x70
HDR, STATE_B, PROP = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI'), struct.Struct('<I3d4fQQBB')
fails, players, servers = 0, [], []
tmp = tempfile.mkdtemp(prefix='ot_playtime_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'playtime'), os.path.join(tmp, 'plugins', 'playtime'))
log = os.path.join(tmp, 'server.log')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def start(*args):
    with open(log, 'a') as out:
        servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'),
                                         '--prop-roles', 'all', '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt'), *args], stdout=out, stderr=out))
    time.sleep(0.8)


def stop():
    players.clear()
    servers[-1].kill()
    servers[-1].wait()


class Player:
    def __init__(self, name, key):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.key, self.speed, self.flags, self.id, self.seq, self.cid = name, key, 0, 0, 0, 0, 0
        self.said, self.mids, self.ghosts = [], set(), None  # ghosts: False = the games decide
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)
        run(0.8)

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
            elif typ == AUTH_CHALLENGE and self.key:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == GHOST:
                ids = struct.unpack_from(f'<{body[1]}H', body, 2)
                self.ghosts = {p.name for p in players if p.id in ids} if body[0] else False
            elif typ == CHAT_MSG:
                mid, _, _, _, _, name, role, size = struct.unpack_from('<IBHIIBBB', body)
                if mid not in self.mids:
                    self.mids.add(mid)
                    self.said.append(body[18 + name + role:18 + name + role + size].decode())
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, self.flags, 100, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, self.speed, 600, 7))

    def chat(self, line):
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(line)) + line.encode())
        run(1.6)

    def prop(self):
        """Places a prop, returns whether the server made it."""
        at, path = len(text()), b'/model/cone.pmd'
        self.send(PROP_SET, PROP.pack(0, 100, 0, 50, 1, 0, 0, 0, 0, 0, 0, len(path)) + path)
        run(0.5)
        return ' created' in text()[at:]


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.04)


def console(line):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.new'), 'w') as f:
        f.write(line + '\n')
    os.replace(os.path.join(tmp, 'cmd.new'), os.path.join(tmp, 'cmd.txt'))
    run(0.9)
    return text()[at:]


def saved(key):
    console('playtime')  # saves first
    db = sqlite3.connect(os.path.join(tmp, '_playtime.sqlite'))
    row = db.execute('SELECT name, online, driven, trusted FROM playtime WHERE key = ?', (key.id,)).fetchone()
    db.close()
    return row


ann_key, bo_key = Key(), Key()
try:
    start()
    ann = Player('ann', ann_key)
    run(1)
    check(ann.ghosts is None and not ann.said and ann.prop(), 'without --guest-hours nobody is a guest')
    before = saved(ann_key)
    check(before[0] == 'ann' and before[1] > 1 and before[2] == 0, 'standing still is time on the server, not driving', before)
    ann.speed = -8.0
    run(2)
    ann.speed, ann.flags = 20.0, 1
    run(1.5)
    ann.speed, ann.flags = 0.0, 0
    after = saved(ann_key)
    check(1.5 < after[2] < 2.6, 'driving counts, backwards too, but not with the game paused', after)
    check(after[1] - after[2] > 2, 'time on the server goes on', after)
    stop()

    start('--guest-hours', '0.0025')  # 9 seconds
    ann, bo, none = Player('ann', ann_key), Player('bo', bo_key), Player('none', None)
    run(0.5)
    check(ann.ghosts == {'ann', 'bo', 'none'}, 'new players are ghosts for everyone', ann.ghosts)
    check(len(ann.said) == 1 and 'others drive through you. That ends once you have driven 1 min more' in ann.said[0], 'and they are told, once', ann.said)
    check('You have no player key' in ''.join(none.said), 'someone without a key is told why', none.said)
    check(not bo.prop(), "guests can't place props, even with --prop-roles all")
    check('once you have driven here' in bo.said[-1], 'they are told that too', bo.said)
    console(f'trust {bo.id}')
    check(ann.ghosts == {'ann', 'none'} and "aren't new here" in bo.said[-1] and bo.prop(), 'trust lets someone skip it', (ann.ghosts, bo.said))
    ann.chat('/me')
    check('me ann guest true ghost true drove true on true' in text(), 'plugins see it', text()[-400:])
    ann.speed = 15.0
    run(5.5)
    check(ann.ghosts == {'ann', 'none'}, 'the time from before the restart counts, but it is not enough yet', ann.ghosts)
    run(3)
    check(ann.ghosts == {'none'} and "aren't new here" in ann.said[-1], 'after driving long enough they are solid', (ann.ghosts, ann.said))
    out = console(f'untrust {bo_key.id}')
    check(ann.ghosts == {'bo', 'none'} and 'trusted' not in out, 'untrust, by key', ann.ghosts)
    console('role define helper #00ff00')
    console(f'role set {bo.id} helper')
    check(ann.ghosts == {'none'}, 'who has a role is no guest', ann.ghosts)
    for line, want in (('playtime 99', 'no player with id'), ('trust', 'usage: playtime'), ('playtime 1 2', 'usage: playtime'), (f'playtime {ann.id}', f'{ann_key.id} ann drove 0.0 h')):
        out = console(line)
        check(want in out, f'console: {line}', out)
    out = console('playtime')
    check(re.search(rf'{ann_key.id} ann: drove.*\n.*{bo_key.id} bo: drove 0\.0 h', out), 'the list, who drove most first', out)
    with open(os.path.join(tmp, '_modlog.txt'), encoding='utf-8') as f:
        modlog = f.read()
    check('trust' in modlog and 'untrust' in modlog, 'both are in the mod log', modlog)
    check(servers[-1].poll() is None and 'playtime: can' not in text(), 'server still running, no file errors')
    bad = subprocess.run([EXE, '--config', 'off', '--guest-hours', '-1'], capture_output=True, text=True, timeout=5)
    check(bad.returncode == 2 and 'bad --guest-hours' in bad.stdout, 'a wrong number is refused')
finally:
    for s in servers:
        s.kill()
        s.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
