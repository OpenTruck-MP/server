#!/usr/bin/env python3
"""Offline fuzz of the input validation (docs/04 "Input validation", docs/06 section 6). Stdlib only. It starts its own servers;
`--live` uses a running one (fake players only: it kicks its own attackers, joined games see none of the bad data).

  python -I tools/fuzz_accessories.py server [--exe build\\server\\Release\\opentruck_server.exe] [--port 42995] [--keep]
  python -I tools/fuzz_accessories.py server --live build\\server\\Release\\server.log --port 42870   (the running server)
  python -I tools/fuzz_accessories.py client [--selftest ..\\client\\build\\client\\Release\\net_selftest.exe] [--port 42996] [--secs 8]

server: starts its own server (--traffic shared, no http/plugins) with an attacker and an observer. Checks that a good set
  is relayed, every bad ACCESSORIES set is refused (observer never sees it), a repeated bad set is one strike, three
  different bad sets kick, a valid-but-unknown path is still relayed (only clients can check existence), the rate limit
  holds a flood, and a bad TRAFFIC_CREATE is refused while a good one is relayed.
client: plays a hostile server that relays everything unchecked to net_selftest (the client's network module): one fake
  player per bad set, one with a mostly good set (one bad entry, one bad field), one with control characters in its name.
  Checks the client logs each refusal, keeps the cleaned list, and exits normally (no crash).
Prints PASS/FAIL per check; exit code = failures.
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
JOIN, WELCOME, KEEPALIVE, PLAYER_ADD, PLAYER_REMOVE = 0x01, 0x02, 0x05, 0x06, 0x07
ACCESSORIES, TRAFFIC_CREATE, TRAFFIC_OWNER = 0x11, 0x19, 0x1c
HDR = struct.Struct('<HBBIHH')
ACC_HEAD = struct.Struct('<IBBBB')
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
failures = 0

GOOD = ['/def/vehicle/truck/mack.pinnacle/data.sii', '/def/vehicle/truck/mack.pinnacle/chassis/6x2_short.sii',
        '/def/vehicle/f_tire/1.sii;o=0', '/def/vehicle/r_tire/1.sii;o=2',
        '/def/vehicle/truck/mack.pinnacle/paint_job/color5.sii;p=ff000000ff000000ff868dff00000901006a',
        '/def/vehicle/cargo/meat/accessory_auxiliary_only.sii;k=cargo.meat;s=2a6b;m=7,2,2;h=90,90,90;u=0.248433;n=1;d=0.01,0.01,0.01']


def check(cond, what):
    global failures
    print(('PASS ' if cond else 'FAIL ') + what, flush=True)
    if not cond:
        failures += 1


def fnv(entries, salt=b''):
    h = 2166136261
    for e in entries:
        for c in e + b'\0' + salt:
            h = ((h ^ c) * 16777619) & 0xffffffff
    return h


def enc(entries):
    return [e if isinstance(e, bytes) else e.encode('utf-8') for e in entries]


def acc_bodies(entries, kind=0, count=None, parts=None, hash_=None, raw_tail=b''):
    """ACCESSORIES bodies for a list (one part unless it doesn't fit). count/parts/raw_tail let a case lie."""
    entries = enc(entries)
    h = fnv(entries) if hash_ is None else hash_
    chunks, cur, size = [], [], 0
    for e in entries:
        if cur and size + 1 + len(e) > 1100:
            chunks.append(cur)
            cur, size = [], 0
        cur.append(e)
        size += 1 + len(e)
    chunks.append(cur)
    n = parts if parts is not None else len(chunks)
    out = []
    for i, ch in enumerate(chunks):
        body = ACC_HEAD.pack(h, kind, i, n, len(ch) if count is None else count)
        out.append(body + b''.join(bytes([len(e) & 0xff]) + e for e in ch) + raw_tail)
    return out


# (name, bodies). Each is refused by the server; the client refuses the list (none of them keep the base entry usable).
def bad_cases():
    long_path = '/def/vehicle/' + 'a' * 230 + '.sii'
    return [
        ('overlong entry', acc_bodies([long_path[:250]] + GOOD[1:])),
        ('non-ASCII path', acc_bodies(['/def/vehicle/truck/été/data.sii'] + GOOD[1:])),
        ('../ traversal', acc_bodies(['/def/../../../../windows/win.ini.sii'] + GOOD[1:])),
        ('no /def/', acc_bodies(['/model/truck/data.sii'] + GOOD[1:])),
        ('missing .sii', acc_bodies(['/def/vehicle/truck/mack.pinnacle/data.pmd'] + GOOD[1:])),
        ('NUL inside', acc_bodies([b'/def/vehicle/a\0b.sii'] + enc(GOOD[1:]))),
        ('control char', acc_bodies(['/def/vehicle/a\x07.sii'] + GOOD[1:])),
        ('count lie', acc_bodies(GOOD, count=len(GOOD) + 4)),
        ('len lie', [acc_bodies(GOOD)[0][:-3]]),
        ('bytes after entries', acc_bodies(GOOD, raw_tail=b'\x05junk')),
        ('parts > 32', acc_bodies(GOOD, parts=40)),
        ('half the list bad', acc_bodies(GOOD[:2] + ['x', 'y', '/def/vehicle/../z.sii'])),
    ]


# Field-only problems: the server refuses them (strict), a client strips the field and keeps the entry.
FIELD_CASES = [
    ('broken ;k=', GOOD[:5] + ['/def/vehicle/cargo/meat/a.sii;k=../../etc;s=1']),
    ('k= token > 12', GOOD[:5] + ['/def/vehicle/cargo/meat/a.sii;k=cargo.abcdefghijklmnop']),
    ('o= out of range', GOOD[:2] + ['/def/vehicle/f_tire/1.sii;o=65535'] + GOOD[3:]),
    ('p= short', GOOD[:4] + ['/def/vehicle/p.sii;p=ff00']),
    ('h= nan', GOOD[:5] + ['/def/vehicle/cargo/meat/a.sii;k=cargo.meat;h=nan,0,0']),
]


class Peer:
    def __init__(self, port, name):
        self.srv = ('127.0.0.1', port)
        self.name = name
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.02)
        self.seq = random.getrandbits(16)
        self.id = 0
        self.got = []       # (type, player, body)
        self.removed = None
        self.last_send = 0

    def send(self, typ, body=b''):
        self.seq += 1
        self.last_send = time.monotonic()
        self.sock.sendto(HDR.pack(MAGIC, VERSION, typ, self.seq, self.id, 0) + body, self.srv)

    def join(self):
        nm = self.name.encode()
        for _ in range(20):
            self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, VERSION, len(nm)) + nm)
            self.pump(0.3)
            if self.id:
                return True
        return False

    def pump(self, secs=0.0):
        end = time.monotonic() + secs
        while True:
            if self.id and time.monotonic() - self.last_send > 1:
                self.send(KEEPALIVE)  # the server drops a player after 5 s of silence
            try:
                d, _ = self.sock.recvfrom(2048)
            except (socket.timeout, ConnectionResetError):
                if time.monotonic() >= end:
                    return
                continue
            if len(d) < HDR.size:
                continue
            _, _, typ, _, pid, _ = HDR.unpack_from(d)
            body = d[HDR.size:]
            if typ == WELCOME:
                self.id = pid
            elif typ == PLAYER_REMOVE and pid == self.id and body:
                self.removed = body[0]
            elif typ == TRAFFIC_OWNER:
                self.send(TRAFFIC_OWNER, b'\x01')  # TC_SHARED: every player's traffic
            self.got.append((typ, pid, body))

    def acc_hashes(self, frm):
        return {struct.unpack_from('<I', b)[0] for t, p, b in self.got if t == ACCESSORIES and p == frm and len(b) >= 4}


def traffic_create(car, paths, chain='traffic.magnum', trailer='truck_semi'):
    b = struct.pack('<IBB', car, 0, len(paths))
    for p in paths:
        p = p.encode()
        b += bytes([len(p)]) + p
    c, t = chain.encode(), trailer.encode()
    return b + bytes([len(c)]) + c + bytes([len(t)]) + t + struct.pack('<HI', 0xffff, 1234)


def run_server(a):
    if a.live:  # a server that is already running (--traffic shared), its log file given: only what this run appends counts
        log_path, log, srv, tmp = a.live, None, None, None
        log_start = os.path.getsize(log_path)
    else:
        tmp = tempfile.mkdtemp(prefix='ot_fuzz_')
        log_path, log_start = os.path.join(tmp, 'server.log'), 0
        log = open(log_path, 'w')
        srv = subprocess.Popen([a.exe, '--config', 'off', '--auth', 'optional', '--prop-roles', 'all', '--port', str(a.port), '--http', 'off', '--plugins', 'off', '--layouts', tmp, '--cmd',
                                os.path.join(tmp, 'cmd.txt'), '--traffic', 'shared'], stdout=log, stderr=subprocess.STDOUT)
    try:
        time.sleep(0.5)
        obs = Peer(a.port, 'observer')
        check(obs.join(), 'observer joins')

        def attacker(name):
            p = Peer(a.port, name)
            p.join()
            obs.pump(0.3)
            return p

        def sees(p, bodies, wait=0.4):
            obs.got.clear()
            for b in bodies:
                p.send(ACCESSORIES, b)
            obs.pump(wait)
            p.pump(0)
            h = struct.unpack_from('<I', bodies[0])[0]
            return h in obs.acc_hashes(p.id)

        a1 = attacker('a1')
        check(sees(a1, acc_bodies(GOOD)), 'good set relayed')
        check(sees(a1, acc_bodies(['/def/vehicle/truck/nope/data.sii'] + GOOD[1:])),
              'unknown but well-formed path relayed (only clients can check existence)')
        cases = bad_cases() + [(n, acc_bodies(e)) for n, e in FIELD_CASES]
        # two bad sets per attacker (strikes 1 and 2), a fresh attacker for the next two
        p, used = None, 0
        for name, bodies in cases:
            if p is None or used == 2:
                p, used = attacker('fz%d' % random.randrange(1000)), 0
            check(not sees(p, bodies), 'refused: ' + name)
            used += 1
            check(p.removed is None, 'not kicked after %d strikes (%s)' % (used, name))
        k = attacker('kickme')
        rep = acc_bodies(['/def/x/../y.sii'] + GOOD[1:])
        for _ in range(5):
            sees(k, rep, 0.1)
        k.pump(0.2)
        check(k.removed is None, 'the same bad set five times = one strike')
        for i in range(2):
            sees(k, acc_bodies(['/def/../%d.sii' % i] + GOOD[1:]), 0.1)
        k.pump(0.5)
        check(k.removed == 4, 'three different bad sets kick (PLAYER_REMOVE reason %s)' % k.removed)
        # rate limit: 200 good packets at once
        f = attacker('flood')
        obs.got.clear()
        bodies = [acc_bodies(GOOD, hash_=i + 1)[0] for i in range(200)]
        for b in bodies:
            f.send(ACCESSORIES, b)
        obs.pump(1.0)
        n = sum(1 for t, pid, _ in obs.got if t == ACCESSORIES and pid == f.id)
        check(0 < n <= 120, 'rate limit: %d of 200 relayed' % n)
        # TRAFFIC_CREATE (--traffic shared: every player's cars go to TC_SHARED clients)
        t = attacker('traffic')
        obs.pump(1.0)
        good = traffic_create(7, ['/def/vehicle/ai/magnum/chassis.sii'])
        bad = [('chain token > 12', traffic_create(8, ['/def/vehicle/ai/magnum/chassis.sii'], 'traffic.abcdefghijklmnop')),
               ('path ../', traffic_create(9, ['/def/vehicle/../x.sii'])),
               ('trailer chain chars', traffic_create(10, ['/def/vehicle/ai/magnum/chassis.sii'], trailer='a;b%n'))]
        obs.got.clear()
        t.send(TRAFFIC_CREATE, good)
        obs.pump(0.4)
        check(any(ty == TRAFFIC_CREATE and pid == t.id for ty, pid, _ in obs.got), 'good TRAFFIC_CREATE relayed')
        for name, body in bad:
            obs.got.clear()
            t.send(TRAFFIC_CREATE, body)
            obs.pump(0.3)
            t.pump(0)
            check(not any(ty == TRAFFIC_CREATE and pid == t.id for ty, pid, _ in obs.got), 'TRAFFIC_CREATE refused: ' + name)
        t.pump(0.3)
        check(t.removed == 4, 'three bad creates kick')
        if srv:
            check(srv.poll() is None, 'server still running')
        else:
            check(Peer(a.port, 'alive').join(), 'server still answers')
    finally:
        if srv:
            srv.terminate()
            srv.wait()
            log.close()
    with open(log_path, 'rb') as f:
        f.seek(log_start)
        text = f.read().decode('utf-8', errors='replace')
    check(text.count('refused') >= len(bad_cases()), 'server log names the refusals (%d lines)' % text.count('refused'))
    if tmp and not a.keep and not failures:
        shutil.rmtree(tmp, ignore_errors=True)
    elif a.keep or tmp:
        print('server log:', log_path)


def run_client(a):
    """Hostile server: relays bad data straight to net_selftest."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(('127.0.0.1', a.port))
    sock.settimeout(0.02)
    proc = subprocess.Popen([a.selftest, '127.0.0.1', str(a.port), str(a.secs)], stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
    seq = 0
    client = None
    cases = bad_cases()
    players = {100 + i: (n, b) for i, (n, b) in enumerate(cases)}
    mixed = GOOD + ['/def/vehicle/../evil.sii', '/def/vehicle/cargo/meat/a.sii;k=cargo..x']
    players[200] = ('mixed', acc_bodies(mixed))
    players[201] = ('name', acc_bodies(GOOD))
    long_list = ['/def/a/%03d.sii' % i for i in range(150)]
    players[202] = ('150 entries', acc_bodies(long_list))

    def send(typ, player, body=b''):
        nonlocal seq
        seq += 1
        sock.sendto(HDR.pack(MAGIC, VERSION, typ, seq, player, 0) + body, client)

    end, next_tick = time.monotonic() + a.secs + 5, 0
    while time.monotonic() < end and proc.poll() is None:
        try:
            d, addr = sock.recvfrom(2048)
            if len(d) >= HDR.size and HDR.unpack_from(d)[2] == JOIN:
                client = addr
                send(WELCOME, 50, struct.pack('<HHB', 20, 5000, 32))
                next_tick = 0
        except (socket.timeout, ConnectionResetError):
            pass
        if client and time.monotonic() >= next_tick:
            next_tick = time.monotonic() + 1.0
            send(KEEPALIVE, 0)
            for pid, (name, bodies) in players.items():
                nm = ('bad\x1b[31m\x07name' if name == 'name' else 'fuzz%d' % pid).encode()
                send(PLAYER_ADD, pid, bytes([len(nm)]) + nm)
                for b in bodies:
                    send(ACCESSORIES, pid, b)
    out, _ = proc.communicate(timeout=30)
    print('\n'.join('  | ' + l for l in out.splitlines() if 'accessor' in l or 'RESULT' in l or "'bad" in l))
    check(proc.returncode in (0, 1), 'net_selftest exited normally (code %s)' % proc.returncode)
    check('RESULT' in out, 'net_selftest reached its end')
    refused = sum(1 for l in out.splitlines() if 'accessories refused' in l)
    # malformed parts (count/len lies, trailing bytes, parts > 32) are dropped by the framing check before assembly
    framing = {'count lie', 'len lie', 'bytes after entries', 'parts > 32'}
    want = len([n for n, _ in cases if n not in framing]) + 1  # + the 150-entry list
    check(refused >= want, 'client refused %d lists (want >= %d)' % (refused, want))
    check(any('player 200' in l and 'dropped 1 bad entries' in l and 'stripped 1' in l for l in out.splitlines()),
          'mixed list: one entry dropped, one field stripped, rest kept')
    check(any('player 200: %d accessory entries' % (len(mixed) - 1) in l for l in out.splitlines()), 'mixed list kept %d entries'
          % (len(mixed) - 1))
    check("'bad?[31m?name'" in out, 'control characters in a name replaced')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('mode', choices=['server', 'client'])
    ap.add_argument('--exe', default=os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe'))
    ap.add_argument('--selftest', default=os.path.join(ROOT, '..', 'client', 'build', 'client', 'Release', 'net_selftest.exe'))
    ap.add_argument('--port', type=int)
    ap.add_argument('--secs', type=float, default=8)
    ap.add_argument('--keep', action='store_true', help='print the server log path')
    ap.add_argument('--live', metavar='SERVER_LOG', help='server mode: use the server already running on --port (its log file '
                    'given) instead of starting one. Fake players only; it kicks its own attackers')
    a = ap.parse_args()
    if a.mode == 'server':
        a.port = a.port or 42995
        run_server(a)
    else:
        a.port = a.port or 42996
        run_client(a)
    print('%d failures' % failures)
    sys.exit(failures)


if __name__ == '__main__':
    main()
