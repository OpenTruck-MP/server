#!/usr/bin/env python3
"""Offline test of what the server does with strangers (docs/04): the player key is required, sessions per IP, rate limits,
prop roles, broken STATE numbers, bans that end, the allowlist, mutes after a restart. Stdlib only. Starts its own servers on 43101.. at the same time (about 15 s).

  python -I tools/guard_test.py [server exe [test_moves ...]]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
JOIN, WELCOME, REFUSE, LEAVE, KEEPALIVE, PLAYER_ADD, PLAYER_REMOVE, INFO_REQ, INFO = 1, 2, 3, 4, 5, 6, 7, 8, 9
STATE, ACCESSORIES, PROP_SET, PROP_REMOVE, PROP_LIST, PROP_LAYOUT, CHAT_SEND = 0x10, 0x11, 0x14, 0x15, 0x16, 0x17, 0x60
HDR = struct.Struct('<HBBIHH')
fails, lock = [], threading.Lock()
started = []  # (server process, its temp folder)


def check(ok, what):
    with lock:
        print('PASS' if ok else 'FAIL', what, flush=True)
        if not ok:
            fails.append(what)


class Peer:
    def __init__(self, port, name, key=None, nonce=None):
        self.srv, self.name, self.key = ('127.0.0.1', port), name.encode(), key
        self.nonce = nonce or int.from_bytes(os.urandom(4), 'little') | 1
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        self.s.settimeout(0.02)
        self.id, self.seq, self.got = 0, 0, []

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, self.srv)

    def pump(self, secs, until=None):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            _, _, typ, _, pid, _ = HDR.unpack_from(d)
            b = d[HDR.size:]
            self.got.append((typ, pid, b))
            if typ == WELCOME:
                self.id = pid
            if typ == AUTH_CHALLENGE and self.key:
                self.send(AUTH_PROOF, self.key.proof(b))
            if until and typ == until:
                return True
        return False

    def join(self, secs=1.5):
        """In = the server sent the prop list, which only joined players get."""
        self.send(JOIN, struct.pack('<IHB', self.nonce, 1, len(self.name)) + self.name)
        return self.pump(secs, PROP_LIST)

    def has(self, typ, pid=None):
        return any(t == typ and (pid is None or p == pid) for t, p, _ in self.got)

    def count(self, typ, pid=None):
        return sum(t == typ and (pid is None or p == pid) for t, p, _ in self.got)

    def refusal(self):
        return next((b for t, _, b in self.got if t == REFUSE), None)


def state(x=1.0, qw=1.0, vel=0.0):
    return struct.pack('<IB3d4f3ffffI', 0, 4, x, 0, 0, qw, 0, 0, 0, vel, 0, 0, 0, 0, 0, 0)


def prop(pid=0, path=b'/model/a.pmd'):
    return struct.pack('<I3d4fQQBB', pid, 1, 2, 3, 1, 0, 0, 0, 0, 0, 0, len(path)) + path


def server(port, *args, roles='', bans='', synced='', allowed='', tmp=None):
    tmp = tmp or tempfile.mkdtemp(prefix='ot_guard_')
    if roles:
        with open(os.path.join(tmp, '_roles.txt'), 'w') as f:
            f.write(roles)
    if synced:
        with open(os.path.join(tmp, '_roles_synced.txt'), 'w') as f:
            f.write(synced)
    if bans:
        with open(os.path.join(tmp, '_bans.txt'), 'w') as f:
            f.write(bans)
    if allowed:
        with open(os.path.join(tmp, '_allowlist.txt'), 'w') as f:
            f.write(allowed)
    cmd = os.path.join(tmp, 'cmd.txt')
    with open(os.path.join(tmp, 'server.log'), 'a') as out:
        p = subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--http', 'off', '--plugins', 'off', '--layouts', tmp, '--cmd', cmd, *args],
                             stdout=out, stderr=out)
    started.append((p, tmp))
    time.sleep(0.7)
    return p, cmd


def command(path, line):
    with open(path + '.new', 'w') as f:
        f.write(line + '\n')
    os.replace(path + '.new', path)
    time.sleep(0.9)


def test_auth():
    srv, cmd = server(43101)
    try:
        key = Key()
        a = Peer(43101, 'alice', key)
        check(a.join(), 'a player with a key gets in')
        ghost = Peer(43101, 'nokey')
        check(not ghost.join(1), 'no key: no roster')
        ghost.send(STATE, state())
        ghost.send(CHAT_SEND, struct.pack('<IB', 1, 2) + b'hi')
        a.pump(0.5)
        check(not a.has(PLAYER_ADD) and not a.has(STATE), 'no key: nobody sees them')
        liar = Peer(43101, 'liar')
        liar.send(JOIN, struct.pack('<IHB', liar.nonce, 1, 4) + b'liar')
        liar.pump(0.3)
        liar.send(AUTH_PROOF, key.public + bytes(64))
        check(not liar.pump(0.5, PROP_LIST), 'a wrong signature does not get in')
        b = Peer(43101, 'bob', Key())
        b.send(JOIN, struct.pack('<IHB', b.nonce, 1, 3) + b'bob')
        b.pump(0.5, WELCOME)
        path = b'/def/vehicle/truck/fake.truck/chassis.sii'
        b.send(ACCESSORIES, struct.pack('<IBBBB', 5, 0, 0, 1, 1) + bytes([len(path)]) + path)  # before the proof went out
        check(b.pump(1.5, PROP_LIST), 'the second player gets in')
        a.pump(0.5)
        check(a.has(PLAYER_ADD, b.id) and a.has(ACCESSORIES, b.id), 'early accessories arrive once the key is proven')
        for bad in (state(x=float('nan')), state(qw=float('inf')), state(vel=float('nan'))):
            b.send(STATE, bad)
        a.pump(0.4)
        check(not a.has(STATE, b.id), 'broken STATE numbers are not relayed')
        b.send(STATE, state())
        a.pump(0.4)
        check(a.has(STATE, b.id), 'a good STATE is relayed')
        command(cmd, f'kick {b.id} test')
        again = Peer(43101, 'bobby', b.key)
        again.join(1)
        check(again.refusal() is not None and again.refusal()[0] == 5, 'a kick holds for the key in a new session')
        command(cmd, f'ban key {key.id} bye')
        again = Peer(43101, 'alice2', key)
        again.join(1)
        check(again.refusal() is not None and again.refusal()[0] == 4, 'a banned key is refused')
        end = time.monotonic() + 11
        while time.monotonic() < end and not ghost.refusal():
            ghost.send(KEEPALIVE)
            ghost.pump(0.5, REFUSE)
        check(ghost.refusal() is not None and b'player key' in ghost.refusal(), 'no key: told why after 10 s')
    finally:
        srv.kill()


def test_moves():
    """A JOIN with a session's nonce from another address (docs/04 "Session rules")."""
    srv, cmd = server(43110, roles='role Owner #ff0000\n')
    srv2, _ = server(43111, '--auth', 'optional')
    joined = lambda p: p.pump(1.5, PROP_LIST)

    def rejoin(peer, name):  # no waiting for a proof
        peer.send(JOIN, struct.pack('<IHB', peer.nonce, 1, len(name)) + name)

    try:
        watcher, v = Peer(43110, 'watcher', Key()), Peer(43110, 'victim', Key())
        check(watcher.join() and v.join(), 'moves: two players join')
        old = next(b for t, _, b in v.got if t == AUTH_CHALLENGE)
        for what, key in (('without a key', None), ('with another key', Key())):
            thief = Peer(43110, 'victim', key, v.nonce)
            rejoin(thief, b'victim')
            thief.pump(0.4)
            thief.send(CHAT_SEND, struct.pack('<IB', 1, 5) + b'stole')
            v.got.clear()
            v.send(KEEPALIVE)
            watcher.send(KEEPALIVE)
            watcher.pump(0.3)
            v.pump(1.2, KEEPALIVE)
            check(not thief.has(PROP_LIST) and not any(b'stole' in b for _, _, b in watcher.got) and v.has(KEEPALIVE),
                  f'moves: the nonce {what} takes nothing over')
            if key:
                check(thief.refusal() is not None, 'moves: another key is told no')
            else:
                thief.pump(0.8)
                sent = sum(12 + len(b) for _, _, b in thief.got)
                check(sent < 500, f'moves: an unproven address gets little ({sent} bytes)')
        # the proof of an older challenge, sent again from elsewhere
        replay = Peer(43110, 'victim', None, v.nonce)
        rejoin(replay, b'victim')
        replay.pump(0.3)
        replay.send(AUTH_PROOF, v.key.proof(old))
        check(not replay.pump(0.5, PROP_LIST), 'moves: an old proof does not work')
        for who in (v, watcher):
            who.send(KEEPALIVE)
        moved = Peer(43110, 'victim', v.key, v.nonce)
        watcher.got.clear()
        rejoin(moved, b'victim')
        check(joined(moved) and moved.id == v.id, 'moves: the same key takes its session along and keeps the id')
        moved.send(CHAT_SEND, struct.pack('<IB', 7, 5) + b'still')
        watcher.pump(0.5)
        check(any(t == 0x61 and p == v.id and b'still' in b for t, p, b in watcher.got) and not watcher.has(PLAYER_REMOVE, v.id),
              'moves: the others see no difference')
        v.pump(0.1)  # what was on its way
        v.got.clear()
        v.pump(1.2)
        check(not v.got, 'moves: the old address gets nothing more')

        # a JOIN with another nonce that claims to come from a player's address
        live = moved
        live.nonce = 12345
        live.got.clear()
        rejoin(live, b'other')
        watcher.got.clear()
        live.send(KEEPALIVE)
        watcher.send(KEEPALIVE)
        watcher.pump(0.5)
        live.pump(0.2)
        check(not watcher.has(PLAYER_REMOVE) and not live.has(WELCOME), 'moves: a live session is not replaced from its own address')
        for _ in range(4):
            watcher.send(KEEPALIVE)
            watcher.pump(0.8)
        rejoin(live, b'other')
        check(joined(live), 'moves: a quiet one is (same port, program started again)')
        # a banned name with a player's nonce
        command(cmd, 'ban name badguy')
        for who in (watcher, live):
            who.send(KEEPALIVE)
        watcher.pump(0.1)  # what was on its way
        watcher.got.clear()
        rejoin(Peer(43110, 'badguy', None, live.nonce), b'badguy')
        watcher.pump(0.5)
        check(not watcher.has(PLAYER_REMOVE), 'moves: a banned name with their nonce kicks nobody')

        # --auth optional: a session without a key can't move, one with a key can
        plain, keyed = Peer(43111, 'plain'), Peer(43111, 'keyed', Key())
        check(plain.join() and keyed.join(), 'optional keys: both join')
        plain.send(KEEPALIVE)
        thief = Peer(43111, 'plain', Key(), plain.nonce)
        check(not thief.join(1) and not thief.has(WELCOME), "optional keys: a session without a key can't be taken over")
        keyed.pump(0.3)
        keyed.send(KEEPALIVE)
        moved = Peer(43111, 'keyed', keyed.key, keyed.nonce)
        check(moved.join() and moved.id == keyed.id, 'optional keys: one with a key can move')
        end = time.monotonic() + 7
        again = Peer(43111, 'plain', None, plain.nonce)
        while time.monotonic() < end and not again.has(PROP_LIST):
            again.join(1)
        check(again.has(PROP_LIST), 'optional keys: without one it joins again after the timeout')
    finally:
        srv.kill()
        srv2.kill()


def test_limits():
    srv, _ = server(43102, '--max-per-ip', '3')
    try:
        peers = [Peer(43102, f'p{i}', Key()) for i in range(4)]
        joined = [p.join(1) for p in peers]
        check(joined == [True, True, True, False] and peers[3].refusal() is not None, 'the 4th session from one address is refused')
        a, b = peers[:2]
        b.send(KEEPALIVE)  # or it times out while it listens
        b.got.clear()
        for i in range(1200):
            a.send(STATE, state())
            if i % 50 == 0:
                b.pump(0.001)
        b.pump(0.6)
        n = b.count(STATE, a.id)
        check(100 < n < 500, f'a STATE flood is cut ({n} of 1200 relayed)')
        time.sleep(2.2)
        for who in (a, b):
            who.send(KEEPALIVE)
        b.got.clear()
        for _ in range(60):
            a.send(STATE, state())
            b.pump(0.016)
        b.pump(0.3)
        n = b.count(STATE, a.id)
        check(n == 60, f'a client at 60 Hz loses nothing ({n} of 60)')
        c = Peer(43102, 'info')
        for i in range(300):
            c.send(INFO_REQ, struct.pack('<I', i) + bytes(16))
        c.pump(0.6)
        n = c.count(INFO)
        check(0 < n < 80, f'an INFO_REQ flood is cut ({n} of 300 answered)')
    finally:
        srv.kill()


def test_props():
    staff, player = Key(), Key()
    srv, _ = server(43103, roles=f'role Admin #ff0000\nplayer {staff.id} Admin - boss\n')
    try:
        a, p = Peer(43103, 'boss', staff), Peer(43103, 'visitor', player)
        check(a.join() and p.join(), 'staff and a visitor join')
        a.send(PROP_SET, prop())
        p.pump(0.5)
        check(p.has(PROP_SET), 'staff places a prop')
        pid = next(struct.unpack_from('<I', b)[0] for t, _, b in p.got if t == PROP_SET)
        a.pump(0.2)
        for who in (a, p):
            who.got.clear()
        p.send(PROP_SET, prop(path=b'/model/evil.pmd'))
        p.send(PROP_SET, prop(pid, b'/model/moved.pmd'))
        p.send(PROP_REMOVE, struct.pack('<I', pid))
        p.send(PROP_REMOVE, struct.pack('<I', 0))
        p.send(PROP_LAYOUT, bytes([1, 4]) + b'evil')
        a.pump(0.6)
        p.pump(0.3)
        check(not a.has(PROP_REMOVE) and not any(t == PROP_SET and b'/model/a.pmd' not in b for t, _, b in a.got),
              'a visitor cannot place, move or remove props')
        check(p.has(PROP_SET), "the visitor's game gets the prop back")
        a.send(PROP_REMOVE, struct.pack('<I', pid))
        p.pump(0.4)
        check(p.has(PROP_REMOVE), 'staff removes the prop')
    finally:
        srv.kill()


def refused(port, name, key):
    """The text of the ban refusal, None if they got in (they leave again)."""
    p = Peer(port, name, key)
    p.join(0.8)
    body = p.refusal()
    p.send(LEAVE)
    if body is None or body[0] != 4:
        return None
    return body[2:2 + body[1]].decode() if len(body) > 1 else ''


def test_bans():
    now, old, short, over = int(time.time()), Key(), Key(), Key()
    lines = [f'1\t-\t-\t{now}\told\t{old.id}',  # a line from before bans could end
             f'2\t-\t-\t{now}\tshort\t{short.id}\t{now + 6}\t0\tsam',
             f'3\t-\t-\t{now - 100}\tover\t{over.id}\t{now - 10}\t0\t',
             f'4\t-\toldname\t{now}\t']
    srv, cmd = server(43104, bans='\n'.join(lines) + '\n')
    path = os.path.join(os.path.dirname(cmd), '_bans.txt')

    def saved():
        with open(path) as f:
            return [x.rstrip('\n').split('\t') for x in f if not x.startswith('#')]

    try:
        check(refused(43104, 'short', short) == 'short (ends in 1 min)', 'a timed ban is refused and says when it ends')
        check(refused(43104, 'old', old) == 'old', 'a ban from an old file is permanent')
        check(refused(43104, 'OldName', Key()) == '', 'a name ban from an old file still works')
        check(refused(43104, 'over', over) is None, 'a ban that ended while the server was off is gone')
        time.sleep(max(0, now + 7.5 - time.time()))
        check(refused(43104, 'short', short) is None, 'a timed ban ends by itself')
        check([b[0] for b in saved()] == ['1', '4'], 'ended bans leave the file')

        bob, eve = Peer(43104, 'bob', Key()), Peer(43104, 'eve', Key())
        check(bob.join() and eve.join(), 'two players from one address')
        command(cmd, f'ban {bob.id} 3d ramming')
        bob.pump(0.3)
        eve.pump(0.3)
        check(any(t == PLAYER_REMOVE and p == bob.id and b'ramming (ends in 3 d)' in b for t, p, b in bob.got),
              'ban by id: they are told the reason and the time')
        check(not any(t == PLAYER_REMOVE and p == eve.id for t, p, _ in eve.got), 'others at that address stay on')
        ban = saved()[-1]
        check(ban[5] == bob.key.id and ban[2] == '-' and ban[8] == 'bob' and int(ban[6]) - int(ban[3]) == 3 * 86400
              and int(ban[7]) - int(ban[3]) == 86400, 'ban by id: key for 3 days, address for 1, no name')
        check(refused(43104, 'new', Key()) == 'ramming (ends in 3 d)', 'a new key from that address is refused')
        command(cmd, f'unban {ban[0]}')
        check(refused(43104, 'bob', bob.key) is None, 'unban lets them back in')

        for line, secs, reason in ((f'ban key {bob.key.id} no time', 0, 'no time'), ('ban ip 192.0.2.7', 7 * 86400, ''),
                                   ('ban ip 192.0.2.8 perm bot', 0, 'bot'), ('ban name nasty 2w', 14 * 86400, ''),
                                   ('ban name nasty2 5 times', 0, '5 times')):
            command(cmd, line)
            ban = saved()[-1]
            until = int(ban[6])
            check((until - int(ban[3]) if until else 0) == secs and ban[4] == reason, f"'{line.replace(bob.key.id, '<key>')}'")
    finally:
        srv.kill()


def test_synced_roles():
    a_key, b_key = Key(), Key()
    base = '# opentruck roles\nrole Owner #ff8c1a\nrole Tester #40c0ff\n'
    srv, cmd = server(43105, synced=base + f'player {a_key.id} Owner - Boss\nplayer {b_key.id} Owner - Bee\n',
                      roles=f'role Helper #00ff00\nplayer {b_key.id} Helper - bee\n')
    path = os.path.join(os.path.dirname(cmd), '_roles_synced.txt')

    def role(peer, of):  # the last PLAYER_ROLE about `of`
        got = [b for t, p, b in peer.got if t == 0x42 and p == of]
        return got[-1][9:9 + got[-1][8]].decode() if got else None

    def placed(peer):
        peer.got.clear()
        peer.send(PROP_SET, prop())
        peer.pump(0.4)
        return peer.has(PROP_SET)

    def wait(peer, others, want):
        end = time.monotonic() + 8
        while time.monotonic() < end and role(peer, peer.id) != want:
            for p in others:
                p.send(KEEPALIVE)
            peer.pump(0.3)
        return role(peer, peer.id) == want

    try:
        a, b = Peer(43105, 'a', a_key), Peer(43105, 'b', b_key)
        check(a.join() and b.join(), 'synced roles: two players join')
        a.pump(0.4)
        check(role(a, a.id) == 'Owner', 'a synced role counts')
        check(role(a, b.id) == 'Helper', '_roles.txt wins over the synced list')
        check(placed(a), 'a synced Owner may place props')
        with open(path + '.new', 'w') as f:
            f.write(base + f'player {a_key.id} Tester - Boss\n')
        os.replace(path + '.new', path)
        check(wait(a, (a, b), 'Tester'), 'a changed list counts without a restart')
        os.remove(path)
        check(wait(a, (a, b), ''), 'no list: the role is gone')
        with open(os.path.join(os.path.dirname(cmd), '_roles.txt')) as f:
            check('Tester' not in f.read(), 'synced roles are not written to _roles.txt')
    finally:
        srv.kill()


def test_allowlist():
    friend, late, stranger = Key(), Key(), Key()
    srv, cmd = server(43106, '--allowlist', 'on', allowed=f'# mine\n{friend.id.upper()} Friend\nnot a key\n')
    path = os.path.join(os.path.dirname(cmd), '_allowlist.txt')

    def told(name, key):
        p = Peer(43106, name, key)
        p.pump(0) if p.join(0.8) else None
        return p, (p.refusal() or b'')[2:].decode()

    try:
        a, _ = told('friend', friend)
        check(a.has(PROP_LIST), 'allowlist: a listed key gets in')
        s, text = told('stranger', stranger)
        check(not s.has(PROP_LIST) and stranger.id in text, 'allowlist: others are refused and told their key')
        check(not Peer(43106, 'nokey').join(0.5), 'allowlist: no key, no entry')
        a.send(KEEPALIVE)
        command(cmd, f'allow {late.id} Late Larry')
        b, _ = told('late', late)
        check(b.has(PROP_LIST), 'allow <key> lets someone in')
        with open(path) as f:
            text = f.read()
        check(f'{friend.id} Friend\n' in text and f'{late.id} Late Larry\n' in text, 'allowlist: the file keeps keys and names')
        a.send(KEEPALIVE)
        b.send(KEEPALIVE)
        command(cmd, f'disallow {b.id}')
        b.pump(0.3)
        a.pump(0.1)
        check(b.has(PLAYER_REMOVE, b.id) and not a.has(PLAYER_REMOVE, a.id), 'disallow removes them, the others stay')
        with open(path, 'w') as f:  # by hand, while the server runs
            f.write(f'{stranger.id} Stranger\n')
        end = time.monotonic() + 8
        while time.monotonic() < end and not a.has(PLAYER_REMOVE, a.id):
            a.send(KEEPALIVE)
            a.pump(0.3)
        check(a.has(PLAYER_REMOVE, a.id), 'a changed file counts without a restart')
        s, _ = told('stranger', stranger)
        check(s.has(PROP_LIST), 'and lets the new ones in')
    finally:
        srv.kill()
    bad = subprocess.run([EXE, '--config', 'off', '--port', '43107', '--allowlist', 'on', '--auth', 'optional'], capture_output=True, timeout=5)
    check(bad.returncode == 2, '--allowlist on with --auth optional does not start')


def test_mutes():
    timed, forever, free = Key(), Key(), Key()
    srv, cmd = server(43108)
    tmp = os.path.dirname(cmd)

    def muted(name, key):
        """True if the server says they are muted when they talk."""
        p = Peer(43108, name, key)
        check(p.join(), f'mutes: {name} joins')
        p.send(CHAT_SEND, struct.pack('<IB', 1, 5) + b'hello')
        p.pump(0.4)
        return any(t == 0x61 and b'You are muted' in b for t, _, b in p.got), p

    try:
        peers = [Peer(43108, n, k) for n, k in (('timed', timed), ('forever', forever))]
        check(all(p.join() for p in peers), 'mutes: two players join')
        with open(cmd + '.new', 'w') as f:
            f.write(f'mute {peers[0].id} 30\nmute {peers[1].id} 0\n')
        os.replace(cmd + '.new', cmd)
        time.sleep(0.9)
        srv.kill()
        srv.wait()
        with open(os.path.join(tmp, '_mutes.txt'), 'a') as f:
            f.write(f'{free.id}\t-\t{int(time.time()) - 5}\tfree\n')
        srv, _ = server(43108, tmp=tmp)
        check(muted('timed', timed)[0], 'a timed mute holds after a restart')
        was, p = muted('forever', forever)
        check(was, 'so does one without an end')
        check(not muted('free', free)[0], 'a mute that ended while the server was off is gone')
        p.send(LEAVE)
        command(cmd, f'unmute {forever.id}')
        check(not muted('forever', forever)[0], 'unmute <key> works while they are offline')
        with open(os.path.join(tmp, '_mutes.txt')) as f:
            keys = [x.split('\t')[0] for x in f if not x.startswith('#')]
        check(keys == [timed.id], 'only the running mute is left in the file')
    finally:
        srv.kill()


only = sys.argv[2:]  # names of the tests to run, default all
threads = [threading.Thread(target=t) for t in (test_auth, test_moves, test_limits, test_props, test_bans, test_synced_roles, test_allowlist, test_mutes)
           if not only or t.__name__ in only]
crashed = []
threading.excepthook = lambda e: (crashed.append(e), sys.__excepthook__(e.exc_type, e.exc_value, e.exc_traceback))
for t in threads:
    t.start()
for t in threads:
    t.join()
for p, tmp in started:
    p.wait()
    if fails or crashed:
        print('server folder:', tmp)
    else:
        shutil.rmtree(tmp, ignore_errors=True)
print(f'{len(fails)} failed' + (f', {len(crashed)} crashed' if crashed else ''))
sys.exit(len(fails) + len(crashed))
