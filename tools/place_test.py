#!/usr/bin/env python3
"""Offline test of onPropPlace and _prop_models.txt (docs/18 "Props", docs/07 "Model list"). Stdlib only. Starts its own
server with tools/plugin_tests/place_a and place_b (about 20 s).

  python -I tools/place_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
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

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43138
JOIN, WELCOME, KEEPALIVE, PROP_SET, CHAT_SEND = 1, 2, 5, 0x14, 0x60
ATTACHED = 1
HDR, PROP = struct.Struct('<HBBIHH'), struct.Struct('<I3d4fQQBB')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_place_')
for name in ('place_a', 'place_b'):
    shutil.copytree(os.path.join(TOOLS, 'plugin_tests', name), os.path.join(tmp, 'plugins', name))
log = os.path.join(tmp, 'server.log')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


class Player:
    def __init__(self, name, nonce):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.02)
        self.key, self.id, self.seq, self.alive, self.got = Key(), 0, 0, 0, []
        self.send(JOIN, struct.pack('<IHB', nonce, 1, len(name)) + name.encode())
        self.pump(lambda: self.id, 4)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def pump(self, until, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            for p in players + [self]:
                if p.id and time.monotonic() - p.alive > 1:
                    p.alive = time.monotonic()
                    p.send(KEEPALIVE)
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            typ, body = HDR.unpack_from(d)[2], d[HDR.size:]
            if typ == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            else:
                self.got.append((typ, body))
        return until()

    def place(self, model, pid=0, x=100.0, attach=b''):
        """Sends a prop and returns what the server logged about it."""
        at = len(text())
        self.before = {int(n) for n in re.findall(r'prop (\d+) created', text())} - {pid}
        self.got.clear()
        path = f'/model/{model}.pmd'.encode()
        self.send(PROP_SET, PROP.pack(pid, x, 0, 50, 1, 0, 0, 0, 0, 0, ATTACHED if attach else 0, len(path)) + path + attach)
        self.pump(lambda: re.search(r'(prop \d+ (created|moved) by|prop refused|removed \()', text()[at:]), 3)
        if re.search(r'prop \d+ (created|moved) by', text()[at:]):
            self.pump(self.props, 2)  # a busy PC can take longer than the rest below
        self.pump(lambda: False, 0.15)
        return text()[at:]

    def props(self):
        """The PROP_SETs since the last place(), without the older props the server sends again every 5 s: (id, x, path, flags, q)."""
        out = []
        for typ, body in self.got:
            if typ == PROP_SET:
                f = PROP.unpack_from(body)
                if f[0] in self.before:
                    continue
                out.append((f[0], f[1], body[PROP.size:PROP.size + f[11]].decode(), f[10], f[4:8]))
        return out

    def heard(self, words):
        return any(words.encode() in body for _, body in self.got)


def cmd(line, answer):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write(line + '\n')
    ann.pump(lambda: answer in text()[at:], 3)
    check(answer in text()[at:], f'{line}: {answer}')


def models(lines, answer):
    at = len(text())
    with open(os.path.join(tmp, '_prop_models.txt'), 'w', encoding='utf-8') as f:
        f.write(lines)
    ann.pump(lambda: answer in text()[at:], 7)
    check(answer in text()[at:], f'the model list is read while the server runs: {answer}')


players = []
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                            '--cmd', os.path.join(tmp, 'cmd.txt'), '--prop-roles', 'all'], stdout=out, stderr=out)
try:
    time.sleep(0.7)
    ann = Player('ann', 1)
    players.append(ann)
    check(ann.id, 'a player is in')

    said = ann.place('free')
    check('ann wants free id nil at 100 heading 0 light default on nil nil' in said, 'the handler gets the player and the prop')
    check(len(ann.props()) == 1, 'nothing returned: placed')
    first = ann.props()[0][0] if ann.props() else 0
    ann.place('yes')
    check(len(ann.props()) == 1, 'true: placed')
    said = ann.place('no')
    check('prop refused' in said and not ann.props(), 'false: refused')
    check('second' not in said, "the next plugin isn't asked about a refused one")
    ann.place('why')
    check(not ann.props() and ann.heard('Not in this city'), 'a reason: refused, and the player reads it')

    said = ann.place('edit')
    got = ann.props()
    check(len(got) == 1 and got[0][1] == 105, 'a table: placed where the plugin says')
    check(got and abs(got[0][4][0] - 0.7071) < 1e-3 and abs(got[0][4][2] - 0.7071) < 1e-3, 'and turned')
    check('second /model/edit.pmd at 105 solid true' in said, 'the next plugin sees the changes')
    ann.place('swap')
    check(ann.props() and ann.props()[0][2] == '/model/other.pmd', 'another model')
    ann.place('onto')
    check(ann.props() and ann.props()[0][3] & ATTACHED, 'attached to their truck')

    said = ann.place('free', first, 200)
    check(f'wants free id {first} at 200' in said and ann.props()[0][:2] == (first, 200), 'moving one asks too, with its id')
    said = ann.place('no', first, 300)
    check(ann.props() and ann.props()[0][:3] == (first, 200, '/model/free.pmd'), 'a refused move goes back on their side')
    said = ann.place('free', 9999)
    check('wants' not in said, "a prop that isn't there: nobody is asked")
    said = ann.place('free', attach=struct.pack('<HBB3f4f', ann.id, 3, 0, 0, 1, 2, 1, 0, 0, 0))
    check(f'on {ann.id} trailer' in said and ann.props()[0][3] & ATTACHED, 'an attached one says to whom and where')

    said = ann.place('spawn')
    check(len([p for p in ann.props() if p[2] == '/model/spawn.pmd']) == 1, 'a handler can place props of its own')

    said = ann.place('error')
    check('broken on purpose' in said and not ann.props(), 'an error refuses it')
    said = ann.place('bad_type')
    check('x must be a number' in said and not ann.props(), 'a wrong type refuses it')
    cmd('plugin reload place_a', 'loaded place_a')
    said = ann.place('bad_model')
    check('must be a game path' in said and not ann.props(), 'a bad model refuses it')
    t = time.monotonic()
    said = ann.place('forever')
    check('place_a] error' in said and not ann.props() and time.monotonic() - t < 2, "a table that never ends is stopped")
    said = ann.place('bad_number')
    check('not a number' in said and 'disabled: 3 errors' in said and not ann.props(), 'the third error stops the plugin, that prop is refused')
    ann.place('no')
    check(len(ann.props()) == 1, 'without the plugin the prop is fine')

    models('# signs\n/model/sign/*\n/model/Cone.pmd  # one\nmodel/bad\n/mo*del\n', 'players can place 2')
    check(len(re.findall(r'line \d+ ignored', text())) == 2, 'the two bad lines are named')
    ann.place('sign/stop')
    check(len(ann.props()) == 1, 'a listed folder: placed')
    ann.place('cone')
    check(len(ann.props()) == 1, 'a listed model: placed, capitals or not')
    said = ann.place('truck')
    check('prop refused' in said and ann.heard("doesn't allow that model") and 'second' not in said, 'any other: refused, with a line in chat')
    for sneaky in ('sign/../truck', 'sign//truck', 'cone.pmd/x'):
        ann.place(sneaky)
        check(not ann.props(), f'{sneaky} is refused')
    ann.place('free', first, 400)
    check(ann.props() and ann.props()[0][1] == 400, 'one that was there before can still be moved')
    ann.place('truck', first, 400)
    check(ann.props() and ann.props()[0][2] == '/model/free.pmd', "but not turned into a model that isn't listed")
    cmd('plugin reload place_a', 'loaded place_a')
    for cid, (model, want) in enumerate((('/model/cone.pmd', 'true'), ('/model/truck.pmd', 'false')), 1):
        line = f'/allowed {model}'.encode()
        ann.send(CHAT_SEND, struct.pack('<IB', cid, len(line)) + line)
        ann.pump(lambda: f'{model} allowed {want}' in text(), 2)
        check(f'{model} allowed {want}' in text(), f'ot.props.allowed says {want} for {model}')
    models('/*\n', 'players can place 1')
    said = ann.place('kick')
    check('prop refused' not in said and not re.search(r'created by player', said) and srv.poll() is None, 'kicked while placing: no prop')
    players.clear()
    bob = Player('bob', 2)
    check(bob.id and srv.poll() is None, 'the server is still fine')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('log:', log)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
