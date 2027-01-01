#!/usr/bin/env python3
"""Offline test of job reports, the server's pay for jobs, p:setGps (docs/11 "Job reports") and the dispatcher plugin
(../plugins/dispatcher, left out when that repo isn't next to this one). Stdlib only, starts a server for each of the two parts,
both at once (about 45 s).

  python -I tools/jobs_test.py [server exe] [jobs|dispatcher]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
import re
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
from otmenu import PART as MENU_PART, SELECT, SHOW, Reader, event, read_page  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
dispatcher = os.path.join(os.path.dirname(os.path.dirname(TOOLS)), 'plugins', 'dispatcher')
if len(sys.argv) < 3:
    parts = [subprocess.Popen([sys.executable, '-I', __file__, EXE, part]) for part in ('jobs', 'dispatcher') if part == 'jobs' or os.path.isdir(dispatcher)]
    sys.exit(sum(part.wait() for part in parts))
PART = sys.argv[2]
PORT = 43211 if PART == 'jobs' else 43212
JOIN, WELCOME, LEAVE, STATE, SERVER_TEXT, CHAT_SEND, CHAT_MSG = 1, 2, 4, 0x10, 0x18, 0x60, 0x61
JOB_POST, JOB_REMOVE, JOB_REPORT, JOB_REPORT_ACK, GPS_SET = 0x30, 0x31, 0x33, 0x34, 0x35
MENU_MSG, MENU_ACK, MENU_HELLO = 0x88, 0x89, 0x8a
NONE, ACTIVE, DELIVERED, CANCELLED = range(4)
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
JOB, REPORT = struct.Struct('<I5QHBI'), struct.Struct('<IB5QfqfB')
SF, LA = (-114772, -8410), (-103846, 19815)
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_jobs_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'jobs'), os.path.join(tmp, 'plugins', 'jobs'))
if PART == 'dispatcher':
    shutil.copytree(dispatcher, os.path.join(tmp, 'plugins', 'dispatcher'))
    os.makedirs(os.path.join(tmp, 'plugin_settings'))
    with open(os.path.join(tmp, 'plugin_settings', 'dispatcher.toml'), 'w') as f:
        f.write('enabled = true\nonly_dispatched = true\ndlc = true\n')
log = os.path.join(tmp, 'server.log')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', f'{PART}:', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def token(name):
    return sum(('0123456789abcdefghijklmnopqrstuvwxyz_'.index(c) + 1) * 38 ** i for i, c in enumerate(name))


def place(job):  # where a JOB_POST goes to
    with open(os.path.join(os.path.dirname(EXE), 'companies.txt'), encoding='utf-8') as f:
        for words in map(str.split, f):
            if words[:1] == ['at'] and (token(words[1]), token(words[2])) == job[3:5]:
                return float(words[3]), float(words[5])


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, name, at, key=None):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.key, self.at, self.id, self.seq, self.cid = name, key or Key(), at, 0, 0, 0
        self.report_seq, self.sent_at = int(time.time()) * 4 & 0xffffffff, 0
        self.said, self.jobs, self.removed, self.acks, self.gps, self.rules, self.features = [], {}, [], [], [], {}, 0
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
                self.id, self.features = HDR.unpack_from(d)[4], struct.unpack_from('<I', body, 5)[0]
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == SERVER_TEXT:
                self.said.append(body[1:1 + body[0]].decode())
            elif typ == CHAT_MSG:
                _, _, _, _, _, name, role, size = struct.unpack_from('<IBHIIBBB', body)
                self.said.append(body[18 + name + role:18 + name + role + size].decode())
            elif typ == JOB_POST:
                job = JOB.unpack_from(body)
                self.jobs[job[0]] = job
            elif typ == JOB_REMOVE:
                self.removed.append(struct.unpack_from('<I', body)[0])
            elif typ == JOB_REPORT_ACK:
                self.acks.append(struct.unpack_from('<I', body)[0])
            elif typ == 0x77:  # RULES
                self.rules = dict(struct.unpack_from('<BH', body, 1 + 3 * i) for i in range(body[0]))
            elif typ == MENU_MSG:
                self.menu(body)
            elif typ == GPS_SET:
                self.gps.append(struct.unpack_from('<IBdd', body))
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, self.at[0], 5, self.at[1], 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))

    def hello(self):  # this client shows pages of plugins
        self.page, self.parts, self.in_next, self.mid, self.stream = None, [], 1, 0, random.getrandbits(32) | 1
        self.send(MENU_HELLO, struct.pack('<I', random.getrandbits(32) | 1))
        run(0.5)

    def menu(self, body):
        at = 1 + body[0]
        mid = struct.unpack_from('<I', body, at + 4)[0]
        self.send(MENU_ACK, body[:at + 8])
        if mid != self.in_next:  # comes again
            return
        self.in_next += 1
        value = body[at + 10:]
        self.parts.append(value[MENU_PART.size:])
        if MENU_PART.unpack_from(value)[2]:
            r = Reader(b''.join(self.parts))
            self.parts = []
            if r.num('B') == SHOW:
                r.num('Q')
                self.page = read_page(r)

    def item(self, name):
        return next((i for i in self.page['items'] if i['id'] == name), None)

    def texts(self):
        return ' / '.join(i['text'] for i in self.page['items'])

    def press(self, name, row='', **values):
        fields = [(k, v, 0) if isinstance(v, str) else (k, '', v) for k, v in values.items()]
        self.mid += 1
        data = MENU_PART.pack(self.mid, 0, 1) + event(name, row, fields)
        self.send(MENU_MSG, b'\x0adispatcher' + struct.pack('<IIH', self.stream, self.mid, len(data)) + data)
        run(0.5)

    def chat(self, line):
        """Sends a line, returns what this player heard after it."""
        run(max(0, self.sent_at + 1.55 - time.monotonic()))
        self.sent_at = time.monotonic()
        self.said.clear()
        self.cid += 1
        line += ' ' * self.cid  # the same line twice in a row is refused
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(line)) + line.encode())
        run(0.3)
        return ' / '.join(dict.fromkeys(self.said))

    def report(self, kind, job=None, again=False, **other):
        """job = the five names, or a JOB_POST. Returns what the test plugin logged."""
        before = len(logged())
        self.report_seq += not again
        names = [0] * 5 if job is None else [n if isinstance(n, int) else token(n) for n in (job[1:6] if len(job) > 5 else job)]
        self.send(JOB_REPORT, REPORT.pack(self.report_seq, kind, *names, other.get('km', 600), other.get('money', 7000), other.get('damage', 0), 1))
        run(0.3)
        return logged()[before:]

    def leave(self):
        self.send(LEAVE)
        players.remove(self)
        run(0.3)


def logged():
    return [line.split('[jobs] ', 1)[1].strip() for line in text().splitlines() if '[jobs] ' in line]


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in list(players):
            p.step()
        time.sleep(0.03)


def console(line):
    with open(os.path.join(tmp, 'cmd.new'), 'w') as f:
        f.write(line + '\n')
    os.replace(os.path.join(tmp, 'cmd.new'), os.path.join(tmp, 'cmd.txt'))
    run(0.7)


with open(log, 'w') as out:
    server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'optional', '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'),
                               '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.8)
    ann, bob = Player('Ann', SF), Player('Bob', SF)
    check(ann.features & 32, 'the server says it takes reports')
    if PART == 'jobs':
        own = ('sf_port', 'san_francisc', 'port_la', 'los_angeles', 'apples')
        ann.chat('/state')
        check(logged()[-1] == 'state job=- known=false money=0', 'nothing known before the first report', logged())
        check(ann.report(ACTIVE, own) == [] and ann.acks, 'the job they joined with is no start')
        ann.chat('/state')
        check(logged()[-1] == 'state job=apples known=true money=0', 'but p.job has it', logged())
        ann.report(NONE)
        check(ann.report(ACTIVE, own) == [], 'the same job after loading a save: no start')
        got = ann.report(DELIVERED, own)
        check(got == ['deliver Ann apples id=false pay=0 paid=0 checked=false now=false'], 'delivered without driving there', got)
        got = ann.report(ACTIVE, own)
        check(got == ['start Ann apples id=false pay=0 paid=0 checked=false now=true'], 'the next one is a start', got)
        check(ann.report(ACTIVE, own, again=True) == [] and len(ann.acks) == 6, 'a repeat is only answered', ann.acks)
        got = ann.report(CANCELLED, own, money=500)
        check(got == ['cancel Ann apples id=false pay=0 paid=0 checked=false now=false'], 'cancelled', got)
        before = len(ann.acks)
        ann.report(ACTIVE, own, km=float('nan')), ann.report(9, own), ann.report(ACTIVE, (*own[:4], 0)), ann.report(DELIVERED, own, damage=7)
        check(len(ann.acks) == before, 'nonsense is ignored')

        ann.chat('/nowhere')
        check(logged()[-1].startswith('nowhere false no pay possible'), 'no pay for a place the server cannot check', logged())
        ann.chat('/post 500')
        job = next(iter(ann.jobs.values()), None)
        check(job and job[8] == 500 and bob.jobs, 'a job with pay goes to everyone', ann.jobs)
        got = ann.report(ACTIVE, job)
        check(got == ['start Ann cans id=true pay=500 paid=0 checked=false now=true'], 'taken: the server knows which one', got)
        run(0.7)
        got = ann.report(DELIVERED, job)
        check(got == ['deliver Ann cans id=true pay=500 paid=0 checked=false now=false'], 'no pay at the start', got)
        bob.report(NONE)
        bob.report(ACTIVE, job)
        run(0.7)
        key = bob.key
        bob.leave()
        bob = Player('Bob', LA, key)
        check(bob.report(ACTIVE, job) == [], 'back in the middle of it')
        got = bob.report(DELIVERED, job, damage=0.1)
        check(got == ['deliver Bob cans id=true pay=500 paid=500 checked=true now=false'], 'delivered and paid', got)
        bob.jobs.clear()
        bob.at = SF
        bob.report(ACTIVE, job)
        run(0.7)
        bob.at = LA
        run(0.2)
        got = bob.report(DELIVERED, job)
        check(got == ['deliver Bob cans id=false pay=0 paid=0 checked=true now=false'], 'only paid once', got)
        bob.chat('/state')
        check(logged()[-1].endswith('money=500'), 'it is in the balance', logged()[-1])
        run(6)
        check(not bob.jobs, 'and not on offer to them again', bob.jobs)

    else:
        bob.report(NONE)
        check(bob.rules == {7: 0}, "only_dispatched hides the game's own jobs", bob.rules)
        check("for dispatchers" in ann.chat('/drivers'), 'dispatching needs the permission')
        for line in ('role define boss #3b82f6', 'role allow boss dispatcher.send', f'role set {ann.id} boss'):
            console(line)
        got = ann.chat('/drivers')
        check(f'Bob ({bob.id}) near' in got and 'free' in got, '/drivers', got)
        got = ann.chat('/loads Nowhere to Phoenix')
        check("don't know Nowhere" in got, 'a city that is not there', got)
        got = ann.chat('/loads San Francisco to Los Angeles')
        check('1. ' in got and 'in San Francisco to ' in got, '/loads', got)
        bob.said.clear()
        got = ann.chat(f'/dispatch {bob.id} 1 900')
        check('Sent to Bob' in got and 'pays 900' in got, '/dispatch', got)
        check(len(bob.jobs) == 1 and not ann.jobs, 'only the driver gets it', (bob.jobs, ann.jobs))
        check('New job' in ' '.join(bob.said) and len({g[0] for g in bob.gps}) == 1 and bob.gps[0][1] == 1, 'with a message and the GPS', (bob.said, bob.gps))
        job = list(bob.jobs.values())[0]
        ann.said.clear()
        bob.report(ACTIVE, job)
        check('Bob took' in ' '.join(ann.said), 'the dispatcher hears it was taken', ann.said)
        check('still on the last one' in ann.chat(f'/dispatch {bob.id} auto'), 'not two at once')
        run(0.7)
        bob.at = place(job)
        run(0.2)
        ann.said.clear()
        bob.report(DELIVERED, job, damage=0.05)
        check('Bob delivered' in ' '.join(ann.said) and '5% damage, paid 900' in ' '.join(ann.said), 'and that it arrived, with the pay', ann.said)
        bob.jobs.clear()
        check('a job comes soon' in bob.chat('/duty') and not bob.jobs, 'on duty: nothing automatic while a dispatcher is on')
        check('pays' in ann.chat('/dispatch bob auto') and len(bob.jobs) == 1, 'auto finds one near them', bob.jobs)
        bob.removed.clear()
        ann.chat(f'/dispatch {bob.id} off')
        check(len(bob.removed) == 1, 'off takes it back', bob.removed)
        bob.chat('/duty')
        ann.leave()
        bob.jobs.clear()
        bob.chat('/duty')
        check(len(bob.jobs) == 1, 'without a dispatcher the job comes by itself', bob.jobs)
        # the page in F2
        bob.leave()
        bob = Player('Bob', SF)
        bob.hello()
        run(5)
        check(bob.page and bob.item('duty') and not bob.item('send') and 'no job from the dispatcher' in bob.texts(), 'a driver sees their job and duty', bob.page)
        eve = Player('Eve', LA)
        eve.hello()
        console(f'role set {eve.id} boss')
        run(5.5)
        check(eve.item('from')['type'] == SELECT and len(eve.item('from')['options']) > 280 and len(eve.item('drivers')['options']) == 2, 'a dispatcher also the cities and drivers', eve.texts())
        check(eve.item('send')['flags'] and eve.item('auto')['flags'], 'nothing to send yet', eve.item('send'))
        bob.press('send')
        bob.press('auto')
        check(not bob.jobs, "a driver can't dispatch", bob.jobs)
        eve.press('find', **{'from': 'san_francisc', 'to': 'los_angeles'})
        rows = eve.item('loads')['options']
        check(rows and all('in San Francisco to' in row[1] for row in rows), 'finds loads', rows)
        eve.press('loads', '1')
        eve.press('drivers', str(bob.id))
        check(not eve.item('send')['flags'] & 2 and 'Driver: Bob' in eve.texts() and eve.item('off')['flags'] & 2, 'a load and a driver are picked', eve.texts())
        eve.press('send', own_pay=1.0, pay=1200.0)
        check(len(bob.jobs) == 1 and 'pays 1200' in eve.texts() and 'Pays 1200' in bob.texts() and bob.item('gps'), 'sent, both pages say so', (bob.jobs, eve.texts()))
        bob.gps.clear()
        bob.press('gps')
        check(bob.gps, 'GPS to the pickup again', bob.gps)
        bob.report(ACTIVE, list(bob.jobs.values())[0])
        run(5.5)
        check(not bob.item('gps') and 'to ' in next(row[2] for row in eve.item('drivers')['options'] if row[1] == 'Bob'), "on the road: no pickup any more", bob.texts())
        eve.press('auto')
        check('still on the last one' in eve.texts(), 'not a second one', eve.texts())
        bob.report(CANCELLED, list(bob.jobs.values())[0])
        bob.jobs.clear()
        eve.press('auto')
        check(len(bob.jobs) == 1 and not eve.item('off')['flags'] & 2, 'finds one near them', eve.texts())
        bob.removed.clear()
        eve.press('off')
        check(bob.removed and "doesn't have that job" in eve.texts() and 'no job from' in bob.texts(), 'and takes it back', eve.texts())
        bob.press('duty')
        check(bob.item('duty')['text'] == 'Go off duty', 'duty from the page', bob.item('duty'))
        console(f'role set {eve.id} none')
        run(5.5)
        check(eve.page and not eve.item('send') and eve.item('duty'), "without the role it's a driver's page", eve.texts())
    check('error' not in '\n'.join(line for line in text().splitlines() if 'plugin' in line.lower()), 'no plugin errors')
    check(server.poll() is None, 'server still running')
finally:
    server.kill()
    server.wait()
    if fails:
        print(text()[-5000:])
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{PART}: {fails} failures')
sys.exit(1 if fails else 0)
