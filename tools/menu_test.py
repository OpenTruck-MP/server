#!/usr/bin/env python3
"""Offline test of plugins' F2 pages (ot.menu, docs/18 "Menus", src/plugins/api_menu.cpp): what a client gets, and that only what the
page allows reaches the plugin. Stdlib only, starts its own server (about 35 s).

  python -I tools/menu_test.py [server exe]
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
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43340
JOIN, WELCOME, STATE, CHAT_SEND, MENU_MSG, MENU_ACK, MENU_HELLO = 1, 2, 0x10, 0x60, 0x88, 0x89, 0x8a
SHOW, HIDE, OPEN, EVENT = 1, 2, 3, 4
TEXT, BUTTON, INPUT, NUMBER, SELECT, TOGGLE, LIST, LINE = range(8)
HDR, STATE_B, PART = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI'), struct.Struct('<HHB')
fails, players = 0, []
tmp = tempfile.mkdtemp(prefix='ot_menu_')
cmd, log = (os.path.join(tmp, name) for name in ('cmd.txt', 'server.log'))
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'menu'), os.path.join(tmp, 'plugins', 'menu'))


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def s(text):
    b = text if isinstance(text, bytes) else text.encode()
    return struct.pack('<H', len(b)) + b


class Reader:
    def __init__(self, data):
        self.d, self.at = data, 0

    def num(self, fmt):
        v = struct.unpack_from('<' + fmt, self.d, self.at)[0]
        self.at += struct.calcsize('<' + fmt)
        return v

    def text(self):
        size = self.num('H')
        self.at += size
        assert self.at <= len(self.d)
        return self.d[self.at - size:self.at].decode()


def read_page(r):
    page = {'title': r.text(), 'reset': r.num('B'), 'items': []}
    for _ in range(r.num('H')):
        i = {'type': r.num('B'), 'flags': r.num('B'), 'style': r.num('B'), 'id': r.text(), 'text': r.text()}
        if i['type'] in (INPUT, SELECT):
            i['value'] = r.text()
        if i['type'] in (INPUT, SELECT, LIST):
            i['hint'] = r.text()
        if i['type'] == INPUT:
            i['max'] = r.num('H')
        if i['type'] in (NUMBER, TOGGLE):
            i['value'] = r.num('d')
        if i['type'] == NUMBER:
            i['range'] = r.num('d'), r.num('d'), r.num('d')
        if i['type'] in (SELECT, LIST):
            i['options'] = [(r.text(), r.text()) + ((r.text(), r.text(), r.num('B')) if i['type'] == LIST else ()) for _ in range(r.num('H'))]
        page['items'].append(i)
    assert r.at == len(r.d)
    return page


def event(item, row='', fields=(), kind=0):
    return struct.pack('<BIB', EVENT, 1, kind) + s(item) + s(row) + struct.pack('<H', len(fields)) + b''.join(s(k) + s(t) + struct.pack('<d', n) for k, t, n in fields)


class Player:
    def __init__(self, name, loss=0.0, menus=True):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.loss, self.menus, self.id, self.seq, self.cid, self.features = name, loss, menus, 0, 0, random.getrandbits(31), 0
        self.session, self.epoch, self.hello_at, self.pages, self.log, self.sizes = random.getrandbits(32) | 1, 0, 0, {}, [], []
        self.new_session()
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)

    def new_session(self):
        self.session, self.stream, self.mid, self.out = random.getrandbits(32) | 1, random.getrandbits(32) | 1, 0, {}
        self.in_stream, self.in_next, self.held, self.part, self.message, self.pages, self.hello_ok = 0, 1, {}, [], 0, {}, False

    def send(self, typ, body=b''):
        self.seq += 1
        if typ != JOIN and random.random() < self.loss:
            return
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def say(self, text):
        now = time.monotonic()
        self.lines = [at for at in getattr(self, 'lines', []) if at > now - 7.5]
        if len(self.lines) >= 4:  # the server's limit for chat
            run(self.lines[0] + 7.6 - now)
        self.lines.append(time.monotonic())
        self.cid += 1
        loss, self.loss = self.loss, 0
        self.send(CHAT_SEND, struct.pack('<IB', self.cid, len(text)) + text.encode())
        self.loss = loss

    def value(self, value, plugin=b'menu'):  # a raw link value, sent until acked
        self.mid += 1
        self.out[self.mid] = bytes([len(plugin)]) + plugin + struct.pack('<IIH', self.stream, self.mid, len(value)) + value

    def press(self, *args, **more):
        data = event(*args, **more)
        parts = [data[i:i + 900] for i in range(0, len(data), 900)]
        for i, part in enumerate(parts):
            self.value(PART.pack(self.message, i, i == len(parts) - 1) + part)
        self.message += 1

    def take(self, value):  # in order
        message, index, last = PART.unpack_from(value)
        if index == 0:
            self.part = []
        if index != len(self.part):
            return
        self.part.append(value[PART.size:])
        if not last:
            return
        r = Reader(b''.join(self.part))
        what, epoch = r.num('B'), r.num('I')
        if epoch != self.epoch:
            self.epoch, self.pages = epoch, {}
        if what == SHOW:
            r.num('I')
            self.pages['menu'] = read_page(r)
        elif what == HIDE:
            self.pages.pop('menu', None)
        self.log.append((what, self.pages.get('menu', {}).get('title')))

    def step(self):
        now = time.monotonic()
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            typ, body = d[3], d[HDR.size:]
            if typ == WELCOME:
                self.id, self.features = HDR.unpack_from(d)[4], struct.unpack_from('<I', body, 5)[0]
            if random.random() < self.loss:
                continue
            if typ == MENU_HELLO:
                session, epoch = struct.unpack('<II', body)
                self.hello_ok |= session == self.session
                if epoch != self.epoch:
                    self.epoch, self.pages = epoch, {}
            elif typ == MENU_MSG:
                self.sizes.append(len(d))
                at = 1 + body[0]
                stream, mid, size = struct.unpack_from('<IIH', body, at)
                self.send(MENU_ACK, body[:at + 8])
                if stream != self.in_stream:
                    self.in_stream, self.in_next, self.held = stream, 1, {}
                if mid >= self.in_next:
                    self.held[mid] = body[at + 10:]
                while self.in_next in self.held:
                    self.take(self.held.pop(self.in_next))
                    self.in_next += 1
            elif typ == MENU_ACK:
                self.out.pop(struct.unpack_from('<I', body, 1 + body[0] + 4)[0], None)
        if not self.id:
            return
        self.send(STATE, STATE_B.pack(int(now * 1000) & 0xffffffff, 0, 10, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))
        if now < self.hello_at:
            return
        self.hello_at = now + 0.25
        if self.menus:
            self.send(MENU_HELLO, struct.pack('<I', self.session))
        for body in list(self.out.values())[:8]:
            self.send(MENU_MSG, body)


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.03)


def until(what, secs=6):
    end = time.monotonic() + secs
    while time.monotonic() < end and not what():
        run(0.1)
    return what()


def console(line):
    with open(cmd + '.new', 'w', encoding='utf-8') as f:
        f.write(line + '\n')
    os.replace(cmd + '.new', cmd)
    run(1.5)


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def events():
    return re.findall(r'event \d+ (.*)', text())


out = open(log, 'w')
srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--auth', 'optional', '--public-map', 'off',
                        '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=subprocess.STDOUT)
try:
    time.sleep(0.7)
    ann = Player('ann')
    run(1)
    check(ann.features & 64 and ann.hello_ok, 'the server says it has menus and answers the hello', ann.features)
    ann.say('/page form')
    until(lambda: 'menu' in ann.pages)
    page = ann.pages.get('menu')
    items = {i['id']: i for i in page['items']} if page else {}
    check(page and page['title'] == 'Form é' and [i['type'] for i in page['items']] == [TEXT, INPUT, NUMBER, TOGGLE, SELECT, LINE, BUTTON, BUTTON, LIST], 'a page with everything on it', page)
    check(items['note']['value'] == 'hi' and items['note']['max'] == 10 and items['pay']['range'] == (0, 500, 50) and items['fast']['value'] == 1
          and items['city']['options'] == [('tucson', 'tucson'), ('la', 'Los Angeles')] and items['off']['flags'] == 6 and items['send']['style'] == 6
          and items['drivers']['options'][0] == ('1', 'ann', 'near', 'Pick', 0), 'with what the plugin put in', items)
    check('menus true' in text(), 'p.hasMenus')

    ann.press('send', fields=[('note', 'héllo', 0), ('pay', '', 250), ('fast', '', 0), ('city', 'la', 0)])
    until(lambda: events())
    check(events() == ['ann click send row nil [city=la:string fast=false:boolean note=héllo:string pay=250:number]'], 'a button, with every field', events())
    ann.press('send', fields=[('note', 'x' * 11, 0), ('pay', '', 9999), ('city', 'moon', 0), ('extra', 'x', 1), ('fast', '', 7)])
    until(lambda: len(events()) > 1)
    check(events()[1:] == ['ann click send row nil [fast=true:boolean note=hi:string pay=500:number]'], "values that the page doesn't allow don't get through", events()[1:])
    ann.press('send')
    ann.press('drivers', '1')
    ann.press('city', fields=[('city', 'tucson', 0)], kind=1)
    until(lambda: len(events()) > 4)
    check([e.split(' [')[0] for e in events()[2:]] == ['ann click send row nil', 'ann click drivers row 1', 'ann change city row nil'] and 'note=hi' in events()[2],
          'nothing typed, a row, a live field', events()[2:])

    before = len(events())
    for args, more in ((('off',), {}), (('nope',), {}), (('drivers', '2'), {}), (('drivers', '3'), {}), (('drivers', '9'), {}), (('drivers',), {}), (('note',), {}),
                       (('note',), {'kind': 1}), (('send',), {'kind': 1}), (('send',), {'kind': 5})):
        ann.press(*args, **more)
        run(0.1)
    ann.press('send', fields=[('pay', '', float('nan'))])
    ann.press('send', fields=[('note', b'\xff', 0)])
    ann.press('send', fields=[('note', 'x', 0)] * 101)
    for junk in (b'', b'\x00', PART.pack(900, 0, 1), PART.pack(901, 0, 1) + b'\x04', PART.pack(902, 0, 1) + b'\x01' * 40, PART.pack(903, 5, 1) + b'x',
                 PART.pack(904, 0, 1) + struct.pack('<BIB', EVENT, 1, 0) + b'\xff\xff'):
        ann.value(junk)
    until(lambda: not ann.out)
    check(not ann.out and len(events()) == before, "buttons that are off, missing or made up, and broken messages, don't reach the plugin", events()[before:])
    for body in (b'', b'\x04menu', b'\x01?' + b'\0' * 20, b'\xff' * 60, b'\x04menu' + struct.pack('<IIH', 1, 1, 2000) + b'x' * 50, b'\x05other' + struct.pack('<IIH', 1, 1, 1) + b'x'):
        for typ in (MENU_MSG, MENU_ACK, MENU_HELLO):
            ann.send(typ, body if typ != MENU_HELLO else body[:3])
    ann.press('send')
    until(lambda: len(events()) > before)
    check(len(events()) == before + 1, 'and it still works after those', len(events()) - before)

    ann.say('/page wrong')
    until(lambda: 'caught' in text())
    check(re.search(r'caught (\d+) of \1\b', text()), "a plugin's mistakes are errors", re.findall(r'wrong .*', text()))
    check('item 3' not in text() and 'menu: item 1: needs an id' in text(), 'that say what is wrong', re.findall(r'wrong .*', text()))
    ann.say('/page huge')
    until(lambda: 'huge ' in text())
    check('huge false' in text(), 'a page that is too big')
    check(ann.pages['menu']['title'] == 'Form é', 'and the old page is still there')

    ann.log.clear()
    ann.say('/page count')
    until(lambda: ann.pages['menu']['title'] == 'Count' and ann.pages['menu']['items'][0]['text'].startswith('200.'))
    check(ann.pages['menu']['items'][0]['text'].startswith('200.') and len(ann.log) < 20, '200 pages in a row: the last one counts, not all are sent', len(ann.log))

    ann.say('/page open')
    check(until(lambda: ann.log[-1][0] == OPEN) and 'open true' in text(), 'open')
    ann.say('/page hide')
    check(until(lambda: 'menu' not in ann.pages), 'hide')
    ann.press('send')
    run(0.5)
    check(len(events()) == before + 1, 'nothing can be pressed on a hidden page')

    ann.say('/page staff')
    until(lambda: 'show staff' in text())
    check('menu' not in ann.pages and 'show staff true' in text(), "a page for a permission they don't have stays away")
    console('role allow member menu.staff')
    check(until(lambda: 'menu' in ann.pages), 'and comes when they get it')
    ann.press('go')
    check(until(lambda: len(events()) == before + 2), 'then it works')
    console('role disallow member menu.staff')
    check(until(lambda: 'menu' not in ann.pages), 'and it goes again')

    lossy, old = Player('lossy', 0.3), Player('old', menus=False)
    run(1)
    lossy.say('/page big')
    old.say('/page big')
    check(until(lambda: 'menu' in lossy.pages, 12) and len(lossy.pages['menu']['items'][0]['options']) == 270, '270 cities with a third of the packets lost')
    check(max(lossy.sizes) <= 1180, 'no packet is too big', max(lossy.sizes))
    check(not old.log and not old.sizes, 'an older client gets nothing')
    for i in range(5):
        lossy.press('city', kind=1)
    until(lambda: not lossy.out)
    lossy.say('/page form')
    until(lambda: lossy.pages['menu']['title'] == 'Form é', 12)
    now = len(events())
    for i in range(10):
        lossy.press('send', fields=[('pay', '', i)])
    until(lambda: not lossy.out, 15)
    check([re.search(r'pay=(\d+)', e)[1] for e in events()[now:]] == [str(i) for i in range(10)], 'ten presses: each once and in order', events()[now:])
    lossy.loss = 0
    lossy.new_session()
    check(until(lambda: 'menu' in lossy.pages), 'their mod starts again: they get the page again')
    lossy.press('send')
    check(until(lambda: len(events()) == now + 11), 'and it works')
    run(2.5)
    now = len(events())
    for i in range(150):
        lossy.press('send')
    until(lambda: not lossy.out, 15)
    run(0.3)
    check(20 <= len(events()) - now <= 90, '150 presses at once: most are dropped', len(events()) - now)
    run(1)
    lossy.press('send', fields=[('pay', '', 77)])
    check(until(lambda: 'pay=77' in events()[-1]), 'and a second later it works again')
    console('plugin unload menu')
    check(until(lambda: 'menu' not in lossy.pages), 'the plugin unloads: its page goes')
    check('error' not in text().lower().replace('errors', ''), 'no errors in the log', re.findall(r'(?i).*error.*', text())[:5])
finally:
    srv.kill()
    srv.wait()
    out.close()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
