#!/usr/bin/env python3
"""Offline test of reports, the mod log and the chat filter (docs/04 "Reports", "Mod log", "Chat"). Stdlib only, starts its own server.

  python tools/mod_test.py [path to opentruck_server.exe]

Checks: the word list (whole words, *, !, other alphabets, /msg, read again when it changes), /report (who gets told, what is
kept, the limits, somebody who just left), /reports for a role, the console and admin page side, that kicks, bans, mutes, roles
and the allowlist land in the mod log with who did it, and that it's all still there after a restart.
"""
import json
import os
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
PORT, HTTP = 43151, 43152
JOIN, WELCOME, LEAVE, KEEPALIVE, CHAT_SEND, CHAT_MSG = 1, 2, 4, 5, 0x60, 0x61
HDR, SEND_B, MSG_B = struct.Struct('<HBBIHH'), struct.Struct('<IB'), struct.Struct('<IBHIIBBB')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_mod_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'mod'), os.path.join(tmp, 'plugins', 'mod'))
log, words = os.path.join(tmp, 'server.log'), os.path.join(tmp, '_chat_filter.txt')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def until(test, seconds=4):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if test():
            return True
        time.sleep(0.03)
    return False


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def cmd(line, answer):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.txt'), 'w', encoding='utf-8') as f:
        f.write(line + '\n')
    check(until(lambda: answer in text()[at:]), f'{line}: {answer}')
    time.sleep(0.05)
    return text()[at:]


def api(path, **params):
    data = urllib.parse.urlencode(params).encode() if params else None
    request = urllib.request.Request(f'http://127.0.0.1:{HTTP}{path}', data, {'Authorization': 'Bearer test'})
    with urllib.request.urlopen(request, timeout=5) as reply:
        return json.load(reply)


class Player(threading.Thread):
    """Joins with a key and stays on until stop() or the server drops it."""

    def __init__(self, name, key):
        super().__init__(daemon=True)
        self.name_, self.key, self.on, self.id, self.cid, self.seen, self.lines = name, key, True, 0, 0, set(), []
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.05)
        self.start()
        check(until(lambda: f"player {self.id} '{name}' key {key.id}" in text()), f'{name} joins')

    def send(self, typ, body=b''):
        self.sock.sendto(HDR.pack(0x544F, 1, typ, 1, self.id, 0) + body, ('127.0.0.1', PORT))

    def run(self):
        name, last = self.name_.encode(), 0
        while self.on:
            if time.monotonic() - last > 0.5:
                last = time.monotonic()
                self.send(KEEPALIVE) if self.id else self.send(JOIN, struct.pack('<IHB', int(self.key.id[:7], 16) | 1, 1, len(name)) + name)
            try:
                d = self.sock.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            typ, body = HDR.unpack_from(d)[2], d[HDR.size:]
            if typ == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == CHAT_MSG:
                mid, kind, _, _, _, nl, rl, tl = MSG_B.unpack_from(body)
                if mid not in self.seen:
                    self.seen.add(mid)
                    self.lines.append((kind, body[MSG_B.size + nl + rl:][:tl].decode('utf-8')))
        self.send(LEAVE)

    def say(self, line):  # slower than the chat's rate limit
        time.sleep(max(0, getattr(self, 'next', 0) - time.monotonic()))
        self.next = time.monotonic() + 1.55
        self.cid += 1
        data = line.encode()
        self.send(CHAT_SEND, SEND_B.pack(self.cid, len(data)) + data)

    def got(self, want, at=0, kind=None, seconds=2):
        return until(lambda: any(want in t and kind in (None, k) for k, t in self.lines[at:]), seconds)

    def stop(self):
        self.on = False
        self.join()


def start():
    with open(log, 'a') as out:
        p = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test', '--plugins', os.path.join(tmp, 'plugins'),
                              '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
    time.sleep(1)
    return p


def says(who, line, want, other):
    at = len(other.lines)
    who.say(line)
    check(other.got(want, at), f'{line!r} arrives as {want!r}' + ('' if other.got(want, at, seconds=0.1) else f', got {other.lines[at:]}'))


boss, alice, bob = Key(), Key(), Key()
with open(os.path.join(tmp, '_roles.txt'), 'w') as f:
    f.write(f'role Mod #ff0000\nplayer {boss.id} Mod - boss\nallow mod server.reports\n')
with open(words, 'w', encoding='utf-8') as f:
    f.write('\ufeff# not nice\ndarn\n*heck*\nbad word # a phrase\n!verybad\nХрен\na*b\n*\n')
srv = start()
try:
    check('chat filter: 5 words' in text() and 'line 7 ignored' in text() and 'line 8 ignored' in text(), 'the word list is read, wrong lines are told')
    s, a, b = Player('boss', boss), Player('alice', alice), Player('bob', bob)

    # chat filter
    says(b, 'DARN you, darned heckler', '**** you, darned ****ler', a)
    at = len(a.lines)
    b.say('that is veryBAD, right')
    check(b.got("wasn't sent"), 'a ! word: the sender is told')
    a.say('this is a bad  word, a bad word and a хрен')
    check(b.got('this is a bad  word, a *** **** and a ****'), 'a phrase and another alphabet')
    check(not any('verybad' in t.lower() for _, t in a.lines[at:]), 'and nobody else got the ! word')
    b.say(f'/msg {a.id} darn it')
    check(a.got('**** it', kind=3), '/msg goes through it too')
    check(not any('darn it' in t for _, t in a.lines + b.lines), 'and nobody sees the word')
    check('bob wrote: DARN you, darned heckler' in text(), 'the server log has what was written')
    with open(words, 'w', encoding='utf-8') as f:
        f.write('frog*\n')
    check(until(lambda: 'the file changed, 1 words' in text(), 8), 'the list is read again when it changes')
    says(b, 'darn frogs, bullfrog', 'darn ****s, bullfrog', a)

    # reports
    b.say(f'/msg {s.id} a secret for the boss')
    check(s.got('a secret'), 'bob tells boss something')
    a.say('/report bob')
    check(a.got('Usage: /report'), '/report without a reason')
    a.say('/report nosuch hello')
    check(a.got("No player 'nosuch'"), '/report about nobody')
    a.say('/report alice hello')
    check(a.got("can't report yourself"), '/report about yourself')
    at = len(b.lines)
    a.say('/report bob pushed me off the road')
    check(a.got('Your report about bob was sent'), '/report')
    check(s.got('Report #1: alice reports bob: pushed me off the road'), 'a role with server.reports is told')
    time.sleep(0.3)
    check(not any('eport' in t for _, t in b.lines[at:]), "bob isn't told")
    a.say('/report bob again')
    check(a.got('You already reported bob'), 'the same player twice')
    a.say('/report boss sleeps')
    check(a.got('Wait a minute'), 'one report a minute')
    b.say('/reports')
    check(b.got('Unknown command /reports'), "/reports isn't for everyone")
    s.say('/reports')
    check(s.got('1 open') and s.got('#1 bob: pushed me off the road (from alice'), '/reports lists it for the role')
    out = cmd('report 1', 'report #1 bob: pushed me off the road')
    check('**** you' in out and '**** it' in out and 'secret' not in out, "it keeps bob's chat, without what he told others in private")
    rep = api('/api/reports')[0]
    check(rep['who'] == bob.id and rep['by_who'] == alice.id and not rep['closed'] and api('/api/status')['reports'] == 1, 'the admin page has it')
    s.say('/reports close 1 talked to him')
    check(s.got('Report #1 closed') and a.got('Your report about bob was looked at'), 'closed by the role, the reporter is told')
    s.say('/reports close 1')
    check(s.got("Can't: report #1 is closed already, by boss"), 'closed only once')
    cmd('report close 9', 'no report #9')
    cmd('reports', 'reports: 0 open')
    cmd('reports all', 'closed by boss')

    # somebody who left, by somebody who hasn't reported yet
    carol = Key()
    c = Player('Carol B', carol)
    c.stop()
    check(until(lambda: api('/api/status')['players'] == 3), 'carol leaves')
    s.say('/report carol rammed and left')
    check(s.got('Your report about Carol B was sent') and api('/api/reports')[0]['who'] == carol.id, 'somebody who left can be reported')

    # mod log
    cmd(f'mute {b.id} 5', 'muted bob')
    api('/api/cmd', line=f'unmute {bob.id}')
    cmd(f'allow {bob.id} bobby', 'allowlist: added')
    cmd(f'disallow {bob.id}', 'allowlist: removed')
    cmd(f'role set {b.id} mod', 'role Mod')
    cmd(f'role set {b.id} none', 'role removed')
    b.say('/kickme')
    check(until(lambda: "kicked player" in text()), 'a plugin kicks bob')
    api('/api/ban', key=bob.id, reason='ramming\tagain', duration='7d')
    api('/api/unban', ban=1)
    entries = [(e['action'], e['name'], e['who'], e['details'], e['by']) for e in reversed(api('/api/modlog'))]
    want = [('report closed', 'bob', bob.id, '#1 pushed me off the road, note: talked to him', f'boss ({boss.id})'),
            ('mute', 'bob', bob.id, '5 min', 'console'), ('unmute', 'bob', bob.id, '', 'admin page'),
            ('allow', 'bobby', bob.id, '', 'console'), ('disallow', 'bobby', bob.id, '', 'console'),
            ('role', 'bob', bob.id, 'is Mod', 'console'), ('role', 'bob', bob.id, 'lost Mod', 'console'),
            ('kick', 'bob', bob.id, 'asked for it', 'plugin mod'), ('ban', '', bob.id, '#1, for 7 d, ramming again', 'admin page'),
            ('unban', '', bob.id, '#1', 'admin page')]
    for i, entry in enumerate(want):
        check(i < len(entries) and entries[i] == entry, f'mod log: {entry[0]} by {entry[4]}' + ('' if i < len(entries) and entries[i] == entry else f', got {entries[i:i + 1]}'))
    check(len(entries) == len(want), f'nothing else in it ({len(entries)})')
    out = cmd('modlog KICK', 'mod log: the newest 1')
    check('asked for it, by plugin mod' in out and 'ramming' not in out, 'modlog finds a word')
    cmd('modlog nosuch', "nothing about 'nosuch'")

    # restart
    before = api('/api/reports'), api('/api/modlog')
    srv.terminate()
    srv.wait()
    srv = start()
    check((api('/api/reports'), api('/api/modlog')) == before, 'reports and the mod log are the same after a restart')
    cmd('report 2', 'rammed and left')
finally:
    srv.terminate()
    srv.wait()
print(f'{fails} failures' + (f', see {tmp}' if fails else ''))
if not fails:
    shutil.rmtree(tmp, ignore_errors=True)
sys.exit(fails)
