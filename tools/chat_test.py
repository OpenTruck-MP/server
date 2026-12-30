#!/usr/bin/env python3
"""Offline test of server chat (docs/04 "Chat"). Stdlib only. Starts its own server; never point it at the live one.

  python tools/chat_test.py [--exe build\\server\\Release\\opentruck_server.exe] [--port 42993] [--keep]

Three fake players join. Checks: broadcast to everyone (sender included), CHAT_ACK and resend dedupe, the double send
(receivers see each mid twice), control/bidi/invalid UTF-8 stripped, the length cap, /help, unknown commands (reply to the
sender only), /msg (recipient + echo, nobody else), /list, the rate limit, `say` (server_cmd.txt), mute/unmute, and that
a player who left can't post. Prints PASS/FAIL per check; exit code = failures.
"""
import argparse
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

MAGIC, VERSION = 0x544F, 1
JOIN, WELCOME, LEAVE, KEEPALIVE = 0x01, 0x02, 0x04, 0x05
CHAT_SEND, CHAT_MSG, CHAT_ACK = 0x60, 0x61, 0x62
HDR = struct.Struct('<HBBIHH')
CHAT_SEND_B = struct.Struct('<IB')
CHAT_MSG_B = struct.Struct('<IBHIIBBB')
KINDS = {0: 'player', 1: 'server', 2: 'system', 3: 'private'}
failures = 0


def check(cond, what):
    global failures
    print(('PASS ' if cond else 'FAIL ') + what, flush=True)
    if not cond:
        failures += 1


class Player:
    def __init__(self, port, name):
        self.srv = ('127.0.0.1', port)
        self.name = name
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.05)
        self.seq = 0
        self.id = 0
        self.cid = random.getrandbits(24) + 1000
        self.lines = []   # (mid, kind, from, to, name, role, text), every copy
        self.acks = []

    def send(self, typ, body=b''):
        self.seq += 1
        self.sock.sendto(HDR.pack(MAGIC, VERSION, typ, self.seq, self.id, 0) + body, self.srv)

    def join(self):
        nm = self.name.encode()
        for _ in range(20):
            self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, VERSION, len(nm)) + nm)
            end = time.monotonic() + 0.5
            while time.monotonic() < end:
                self.pump()
                if self.id:
                    return True
        return False

    def pump(self, secs=0.0):
        end = time.monotonic() + secs
        while True:
            try:
                d, _ = self.sock.recvfrom(2048)
            except (socket.timeout, ConnectionResetError):
                if time.monotonic() >= end:
                    return
                continue
            if len(d) < HDR.size:
                continue
            _, _, typ, _, pid, _ = HDR.unpack_from(d)
            b = d[HDR.size:]
            if typ == WELCOME:
                self.id = pid
            elif typ == CHAT_ACK and len(b) >= 4:
                self.acks.append(struct.unpack_from('<I', b)[0])
            elif typ == CHAT_MSG and len(b) >= CHAT_MSG_B.size:
                mid, kind, to, _, _, nl, rl, tl = CHAT_MSG_B.unpack_from(b)
                o = CHAT_MSG_B.size
                self.lines.append((mid, KINDS.get(kind, kind), pid, to, b[o:o + nl].decode(errors='replace'),
                                   b[o + nl:o + nl + rl].decode(errors='replace'),
                                   b[o + nl + rl:o + nl + rl + tl].decode('utf-8')))

    def say(self, data, cid=None):
        if isinstance(data, str):
            data = data.encode('utf-8')
        if cid is None:
            self.cid += 1
            cid = self.cid
        self.send(CHAT_SEND, CHAT_SEND_B.pack(cid, len(data)) + data)
        return cid

    def unique(self):  # one entry per mid
        seen, out = set(), []
        for line in self.lines:
            if line[0] not in seen:
                seen.add(line[0])
                out.append(line)
        return out

    def clear(self):
        self.lines.clear()
        self.acks.clear()


def pump_all(players, secs=0.4):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.pump()
            if p.id:
                p.send(KEEPALIVE)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                                  'build', 'server', 'Release', 'opentruck_server.exe'))
    ap.add_argument('--port', type=int, default=42993)
    ap.add_argument('--keep', action='store_true', help='leave the temp folder (server log) behind; a failed run always does')
    a = ap.parse_args()

    tmp = tempfile.mkdtemp(prefix='ot_chat_')
    cmd_file = os.path.join(tmp, 'server_cmd.txt')
    log_path = os.path.join(tmp, 'server.log')
    log = open(log_path, 'w')
    srv = subprocess.Popen([a.exe, '--config', 'off', '--auth', 'optional', '--prop-roles', 'all', '--port', str(a.port), '--http', 'off', '--plugins', 'off', '--layouts', tmp,
                            '--cmd', cmd_file], stdout=log, stderr=subprocess.STDOUT)

    def server_cmd(line):
        with open(cmd_file, 'a') as f:
            f.write(line + '\n')

    try:
        time.sleep(0.5)
        A, B, C = Player(a.port, 'alice'), Player(a.port, 'bob'), Player(a.port, 'carol')
        everyone = [A, B, C]
        check(all(p.join() for p in everyone), 'three players join')
        pump_all(everyone, 0.5)
        for p in everyone:
            p.clear()

        # broadcast + sanitizing + ack + double send
        cid = A.say(b'hel\x01lo\xe2\x80\xae \xff\xfeworld\tok  ')
        pump_all(everyone)
        want = 'hello world ok'
        for p in everyone:
            got = [l for l in p.unique() if l[1] == 'player']
            check(len(got) == 1 and got[0][6] == want and got[0][2] == A.id and got[0][4] == 'alice',
                  f'{p.name} gets alice\'s line, sanitized ({got[0][6] if got else None!r})')
        check(cid in A.acks, 'CHAT_ACK for the line')
        check(len(B.lines) == 2 and B.lines[0][0] == B.lines[1][0], 'every line arrives twice with the same mid')
        for p in everyone:
            p.clear()
        A.say('hello again', cid=cid)  # a resend of the same cid
        pump_all(everyone)
        check(cid in A.acks and not B.lines, 'a resent cid is acked again but not posted twice')

        # length cap: 200 bytes of 3-byte characters = 66 whole ones (198 bytes)
        for p in everyone:
            p.clear()
        A.say(('€' * 70).encode('utf-8')[:200])
        pump_all(everyone)
        got = [l for l in B.unique() if l[1] == 'player']
        check(len(got) == 1 and got[0][6] == '€' * 66, f'200-byte line cut at a character boundary '
              f'({len(got[0][6]) if got else None} chars)')
        A.send(CHAT_SEND, CHAT_SEND_B.pack(A.cid + 1, 0))  # empty: dropped, no ack
        pump_all(everyone, 0.3)
        check(A.cid + 1 not in A.acks, 'an empty line is ignored')

        # commands
        for p in everyone:
            p.clear()
        A.say('/nosuch thing')
        pump_all(everyone)
        sys_a = [l for l in A.unique() if l[1] == 'system']
        check(len(sys_a) == 1 and 'Unknown command /nosuch' in sys_a[0][6], f'unknown command -> system reply ({sys_a[0][6] if sys_a else None!r})')
        check(not B.lines and not C.lines, 'nobody else sees the command')
        A.clear()
        A.say('/HELP')
        pump_all(everyone)
        check(any('Commands:' in l[6] for l in A.unique()), '/HELP (case-insensitive) lists commands')
        A.clear()
        A.say('/list')
        pump_all(everyone)
        lst = ' '.join(l[6] for l in A.unique())
        check('3 online' in lst and 'bob' in lst and 'carol' in lst, f'/list ({lst!r})')

        for p in everyone:
            p.clear()
        A.say('/msg bo psst')
        pump_all(everyone)
        pb = [l for l in B.unique() if l[1] == 'private']
        pa = [l for l in A.unique() if l[1] == 'private']
        check(len(pb) == 1 and pb[0][6] == 'psst' and pb[0][2] == A.id and pb[0][3] == B.id, '/msg reaches bob (name prefix)')
        check(len(pa) == 1 and pa[0][3] == B.id, '/msg echoed to the sender')
        check(not C.lines, 'carol sees no private line')
        A.clear()
        A.say(f'/w {C.id} by id')
        pump_all(everyone)
        check(any(l[1] == 'private' and l[6] == 'by id' for l in C.unique()), '/w <id> works')
        A.clear()
        pump_all(everyone, 2)  # or the rate limit eats it
        A.say('/msg nobody hi')
        pump_all(everyone)
        check(any(l[1] == 'system' and "No player 'nobody'" in l[6] for l in A.unique()), '/msg to an unknown name -> system reply')

        # rate limit: wait for the bucket, then 9 lines at once
        pump_all(everyone, 8)
        for p in everyone:
            p.clear()
        for i in range(9):
            C.say(f'spam {i}')
        pump_all(everyone, 0.6)
        posted = [l for l in A.unique() if l[1] == 'player' and l[2] == C.id]
        warned = [l for l in C.unique() if l[1] == 'system' and 'too fast' in l[6]]
        check(len(posted) == 5, f'rate limit: 5 of 9 burst lines posted ({len(posted)})')
        check(len(warned) == 1, f'one "too fast" warning ({len(warned)})')
        C.clear()
        pump_all(everyone, 3.2)  # two tokens back
        C.say('again')
        C.say('again')
        pump_all(everyone)
        check(any('just sent that' in l[6] for l in C.unique()), 'the same text twice in 3 s is dropped')

        # say from the console
        for p in everyone:
            p.clear()
        server_cmd('say Server restarts in 5 minutes')
        pump_all(everyone, 1.5)
        for p in everyone:
            got = [l for l in p.unique() if l[1] == 'server']
            check(len(got) == 1 and got[0][6] == 'Server restarts in 5 minutes' and got[0][2] == 0, f'{p.name} gets `say`')

        # mute / unmute
        for p in everyone:
            p.clear()
        server_cmd(f'mute {B.id} 1')
        pump_all(everyone, 1.5)
        check(any('muted you' in l[6] for l in B.unique()), 'bob is told he was muted')
        B.clear()
        B.say('can you hear me')
        B.say(f'/msg {A.id} and now?')
        pump_all(everyone)
        check(sum('You are muted' in l[6] for l in B.unique()) == 2, 'muted: lines and /msg refused with a reason')
        check(not [l for l in A.unique() if l[2] == B.id], 'alice gets nothing from muted bob')
        B.clear()
        B.say('/help')
        pump_all(everyone)
        check(any('Commands:' in l[6] for l in B.unique()), 'muted players can still use /help')
        server_cmd(f'unmute {B.id}')
        pump_all(everyone, 1.5)
        for p in everyone:
            p.clear()
        B.say('back')
        pump_all(everyone)
        check(any(l[1] == 'player' and l[6] == 'back' for l in A.unique()), 'after unmute bob is heard')

        # left players can't post
        C.send(LEAVE)
        pump_all([A, B], 0.3)
        A.clear()
        C.say('ghost line')
        pump_all([A, B], 0.4)
        check(not [l for l in A.unique() if l[6] == 'ghost line'], 'a player who left cannot post')
    finally:
        srv.terminate()
        srv.wait(5)
        log.close()
    with open(log_path) as f:
        chat_log = [ln.rstrip() for ln in f if 'chat:' in ln]
    check(any('alice: hello world ok' in ln for ln in chat_log), 'chat is in the server log')
    print('\n'.join('  log: ' + ln for ln in chat_log[:40]))
    if a.keep or failures:
        print('server folder:', tmp)
    else:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f'{failures} failure(s)')
    sys.exit(failures)


if __name__ == '__main__':
    main()
