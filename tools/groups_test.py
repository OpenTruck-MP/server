#!/usr/bin/env python3
"""Offline test of groups (docs/04 "Groups", src/groups.cpp): invites, the group's chat and who can't read it, mutes, the word list,
the leader, and coming back after a lost connection. Stdlib only, starts its own server (about 40 s).

  python -I tools/groups_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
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
import time
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43200, 43201
JOIN, WELCOME, LEAVE, STATE, CHAT_SEND, CHAT_MSG = 1, 2, 4, 0x10, 0x60, 0x61
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
TOKEN = '0123456789abcdef0123'
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_groups_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'groups'), os.path.join(tmp, 'plugins', 'groups'))
for file, line in (('_api_tokens.txt', f'bot {TOKEN} read,chat\n'), ('_chat_filter.txt', 'pineapple\n')):
    with open(os.path.join(tmp, file), 'w') as f:
        f.write(line)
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
        self.said, self.mids, self.sent_at = [], set(), 0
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


def get(path, token):
    request = urllib.request.Request(f'http://127.0.0.1:{HTTP}{path}', headers={'Authorization': 'Bearer ' + token})
    return json.loads(urllib.request.urlopen(request, timeout=5).read())


def heard(got, name):
    return ' / '.join(line[3] for line in got[name])


with open(log, 'w') as out:
    server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'groupstest12',
                               '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.8)
    ann, bob, cat, dan = Player('Ann'), Player('Bob'), Player('Cat'), Player('Dan')

    check("aren't in a group" in heard(ann.chat('/g hello'), 'Ann'), '/g without a group')
    check("can't invite yourself" in heard(ann.chat('/group invite Ann'), 'Ann'), 'not yourself')
    check('Nobody has invited' in heard(bob.chat('/group join'), 'Bob'), 'no way in without an invite')
    got = ann.chat('/group invite Bob')
    check('Invited Bob.' in heard(got, 'Ann') and 'Ann invites you' in heard(got, 'Bob') and not got['Cat'], 'invite', got)
    check('a moment ago' in heard(ann.chat('/group invite bob'), 'Ann'), 'not twice in a row')
    got = bob.chat('/group join')
    check('Bob joined' in heard(got, 'Ann') and 'Bob joined' in heard(got, 'Bob') and not got['Cat'], 'join', got)

    got = ann.chat('/g left at the next exit')
    want = (0, 'Ann', 'group', 'left at the next exit')
    check(got['Ann'] == [want] and got['Bob'] == [want], 'the group reads it', got)
    check(not got['Cat'] and not got['Dan'], "the others don't", got)
    check('onchat' not in text(), "plugins don't see it as chat")
    events = get('/api/v1/events?after=1', TOKEN)['events']
    check(events and not any('exit' in json.dumps(e) for e in events), "the web API doesn't show it", events)
    lines = [c for c in get('/api/chat?after=0', 'groupstest12') if 'exit' in c['text']]
    check(len(lines) == 1 and lines[0]['kind'] == 100, 'the admin page does, once', lines)
    got = ann.chat('hello all')
    check(all(got[n] == [(0, 'Ann', '', 'hello all')] for n in ('Ann', 'Bob', 'Cat', 'Dan')), 'normal chat still goes to everyone', got)
    check('onchat Ann: hello all' in text(), 'and plugins see that one')

    ann.chat('/mygroup'), cat.chat('/mygroup')
    check('mygroup Ann 1' in text() and 'mygroup Cat 0' in text(), 'p.group')
    check(sorted(p['group'] for p in get('/api/v1/players', TOKEN)) == [0, 0, 1, 1], 'group in the web API')

    got = bob.chat('/g I like pineapple')
    check('pineapple' not in heard(got, 'Ann') and '***' in heard(got, 'Ann'), 'the word list counts', got)
    console(f'mute {bob.id}')
    got = bob.chat('/g still here')
    check('You are muted' in heard(got, 'Bob') and not got['Ann'], 'a muted player can\'t write', got)
    got = bob.chat('/group invite Cat')
    check('You are muted' in heard(got, 'Bob') and not got['Cat'], 'or invite', got)
    console(f'unmute {bob.id}')

    bob.chat('/group invite cat')
    cat.chat('/group join')
    check('is in your group already' in heard(cat.chat('/group invite Ann'), 'Cat'), 'already in it')
    check('Only the leader' in heard(cat.chat('/group kick Bob'), 'Cat'), 'only the leader kicks')
    got = heard(ann.chat('/group'), 'Ann')
    check('Ann (leader), Bob, Cat' in got, 'the list', got)
    got = ann.chat('/group kick Cat')
    check('took you out' in heard(got, 'Cat') and 'Cat was taken out' in heard(got, 'Bob'), 'kick', got)
    check(not ann.chat('/g without Cat')['Cat'], "who was kicked doesn't read it")

    key = ann.key
    ann.leave()
    got = heard(bob.chat('/group'), 'Bob')
    check('Ann (offline), Bob (leader)' in got, 'someone who dropped out keeps their place', got)
    ann = Player('Ann', key)
    check(bob.chat('/g back?')['Ann'] == [(0, 'Bob', 'group', 'back?')], 'and is in it again', ann.said)
    fake = Player('Ann')
    fake.chat('/g let me in')
    check(any("aren't in a group" in l[3] for l in fake.said) and not bob.said, 'the same name with another key is not', fake.said)
    fake.leave()

    check('1: Ann, Bob' in console('groups'), 'groups in the console')
    got = bob.chat('/group leave')
    run(0.3)
    check('You left' in heard(got, 'Bob') and 'Bob left' in heard({'Ann': ann.said}, 'Ann') and 'Your group ended' in heard({'Ann': ann.said}, 'Ann'), 'the last one left has no group', ann.said)
    check("aren't in a group" in heard(ann.chat('/g alone'), 'Ann'), 'and can start over')
finally:
    server.kill()
    server.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
