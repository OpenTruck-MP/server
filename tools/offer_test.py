#!/usr/bin/env python3
"""Offline test of p:offerJob, a job for one player (docs/11 "Server jobs"). Stdlib only, starts its own server (about 40 s, a job is
sent again every 10 s and that has to stay with its player too).

  python tools/offer_test.py [path to opentruck_server.exe]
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
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43178, 43179
JOIN, WELCOME, LEAVE, KEEPALIVE, JOB_POST, JOB_REMOVE, CHAT_SEND = 1, 2, 4, 5, 0x30, 0x31, 0x60
HDR, JOB = struct.Struct('<HBBIHH'), struct.Struct('<I5QHB')
fails, cid = 0, 0
tmp = tempfile.mkdtemp(prefix='ot_offer_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'offer'), os.path.join(tmp, 'plugins', 'offer'))
cmd, log = os.path.join(tmp, 'cmd.txt'), os.path.join(tmp, 'server.log')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def cargo_name(token):  # 1 + 0-9, a-z, _ in base 38, the first letter lowest
    out = ''
    while token:
        token, digit = divmod(token, 38)
        out += '?0123456789abcdefghijklmnopqrstuvwxyz_'[digit]
    return out


class Player:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.id, self.seq, self.alive, self.jobs, self.removed = name, 0, 0, 0, [], []
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)
        run(0.4)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def step(self):
        if self.id and time.monotonic() - self.alive > 1:
            self.alive = time.monotonic()
            self.send(KEEPALIVE)
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                return
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == JOB_POST:
                self.jobs.append(cargo_name(JOB.unpack_from(d, HDR.size)[5]))
            elif d[3] == JOB_REMOVE:
                self.removed.append(struct.unpack_from('<I', d, HDR.size)[0])

    def chat(self, text):
        """Sends a command, returns what the plugin logged for it."""
        global cid
        cid += 1
        before = len(logged())
        self.send(CHAT_SEND, struct.pack('<IB', cid, len(text)) + text.encode())
        run(1.6)  # one line per 1.5 s
        return logged()[before:]


def logged():
    with open(log, encoding='utf-8', errors='replace') as f:
        return [x.split('[offer] ', 1)[1].strip() for x in f if '[offer] ' in x]


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.02)


players = []
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test', '--auth', 'optional',
                            '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=subprocess.STDOUT)
try:
    time.sleep(0.7)
    ann, bo = Player('ann'), Player('bo')
    check(ann.chat('/offer apples') == ['offer true nil'] and ann.jobs[:1] == ['apples'], 'the player gets the offer', ann.jobs)
    ann.chat('/all milk')
    check('milk' in ann.jobs and bo.jobs[:1] == ['milk'], 'a normal job still goes to everyone', bo.jobs)
    check(ann.chat('/jobs') == ['jobs apples:ann milk:-'], 'ot.jobs.list says who it is for')
    ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/jobs', headers={'Authorization': 'Bearer test'})
    check([j['only_for'] for j in json.load(urllib.request.urlopen(ask, timeout=3))] == ['ann', ''], 'and the admin page')
    cy = Player('cy')
    ann.jobs, bo.jobs = [], []
    run(10.5)
    check('apples' in ann.jobs and 'milk' in ann.jobs, 'sent again every 10 s', ann.jobs)
    check('apples' not in bo.jobs + cy.jobs and 'milk' in bo.jobs and 'milk' in cy.jobs, 'but never to the others, nor to who joins later', bo.jobs + cy.jobs)
    check(ann.chat('/drop apples') == ['drop true'] and len(ann.removed) == 1 and not bo.removed, 'removed: only they hear it', (ann.removed, bo.removed))
    check(ann.chat('/many') == ['many 10 they have 10 offers already, remove one first'], '10 at a time')
    check(bo.chat('/offer cheese') == ['offer true nil'], 'someone else still can')
    got = ann.chat('/bad')
    check(got and got[0].startswith('bad false') and 'offerJob: srcCity must be a name' in got[0], 'a missing field is an error', got)
    bo.send(LEAVE)
    players.remove(bo)
    run(0.3)
    check('cheese' not in ''.join(ann.chat('/jobs')), 'leaving takes the offer with it')
    check(ann.chat('/gone') == ['gone nil they are gone'], 'nobody to give it to')
    with open(cmd, 'w') as f:
        f.write('plugin unload offer\njob list\n')
    run(1.2)
    with open(log, encoding='utf-8') as f:
        check('jobs: 0\n' in f.read().rsplit('cmd: job list', 1)[-1].split(' ', 1)[-1] + '\n', 'unloading the plugin takes them all back')
    check(not os.path.exists(os.path.join(tmp, '_jobs.txt')), 'none of them is saved')
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
    if fails:
        with open(log, encoding='utf-8', errors='replace') as f:
            print(f.read()[-4000:])
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
