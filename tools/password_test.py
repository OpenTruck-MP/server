#!/usr/bin/env python3
"""Offline test of the server password (docs/04 "Server password"). Stdlib only, except that the server program itself makes the
slow key (--password-key). Starts its own servers on 43140 and 43141 (about 10 s).

  python -I tools/password_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import hashlib
import os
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
PORT, OPEN_PORT = 43140, 43141
JOIN, WELCOME, REFUSE, KEEPALIVE, INFO_REQ, INFO, PROP_LIST = 1, 2, 3, 5, 8, 9, 0x16
RF_KICKED, RF_PASSWORD = 5, 7
HDR = struct.Struct('<HBBIHH')
PASSWORD = 'late Night haul #7'
fails, keys = 0, {}
tmp = tempfile.mkdtemp(prefix='ot_password_')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def slow_key(password, salt):
    if (password, salt) not in keys:
        keys[password, salt] = bytes.fromhex(subprocess.run([EXE, '--config', 'off', '--password-key', password, salt.hex()], capture_output=True, text=True).stdout)
    return keys[password, salt]


class Peer:
    def __init__(self, name, port=PORT, ip='127.0.0.1', key=None, nonce=None):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.bind((ip, 0))
        self.s.settimeout(0.02)
        self.to, self.name, self.key = ('127.0.0.1', port), name.encode(), key or Key()
        self.nonce = nonce or int.from_bytes(os.urandom(4), 'little') | 1
        self.id, self.seq, self.challenge, self.refused, self.inside, self.info = 0, 0, None, None, False, None

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, self.to)

    def pump(self, until, seconds=2):
        end = time.monotonic() + seconds
        while time.monotonic() < end and not until():
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            typ, pid, body = HDR.unpack_from(d)[2], HDR.unpack_from(d)[4], d[HDR.size:]
            if typ == WELCOME:
                self.id = pid
            elif typ == AUTH_CHALLENGE:
                self.challenge = body
            elif typ == REFUSE:
                self.refused = (body[0], body[2:2 + body[1]].decode() if len(body) > 1 else '')
            elif typ == PROP_LIST:
                self.inside = True
            elif typ == INFO:
                self.info = body
        return until()

    def ask(self, flags=1):
        """JOIN, up to the challenge. flags None = a client from before passwords."""
        tail = b'' if flags is None else bytes([0, flags])
        self.send(JOIN, struct.pack('<IHB', self.nonce, 1, len(self.name)) + self.name + tail)
        return self.pump(lambda: self.challenge or self.refused)

    def answer(self, password=None, extra=None):
        body = self.key.proof(self.challenge[:32])
        if password is not None:
            slow = slow_key(password, self.challenge[32:48])
            extra = hashlib.blake2b(b'opentruck-password-v1' + self.challenge[:32] + self.key.public, digest_size=32, key=slow).digest()
        self.proof = extra
        self.send(AUTH_PROOF, body + (extra or b''))
        self.pump(lambda: self.inside or self.refused)
        return self.inside

    def join(self, password=None, flags=1):
        self.ask(flags)
        return bool(self.challenge) and not self.refused and self.answer(password)


def start(port, *args):
    folder = os.path.join(tmp, str(port))
    os.makedirs(folder)
    out = open(os.path.join(folder, 'log'), 'w')
    return subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--http', 'off', '--plugins', 'off', '--layouts', folder, '--cmd', os.path.join(folder, 'cmd.txt'),
                             *args], stdout=out, stderr=out)


def info(port):
    p = Peer('x', port)
    p.send(INFO_REQ, struct.pack('<I', 5))
    p.pump(lambda: p.info)
    return p.info[9 + p.info[8]:][:2] if p.info else None  # game, flags


servers = [start(PORT, '--password', PASSWORD), start(OPEN_PORT)]
try:
    time.sleep(0.8)
    for args, want in ((['--password', ''], 'bad --password'), (['--password', 'x' * 65], 'bad --password'), (['--password', 'caf\u00e9'], 'bad --password'),
                       (['--password', 'a', '--auth', 'optional'], 'needs --auth required')):
        got = subprocess.run([EXE, '--config', 'off', '--port', '43142', *args], capture_output=True, text=True, timeout=5)
        check(got.returncode == 2 and want in got.stdout, f'{args} is refused: {got.stdout.strip()}')
    check(info(PORT) == b'\0\1' and info(OPEN_PORT) == b'\0\0', 'the server list can see which one has a password')

    plain = Peer('ann', OPEN_PORT)
    check(plain.join() and len(plain.challenge) == 32, 'no password: nothing changes for a new client')
    check(Peer('old', OPEN_PORT).join(flags=None), 'nor for an older one')

    ann = Peer('ann')
    check(ann.join(PASSWORD), 'the right password gets in')
    check(len(ann.challenge) == 48, 'the challenge has a salt')
    old = Peer('old')
    check(not old.join(flags=None) and old.refused[0] == RF_KICKED and 'Update opentruck' in old.refused[1] and not old.challenge,
          f'an older client is told: {old.refused}')
    for i in range(7):
        none = Peer('none')
        if none.join() or none.refused != (RF_PASSWORD, 'This server has a password.'):
            break
    else:
        none = None
    check(none is None, 'without one: told that it has a password, as often as you like')

    copy = Peer('copy')
    copy.ask()
    check(not copy.answer(extra=ann.proof) and copy.refused[1] == 'Wrong password.', "another player's proof is no use")
    waiting = [Peer(f'w{i}') for i in range(6)]
    for peer in waiting:
        peer.ask()
    said = []
    for i, peer in enumerate(waiting):
        peer.answer(['late night haul #7', PASSWORD + ' ', 'guess'][i % 3])
        said.append(peer.refused)
    check([s[1] for s in said[:3]] == ['Wrong password.'] * 3, 'wrong ones are refused, capitals and spaces count')
    check(all(s and 'Try again in 10 minutes.' in s[1] for s in said[3:]), f'the fifth closes it, also for those already waiting: {said[3]}')
    late = Peer('late')
    check(not late.join(PASSWORD) and late.refused == (RF_PASSWORD, 'Too many wrong passwords. Try again in 10 minutes.') and not late.challenge,
          'then the right one has to wait too')
    ann.inside = False
    ann.send(KEEPALIVE)
    check(ann.pump(lambda: ann.inside, 6), 'a player who is in stays in')
    back = Peer('ann', key=ann.key, nonce=ann.nonce)
    back.send(JOIN, struct.pack('<IHB', back.nonce, 1, 3) + b'ann\0\1')
    check(back.pump(lambda: back.inside) and back.id == ann.id, 'and gets back in after a core reload')
    try:
        bob = Peer('bob', ip='127.0.0.2')
        check(bob.join(PASSWORD), 'another address can still join')
    except OSError:
        print('SKIP another address (no 127.0.0.2 here)')
    with open(os.path.join(tmp, str(PORT), 'log'), encoding='utf-8', errors='replace') as f:
        text = f.read()
    check('password: on' in text and PASSWORD not in text, "the log says it's on, not what it is")
    check(all(s.poll() is None for s in servers), 'the servers are still fine')
finally:
    for s in servers:
        s.kill()
        s.wait()
if fails:
    print('logs:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
