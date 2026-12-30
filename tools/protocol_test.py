#!/usr/bin/env python3
"""Holds the server to shared/PROTOCOL.md: runs its example, joins with a client written from that page only, and checks its promise
(extra bytes, unknown messages and older, shorter packets are fine). Stdlib only, starts its own server (about 15 s).

  python -I tools/protocol_test.py [server exe]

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
from otkey import Key  # noqa: E402

ROOT = os.path.dirname(TOOLS)
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
PAGE = next((p for p in (os.path.join(ROOT, '..', 'shared', 'PROTOCOL.md'), os.path.join(ROOT, 'shared', 'PROTOCOL.md')) if os.path.isfile(p)), None)
PORT = 43206
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_protocol_')


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


class Client:
    def __init__(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.id = self.seq = 0
        self.got = []  # (type, player, seq, body)

    def send(self, typ, body=b'', version=1):
        self.seq += 1
        self.s.sendto(struct.pack('<HBBIHH', 0x544F, version, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def wait(self, typ, secs=1.0, player=None):
        """The body of the next message of this type, or None."""
        end = time.monotonic() + secs
        while time.monotonic() < end:
            for i, (t, p, _, body) in enumerate(self.got):
                if t == typ and (player is None or p == player):
                    del self.got[:i + 1]
                    return body
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                time.sleep(0.01)
                continue
            magic, version, t, seq, p, reserved = struct.unpack_from('<HBBIHH', d)
            assert (magic, version, reserved) == (0x544F, 1, 0) and len(d) <= 1200
            self.got.append((t, p, seq, d[12:]))
        return None

    def prove(self, key):
        challenge = self.wait(0x40)
        self.send(0x41, key.public + key.sign(b'opentruck-auth-v1' + challenge[:32]))

    def drain(self):
        self.wait(-1, 0.3)
        self.got.clear()


server = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'required', '--http', 'off', '--plugins', 'off', '--name', 'Spec test',
                           '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=subprocess.DEVNULL)
try:
    time.sleep(1)
    if PAGE:
        with open(PAGE, encoding='utf-8') as f:
            code = re.search(r'```python\n(.*?)```', f.read(), re.S)[1].replace('"play.opentruck.xyz", 42870', f'"127.0.0.1", {PORT}')
        out = subprocess.run([sys.executable, '-I', '-c', code], capture_output=True, text=True, timeout=10)
        check(out.stdout.strip() == 'Spec test 0/32', 'the example in PROTOCOL.md', out.stdout + out.stderr)
    else:
        print('no PROTOCOL.md next to this repo or in shared/, its example is skipped')

    ann = Client()
    ann.send(0x01, struct.pack('<IHB', 11, 2, 3) + b'Ann')
    check((ann.wait(0x03) or b'')[:1] == b'\1', 'another protocol version is refused with 1')
    ann.send(0x01, struct.pack('<IHB', 11, 1, 3) + b'A\nn')
    check((ann.wait(0x03) or b'')[:1] == b'\3', 'a bad name with 3')
    ann.send(0x01, struct.pack('<IHB', 11, 1, 3) + b'Ann\1')
    check((ann.wait(0x03) or b'')[:1] == b'\6', 'the other game with 6')
    ann.send(0x01, struct.pack('<IHB', 11, 1, 3) + b'Ann', version=2)
    check(ann.wait(0x03, 0.4) is None and ann.wait(0x02, 0.2) is None, 'another version byte gets no answer')

    # a join from an older, shorter client, and one with bytes nobody knows yet
    bob = Client()
    for who, name, extra in ((ann, 'Ann', b''), (bob, 'Bob', b'\0\1and more')):
        who.send(0x01, struct.pack('<IHB', 20 + len(extra), 1, 3) + name.encode() + extra)
        end = time.monotonic() + 1
        while time.monotonic() < end and not who.id:
            who.wait(-1, 0.05)
            who.id = next((p for t, p, _, _ in who.got if t == 0x02), 0)
        welcome = who.wait(0x02)
        check(welcome is not None and struct.unpack('<HHB', welcome[:5]) == (20, 5000, 32), f'{name} is welcome', welcome)
        who.key = Key()
        who.prove(who.key)
        who.drain()
    ann.send(0x05)
    bob.send(0x05)
    added = ann.wait(0x06, 6, bob.id)
    check(added is not None and added[:4] == b'\3Bob', 'Ann hears about Bob again within 5 s', added)

    state = struct.pack('<IB3d4f3f3fI', 1000, 4, 1, 2, 3, 1, 0, 0, 0, 0, 0, 0, 0, 5, 600, 7)
    check(len(state) == 73, 'STATE is 73 bytes')
    ann.drain(), bob.drain()
    bob.send(0xF0, b'from the future')
    bob.send(0x10, state + b'more')
    sent = bob.seq
    ann.wait(-1, 0.4)
    seen = [(p, seq, body) for t, p, seq, body in ann.got if t == 0x10]
    check(seen == [(bob.id, sent, state + b'more')], "Bob's STATE arrives as it was, with his id and his seq, extra bytes too", seen)
    check(not any(t == 0xF0 for t, *_ in ann.got), "an unknown message isn't passed on")
    bob.send(0x10, state[:-1])
    bob.send(0x10, state[:5] + struct.pack('<d', float('nan')) + state[13:])
    ann.got.clear()
    check(ann.wait(0x10, 0.4) is None, 'a short or broken one does not')

    bob.send(0x60, struct.pack('<IB', 5, 5) + b'hello')
    check(bob.wait(0x62) == struct.pack('<I', 5), 'a chat line is acked')
    bob.send(0x60, struct.pack('<IB', 5, 5) + b'hello')
    check(bob.wait(0x62) == struct.pack('<I', 5), 'the same one again too')
    ann.wait(-1, 0.4)
    lines = [body for t, p, _, body in ann.got if t == 0x61 and p == bob.id]
    check(len(lines) == 2 and lines[0] == lines[1] and lines[0][4] == 0 and lines[0][18:] == b'Bobhello', 'but Ann gets it once, in two copies', lines)

    old = bob.id
    again = Client()
    again.send(0x01, struct.pack('<IHB', 20 + len(b'\0\1and more'), 1, 3) + b'Bob')
    again.wait(-1, 0.3)
    check([p for t, p, *_ in again.got if t == 0x02] == [old], 'the same nonce from a new address keeps the id')
    again.id = old
    again.send(0x04)
    check(ann.wait(0x07, 0.5, old) is None, 'but nobody leaves for someone else')
    again.drain()
    again.send(0x01, struct.pack('<IHB', 20 + len(b'\0\1and more'), 1, 3) + b'Bob')
    again.prove(bob.key)
    again.wait(0x16)
    again.send(0x04)
    left = ann.wait(0x07, 1, old)
    check(left is not None and left[0] == 0, 'LEAVE tells the others', left)
    ann.got.clear()
    gone = Client()
    gone.send(0x01, struct.pack('<IHB', 77, 1, 3) + b'Cat')
    gone.wait(0x02)
    check(ann.wait(0x06, 0.5) is None, 'nobody hears about a player without a key')
    server.poll()
    check(server.returncode is None, 'the server is still running')
finally:
    server.kill()
    server.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
