#!/usr/bin/env python3
"""Offline test of the web API for outside tools (docs/04 "Web API", src/admin/webapi.cpp): tokens and what they may do, players,
events with waiting, say, jobs, kick, limits. Stdlib only, starts its own server (about 25 s).

  python -I tools/webapi_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import json
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43197, 43198
JOIN, WELCOME, LEAVE, PLAYER_REMOVE, STATE, CHAT_SEND, CHAT_MSG = 1, 2, 4, 7, 0x10, 0x60, 0x61
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_webapi_')
tokens, log = os.path.join(tmp, '_api_tokens.txt'), os.path.join(tmp, 'server.log')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.key, self.id, self.seq, self.cid, self.said, self.gone = name, Key(), 0, 0, 0, [], False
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
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == PLAYER_REMOVE and HDR.unpack_from(d)[4] == self.id:
                self.gone = True
            elif typ == CHAT_MSG:
                name, role, size = struct.unpack_from('<BBB', body, 15)
                self.said.append(body[18 + name + role:18 + name + role + size].decode())
        if self.id and not self.gone:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, 100, 5, -50, 1, 0, 0, 0, 0, 0, 0, 0, -12.5, 600, 7))

    def chat(self, line):
        self.cid += 1
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(line)) + line.encode())


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.04)


def console(line):
    at = len(read(log))
    with open(os.path.join(tmp, 'cmd.new'), 'w') as f:
        f.write(line + '\n')
    os.replace(os.path.join(tmp, 'cmd.new'), os.path.join(tmp, 'cmd.txt'))
    run(0.9)
    return read(log)[at:]


def call(path, token, data=None, timeout=5):
    """(status, answer), or (0, why) without one."""
    body = None if data is None else urllib.parse.urlencode(data).encode()
    ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/{path}', data=body, headers={'Authorization': 'Bearer ' + token})
    try:
        with urllib.request.urlopen(ask, timeout=timeout) as r:
            return r.status, json.loads(r.read())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read())
    except OSError as e:
        return 0, str(e)


def token_of(name):
    return re.search(rf'^{name} (\S+)', read(tokens), re.M).group(1)


class Later(threading.Thread):
    """A call in the background, so the fake players go on."""
    def __init__(self, *args):
        super().__init__(daemon=True)
        self.args, self.answer, self.took = args, None, 0
        self.start()

    def run(self):
        start = time.monotonic()
        self.answer = call(*self.args, timeout=30)
        self.took = time.monotonic() - start


with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'admin-token-for-the-test', '--name', 'Night "haul"',
                            '--plugins', 'off', '--time', '08:30', '--weather', 'rain', '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.7)
    check(call('v1/server', '')[0] == 401 and call('v1/server', 'admin-token-for-the-test')[0] == 401, 'without a token of its own nobody gets in')
    out = console('api add tracker read')
    console('api add bot read,chat')
    console('api add shop jobs')
    console('api add mod kick')
    tracker, bot, shop, mod = (token_of(n) for n in ('tracker', 'bot', 'shop', 'mod'))
    check(len(tracker) == 32 and tracker not in read(log) and '_api_tokens.txt' in out and len({tracker, bot, shop, mod}) == 4, 'api add makes tokens, and never logs them', out)
    for line, want in (('api', 'bot: read,chat'), ('api add bot read', 'token bot already'), ('api add x fly', 'usage: api'), ('api add a.b read', 'the name can have'), ('api remove nope', 'no token nope')):
        out = console(line)
        check(want in out, f'console: {line}', out)
    check(call('status', tracker)[0] == 401 and call('cmd', bot, {'line': 'players'})[0] == 401, "a token doesn't open the admin page")

    code, server = call('v1/server', tracker)
    check(code == 200 and server['name'] == 'Night "haul"' and server['players'] == 0 and server['time'].startswith('08:3') and server['rain'] is True and server['game'] == 'ats', 'server', server)
    last = call('v1/events', bot)[1]['last']
    ann = Player('ann')
    code, seen = call('v1/players', tracker)
    p = seen[0] if seen else {}
    check(p.get('name') == 'ann' and p.get('key') == ann.key.id and p.get('x') == 100 and p.get('speed') == 12.5 and '127.0.0.1' not in json.dumps(seen), 'players, without addresses', seen)
    code, got = call(f'v1/events?after={last}', tracker)
    check([(e['type'], e['name']) for e in got['events']] == [('join', 'ann')] and got['last'] == last + 1, 'the join is an event', got)

    wait = Later(f'v1/events?after={got["last"]}&wait=10', bot)
    run(0.8)
    check(wait.answer is None and srv.poll() is None, 'asking with wait waits')
    ann.chat('hello there')
    run(0.6)
    check(wait.answer and wait.answer[1]['events'][0]['text'] == 'hello there' and wait.answer[1]['events'][0]['type'] == 'chat' and wait.took < 2, 'and answers with the chat line right away', wait.answer)
    now = call(f'v1/events?after={got["last"]}', tracker)[1]
    check(now['events'] == [] and now['last'] == got['last'] + 1, "a token without chat doesn't see it", now)
    wait = Later(f'v1/events?after={now["last"]}&wait=2', bot)
    run(3)
    check(wait.answer and wait.answer[1] == {'last': now['last'], 'events': []} and 1.8 < wait.took < 2.8, 'nothing new: an empty answer after the time', (wait.answer, wait.took))
    waits = [Later(f'v1/events?after={now["last"]}&wait=4', bot) for _ in range(3)]
    run(0.5)
    check(sum(w.answer is not None and w.answer[0] == 429 for w in waits) == 1, 'two may wait at once, not three')

    code, _ = call('v1/say', bot, {'name': 'Bob', 'text': 'hi from Discord'})
    run(0.5)
    check(code == 200 and ann.said[-1] == 'Bob: hi from Discord', 'say is in the chat', ann.said)
    check(any(w.answer and w.answer[0] == 200 and w.answer[1]['events'][0]['type'] == 'say' for w in waits), 'and an event')
    check(call('v1/say', tracker, {'text': 'x'})[0] == 403 and call('v1/players', shop)[0] == 403 and call('v1/kick', bot, {'id': ann.id})[0] == 403, 'a token only does what it may')
    check(call('v1/say', bot, {'text': 'x' * 201})[0] == 400 and call('v1/say', bot, {'text': ' '})[0] == 400 and call('v1/nope', bot)[0] == 404 and call('v1/say', bot)[0] == 405, 'wrong requests say so')
    ann.said.clear()
    ann.chat('/list')
    run(0.8)
    ann.chat('/msg ann a secret')
    run(1.5)
    check(ann.said and 'secret' not in json.dumps(call('v1/events?after=1', bot)) and 'online' not in json.dumps(call('v1/events?after=1', bot)), 'private lines and command answers are not events')

    job = {'srcCompany': 'sf_port', 'srcCity': 'san_francisc', 'dstCompany': 'port_la', 'dstCity': 'los_angeles', 'cargo': 'apples', 'hours': 24}
    code, made = call('v1/jobs', shop, job)
    check(code == 200 and made['id'] > 0, 'a job', made)
    listed = call('v1/jobs', tracker)[1]
    check(len(listed) == 1 and listed[0]['cargo'] == 'apples' and listed[0]['hours'] == 24 and listed[0]['urgency'] == 2, 'it is in the list', listed)
    check(call('v1/jobs', shop, {**job, 'cargo': ''})[0] == 400 and call('v1/jobs', shop, {**job, 'hours': 'soon'})[0] == 400, 'a bad one is refused')
    console('job post a b c d apples')
    admin_job = [j['id'] for j in call('v1/jobs', tracker)[1] if j['id'] != made['id']][0]
    check(call('v1/jobs/remove', shop, {'id': admin_job})[0] == 404 and call('v1/jobs/remove', shop, {'id': made['id']})[0] == 200, "it can remove its own, not the host's")

    codes = [call('v1/server', tracker)[0] for _ in range(40)]
    check(codes[0] == 200 and 429 in codes and call('v1/events', bot)[0] == 200, 'too many requests are refused, for that token only', codes)
    last = call('v1/events', bot)[1]['last']
    check(call('v1/kick', mod, {'id': 99})[0] == 404 and call('v1/kick', mod, {'id': ann.id, 'reason': 'ramming'})[0] == 200, 'kick')
    run(0.5)
    got = call(f'v1/events?after={last}', bot)[1]['events']
    check(ann.gone and got and got[-1]['type'] == 'leave' and got[-1]['reason'] == 'kicked' and 'api mod' in read(os.path.join(tmp, '_modlog.txt')), 'the player is gone, with the token in the mod log', got)
    got = call('v1/events?after=999999', bot)[1]
    check(len(got['events']) > 3, 'a number from before a restart starts over', got)

    wait = Later(f'v1/events?after={got["last"]}&wait=20', bot)
    run(0.4)
    console('api remove bot')
    check(call('v1/server', bot)[0] == 401 and wait.answer is not None and 'tracker' in read(tokens), 'a removed token stops working, also one that waits')
    with open(tokens, 'w') as f:
        f.write('# mine\nmine 0123456789abcdef read\nshort 123 read\n')
    run(4.5)
    check(call('v1/server', '0123456789abcdef')[0] == 200 and call('v1/server', shop)[0] == 401 and 'line 3 ignored' in read(log), 'an edited file counts after a few seconds')
    for _ in range(3):  # hangs up while it waits
        s = socket.create_connection(('127.0.0.1', HTTP))
        s.sendall(b'GET /api/v1/events?wait=20&after=9999 HTTP/1.1\r\nAuthorization: Bearer 0123456789abcdef\r\n\r\n')
        time.sleep(0.2)
        s.close()
    time.sleep(0.5)
    check(call('v1/server', '0123456789abcdef')[0] == 200 and srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
