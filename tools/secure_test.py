#!/usr/bin/env python3
"""The secure login against a real server (shared/PROTOCOL.md "Secure login"): who gets in, relayed logins, fakes, repeats, lost and
broken packets, and players with the old login next to it. Stdlib only, starts its own servers on 43120..43129 (about 30 s).

  python -I tools/secure_test.py [server exe [test_login ...]]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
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
from otkey import Key  # noqa: E402
from otsecure import BadServer, SecureLogin, JF_ENCRYPT, JF_SECURE, SECURE_AUTH, SECURE_HELLO, SECURE_RETRY  # noqa: E402

EXE = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
JOIN, WELCOME, REFUSE, LEAVE, KEEPALIVE, PLAYER_ADD, PLAYER_REMOVE = 1, 2, 3, 4, 5, 6, 7
STATE, ACCESSORIES, PROP_LIST, SERVER_TEXT, CHAT_SEND, CHAT_ACK, CHAT_MSG = 0x10, 0x11, 0x16, 0x18, 0x60, 0x62, 0x61
AUTH_CHALLENGE, AUTH_PROOF = 0x40, 0x41
HDR = struct.Struct('<HBBIHH')
fails, lock, started = [], threading.Lock(), []


def check(ok, what):
    with lock:
        print('PASS' if ok else 'FAIL', what, flush=True)
        if not ok:
            fails.append(what)


class Server:
    def __init__(self, port, *args, folder=None, files=None):
        self.port, self.folder = port, folder or tempfile.mkdtemp(prefix='ot_secure_')
        for name, text in (files or {}).items():
            with open(os.path.join(self.folder, name), 'w') as f:
                f.write(text)
        self.log = os.path.join(self.folder, 'server.log')
        with open(self.log, 'a') as out:
            self.p = subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--http', 'off', '--plugins', 'off', '--public-map', 'off',
                                       '--layouts', self.folder, '--cmd', os.path.join(self.folder, 'cmd.txt'), *args], stdout=out, stderr=out)
        started.append(self)
        for _ in range(100):  # with a password it needs a moment
            if 'secure login: o' in self.text() or self.p.poll() is not None:
                break
            time.sleep(0.05)

    def text(self):
        with open(self.log, errors='replace') as f:
            return f.read()

    def cmd(self, line):
        with open(os.path.join(self.folder, 'cmd.new'), 'w') as f:
            f.write(line + '\n')
        os.replace(os.path.join(self.folder, 'cmd.new'), os.path.join(self.folder, 'cmd.txt'))
        time.sleep(0.8)

    def stop(self):
        self.p.kill()
        self.p.wait()


class Player:
    """A client with the secure login. lose: function(type, body, sealed) -> True = that packet never came."""

    def __init__(self, port, name, key=None, lose=None, ip='127.0.0.1', **login):
        self.srv = ('127.0.0.1', port)
        self.login = SecureLogin(key or Key(), name.encode(), **login)
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        self.s.bind((ip, 0))
        self.s.settimeout(0.02)
        self.id, self.seq, self.got, self.plain, self.lose, self.raw = 0, 0, [], [], lose, []

    def head(self, typ):
        self.seq += 1
        return HDR.pack(0x544F, 1, typ, self.seq, self.id, 0)

    def send_plain(self, typ, body=b''):
        self.s.sendto(self.head(typ) + body, self.srv)

    def send(self, typ, body=b''):
        packet = self.login.seal(self.head(typ) + body)
        self.s.sendto(packet, self.srv)
        return packet

    def pump(self, secs, until=None):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                d = self.s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            self.raw.append(d)
            typ, body = d[3], d[12:]
            opened = self.login.open(d)
            if opened is None:
                if self.lose and self.lose(typ, body, False):
                    continue
                self.plain.append((typ, body))
                answer = self.login.answer(typ, body) if typ in (SECURE_RETRY, SECURE_HELLO) else None
                if answer:
                    self.send_plain(*answer)
                found = {typ}
            else:
                found = set()
                for packet in opened:
                    typ, _, pid = HDR.unpack_from(packet)[2:5]
                    if self.lose and self.lose(typ, packet[12:], True):
                        continue
                    self.got.append((typ, pid, packet[12:]))
                    found.add(typ)
                    if typ == WELCOME:
                        self.id = pid
            if until and until in found:
                return True
        return False

    def join(self, secs=2.0):
        """True = in (the prop list came, sealed)."""
        for _ in range(3):
            if self.login.auth:
                self.send_plain(SECURE_AUTH, self.login.auth)
            else:
                self.send_plain(JOIN, self.login.join())
            if self.pump(secs / 3, PROP_LIST) and self.id:
                return True
        return False

    def has(self, typ, pid=None):
        return any(t == typ and pid in (None, p) for t, p, _ in self.got)

    def refusal(self):
        return next((b for t, _, b in self.got if t == REFUSE), None) or next((b for t, b in self.plain if t == REFUSE), None)

    def alive(self):
        """Does the server still take our sealed packets? Chat gets an ack."""
        number = random.getrandbits(31)
        self.send(CHAT_SEND, struct.pack('<IB', number, 2) + b'hi')
        self.pump(0.5, CHAT_ACK)
        return any(t == CHAT_ACK and b[:4] == struct.pack('<I', number) for t, _, b in self.got)


class OldPlayer:
    """The login from before."""

    def __init__(self, port, name, key, nonce=None, sock=None):
        self.srv, self.name, self.key, self.nonce = ('127.0.0.1', port), name.encode(), key, nonce or random.getrandbits(31) | 1
        self.s = sock or socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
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
            typ, pid, body = d[3], struct.unpack_from('<H', d, 8)[0], d[12:]
            self.got.append((typ, pid, body))
            if typ == WELCOME:
                self.id = pid
            if typ == AUTH_CHALLENGE and self.key:
                self.send(AUTH_PROOF, self.key.proof(body))
            if typ == until:
                return True
        return False

    def join(self, secs=1.5):
        self.send(JOIN, struct.pack('<IHB', self.nonce, 1, len(self.name)) + self.name + b'\0')
        return self.pump(secs, PROP_LIST)

    has, refusal = Player.has, lambda self: next((b for t, _, b in self.got if t == REFUSE), None)


def test_login():
    srv = Server(43120, '--max-per-ip', '0')
    a, b = Player(43120, 'anna'), Player(43120, 'ben')
    check(a.join() and b.join(), 'login: two players get in')
    a.pump(0.3)
    check(a.has(PLAYER_ADD, b.id), 'login: they hear about each other')
    check({t for t, _ in a.plain} == {SECURE_RETRY, SECURE_HELLO}, 'login: only the first two answers come without a seal')
    check(a.alive(), 'login: chat works')
    old = OldPlayer(43120, 'olga', Key())
    check(old.join(), 'login: a player with the old login gets in too')
    a.pump(0.3)
    old.pump(0.3)
    check(a.has(PLAYER_ADD, old.id) and old.has(PLAYER_ADD, a.id), 'login: both kinds hear about each other')
    state = struct.pack('<IB3d4f3ffffI', 5, 4, 1.0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    a.send(STATE, state), old.send(STATE, state)
    a.pump(0.3), old.pump(0.3)
    check(a.has(STATE, old.id) and old.has(STATE, a.id), 'login: and see each other drive')
    entries = [b'/def/vehicle/truck/peterbilt.389/accessory/%03d/%s.sii' % (i, b'x' * 40) for i in range(100)]
    part, size = [], 0
    while size + 1 + len(entries[0]) <= 1200 - 12 - 8:
        part.append(entries.pop(0))
        size += 1 + len(part[-1])
    left = 1200 - 12 - 8 - size
    for i, more in enumerate((left // 2, left - left // 2)):
        part[i] = part[i][:-4] + b'y' * more + b'.sii'
    old.send(ACCESSORIES, struct.pack('<IBBBB', 7, 0, 0, 1, len(part)) + b''.join(bytes([len(e)]) + e for e in part))
    a.pump(0.5, ACCESSORIES)
    whole = [b for t, p, b in a.got if t == ACCESSORIES and p == old.id]
    check(whole and len(whole[0]) == 1188 and whole[0].count(b'.sii') == len(part), 'login: a full 1200 byte packet from the old player arrives in one piece')
    check(max(map(len, a.raw)) <= 1200, 'login: no packet over 1200 bytes')
    srv.cmd('kick %d bye' % a.id)
    a.pump(0.5)
    check(any(t == PLAYER_REMOVE and p == a.id and b'bye' in b for t, p, b in a.got), 'login: a kick comes sealed')
    a.got.clear()
    a.send(KEEPALIVE)
    a.pump(1.3)
    a.send(KEEPALIVE)
    a.pump(0.5)
    check(a.has(PLAYER_REMOVE, a.id), 'login: and again if it got lost')
    again = Player(43120, 'anna2', a.login.key)
    check(not again.join() and again.refusal()[0] == 5, 'login: the kicked key stays out with a new session')
    b.send(LEAVE)
    old.pump(0.4)
    check(old.has(PLAYER_REMOVE, b.id), 'login: leaving works')


def test_encrypted():
    """What somebody on the way can read."""
    srv = Server(43129, '--max-per-ip', '0')
    new = Player(43129, 'nina')
    before = Player(43129, 'bert', flags=JF_SECURE)  # a client with the secure login from before the encryption
    check(new.join() and new.login.encrypted, 'encrypted: a new client and server agree on it')
    check(before.join() and not before.login.encrypted and before.alive(), 'encrypted: a client from before still gets in, without it')
    talker = Player(43129, 'somebody-with-a-name')
    check(talker.join() and talker.alive(), 'encrypted: a third one')
    text = b'meet me at the red barn'
    sent = talker.send(CHAT_SEND, struct.pack('<IB', 0x7FFFFFFF, len(text)) + text)
    new.pump(0.4), before.pump(0.4)
    both = (new, before)
    check(all(any(t == CHAT_MSG and text in b for t, _, b in p.got) for p in both), 'encrypted: both get the chat')
    check(all(any(t == PLAYER_ADD and b'somebody-with-a-name' in b for t, _, b in p.got) for p in both), 'encrypted: and the name')
    check(text not in sent, "encrypted: the chat can't be read on the way to the server")
    for part, what in ((text, 'the chat'), (b'somebody-with-a-name', 'the name')):
        seen = [any(part in raw for raw in p.raw) for p in both]
        check(seen == [False, True], "encrypted: %s can't be read on the way to the new client, on the way to the old one it can" % what)
    srv.cmd('secure')
    check('3 of 3 players use it, 2 encrypted' in srv.text(), 'encrypted: the host sees how many')
    for p, other in ((new, before), (before, new)):  # a packet sealed the other way isn't taken
        p.login.encrypted = not p.login.encrypted
        check(not p.alive(), 'encrypted: a packet sealed the other way does nothing')
        p.login.encrypted = not p.login.encrypted
        check(p.alive() and other.alive(), 'encrypted: and harms nobody')
    # somebody on the way takes the flag out of the JOIN: the server then signs another JOIN than the client's
    victim = Player(43129, 'vera')
    whole = victim.login.head
    victim.login.head = whole[:-1] + bytes([whole[-1] & ~JF_ENCRYPT])
    real = victim.login.answer
    def on_the_way(typ, body):
        if typ == SECURE_HELLO:
            victim.login.head = whole
        return real(typ, body)
    victim.login.answer = on_the_way
    try:
        victim.join()
        check(False, 'encrypted: taken out of the JOIN')
    except BadServer as why:
        check(str(why) == 'signature', "encrypted: nobody on the way can take it out of the JOIN")


def test_lost():
    Server(43121, '--max-per-ip', '0')
    for lost, name in ((SECURE_RETRY, 'SECURE_RETRY'), (SECURE_HELLO, 'SECURE_HELLO'), (WELCOME, 'WELCOME')):
        left = [1]

        def lose(typ, body, sealed, lost=lost, left=left):
            if typ == lost and left[0]:
                left[0] -= 1
                return True
        p = Player(43121, 'lossy', lose=lose)
        ok = p.join(1)
        p.pump(0.3)
        if not p.id:  # the prop list made it, WELCOME not: say it again
            p.send_plain(SECURE_AUTH, p.login.auth)
            p.pump(0.5, WELCOME)
        check(not left[0] and p.id and p.alive(), 'lost: a lost %s heals' % name)
    rnd = random.Random(4)
    inside = 0
    for i in range(8):
        p = Player(43121, 'bad%d' % i, lose=lambda *_: rnd.random() < 0.4)
        real, p.s_send = p.s, None
        for _ in range(12):
            if p.join(0.6):
                break
        inside += bool(p.id)
    check(inside == 8, 'lost: 8 of 8 get in at 40 %% loss (%d)' % inside)


def test_fakes():
    srv = Server(43122, '--max-per-ip', '0')
    a = Player(43122, 'anna')
    check(a.join(), 'fakes: a player is in')
    a.pump(0.3)
    a.send_plain(LEAVE)  # what anybody can send in their name
    a.send_plain(CHAT_SEND, struct.pack('<IB', 77, 2) + b'no')
    a.pump(0.5)
    check(not any(t == CHAT_ACK and b[:4] == struct.pack('<I', 77) for t, _, b in a.got) and a.alive(), 'fakes: packets without a seal do nothing')
    packet = a.send(CHAT_SEND, struct.pack('<IB', 78, 2) + b'me')
    a.pump(0.4)
    a.got.clear()
    for _ in range(3):
        a.s.sendto(packet, a.srv)
    a.pump(0.4)
    check(not a.has(CHAT_ACK) and not a.has(CHAT_MSG), 'fakes: a repeated packet does nothing')
    rnd = random.Random(1)
    a.got.clear()
    for _ in range(300):
        fresh = bytearray(a.login.seal(a.head(LEAVE)))
        fresh[rnd.randrange(3 if rnd.random() < .5 else 0, len(fresh))] ^= 1 << rnd.randrange(8)
        if rnd.random() < .3:
            fresh = fresh[:rnd.randrange(len(fresh))]
        if fresh[3:4] not in (b'\x01', b'\x08'):
            a.s.sendto(bytes(fresh), a.srv)
    check(a.alive(), 'fakes: 300 changed or cut packets do nothing')
    # JOINs in their name: the plain one, one with their nonce, one with the new login
    old = OldPlayer(43122, 'x', Key(), a.login.nonce, a.s)
    old.join(0.3)
    a.send_plain(JOIN, SecureLogin(Key(), b'thief', a.login.nonce).join())
    check(a.alive(), "fakes: a JOIN in their name doesn't end their session")
    other = OldPlayer(43122, 'thief', Key(), a.login.nonce)
    other.join(0.5)
    check(a.alive() and 'took over' not in srv.text(), "fakes: nor does one with their nonce from elsewhere")
    thief = Player(43122, 'thief', nonce=a.login.nonce)
    check(thief.join() and thief.id != a.id and a.alive(), 'fakes: another key with the same nonce is somebody else')
    moved = Player(43122, 'anna', a.login.key, nonce=a.login.nonce)
    check(moved.join() and moved.id == a.id and moved.alive(), 'fakes: the same key from a new address keeps its id')
    a.got.clear()
    a.send(CHAT_SEND, struct.pack('<IB', 79, 2) + b'me')
    a.pump(0.4)
    check(not a.has(CHAT_ACK), 'fakes: and the old address is closed')
    # broken logins
    before = srv.text().count('joined from')
    for cut in range(0, 95, 3):
        p = SecureLogin(Key(), b'cut')
        a.send_plain(JOIN, p.join()[:cut])
    c = Player(43122, 'cut')
    c.send_plain(JOIN, c.login.join())
    c.pump(0.5, SECURE_RETRY)
    c.pump(0.5, SECURE_HELLO)
    d = Player(43122, 'bits')
    real_answer = d.login.answer
    d.login.answer = lambda t, b: real_answer(t, b) if t == SECURE_RETRY else None
    d.send_plain(JOIN, d.login.join())
    d.pump(0.6, SECURE_HELLO)
    good = real_answer(*d.plain[-1])[1]
    for i in range(6):
        bad = bytearray(good)
        bad[rnd.randrange(len(bad))] ^= 1
        d.send_plain(SECURE_AUTH, bytes(bad))
    d.send_plain(SECURE_AUTH, good[:80])
    d.pump(0.3)
    check(not d.got and srv.p.poll() is None, 'fakes: a changed or cut SECURE_AUTH gets no answer')
    d.send_plain(SECURE_AUTH, good)
    check(d.pump(1, WELCOME), "fakes: and doesn't spoil the good one after it")
    check(srv.text().count('joined from') - before <= 2, 'fakes: no broken JOIN made a player')
    wrong = Player(43122, 'nocookie')
    for _ in range(3):
        wrong.login.cookie = os.urandom(16)
        wrong.s.sendto(wrong.head(JOIN) + wrong.login.join(), wrong.srv)
        time.sleep(0.05)
    wrong.login.answer = lambda *_: None
    wrong.pump(0.4)
    check({t for t, _ in wrong.plain} == {SECURE_RETRY}, 'fakes: a made up cookie only gets a new one')
    sent = len(wrong.login.join()) + 12
    check(all(len(d) < sent for d in wrong.raw), 'fakes: the answer is smaller than the JOIN')


def test_old_login():
    """What a bad server or somebody on the way could do with the old login."""
    srv = Server(43123, '--max-per-ip', '0')
    key = Key()
    before = OldPlayer(43123, 'vic', key)
    check(before.join(), 'old login: works for a key that never used the new one')
    before.send(LEAVE)
    before.pump(0.2)
    p = Player(43123, 'vic', key)
    check(p.join(), 'old login: the player updates and uses the new one')
    p.send(LEAVE)
    p.pump(0.2)
    # the bad server passes our server's challenge on to the player, who signs it for the old login
    relay = OldPlayer(43123, 'vic', key)
    check(not relay.join() and relay.refusal() and b'Update opentruck' in relay.refusal(), 'old login: from then on a relayed one is refused')
    srv.stop()
    again = Server(43123, '--max-per-ip', '0', folder=srv.folder)
    relay = OldPlayer(43123, 'vic', key)
    check(not relay.join(), 'old login: also after a restart')
    known = Player(43123, 'vic', key, server_key=p.login.found_key)
    check(known.join(), 'old login: the server has the same key after a restart')
    again.cmd('secure forget ' + key.id)
    known.send(LEAVE)
    check(OldPlayer(43123, 'vic', key).join(), 'old login: the host can open it again for a key')
    # the new login passed on: only the real server can finish it
    other = Server(43124)
    q = Player(43124, 'vic', key, server_key=p.login.found_key)
    try:
        q.join()
        check(False, 'relay: another server than the known one')
    except BadServer as why:
        check(str(why) == 'another key', 'relay: a client that knows the server notices another one')
    # a bad server B that shows its own key and passes the login on: the signature is for B
    victim, bad = SecureLogin(key, b'vic'), Player(43123, 'vic')
    bad.send_plain(JOIN, bad.login.join())
    bad.login.answer = (lambda real: lambda t, b: real(t, b) if t == SECURE_RETRY else None)(bad.login.answer)
    bad.pump(1, SECURE_HELLO)
    real_hello = bad.plain[-1][1]
    try:  # the hello of the real server doesn't fit the victim's JOIN
        victim.answer(SECURE_HELLO, real_hello)
        check(False, "relay: a hello for another JOIN")
    except BadServer as why:
        check(str(why) == 'signature', "relay: a hello made for another JOIN doesn't check out")
    other.stop()


def test_modes():
    srv = Server(43125, '--auth', 'secure', '--max-per-ip', '0')
    old = OldPlayer(43125, 'olga', Key())
    check(not old.join() and b'Update opentruck' in (old.refusal() or b''), 'modes: --auth secure tells old clients to update')
    p = Player(43125, 'anna')
    check(p.join(), 'modes: and lets new ones in')
    srv.stop()
    key_file = os.path.join(srv.folder, '_server.key')
    with open(key_file) as f:
        text = f.read()
    check(text.split('\n')[1] not in srv.text() and len(text.split('\n')[1]) == 64, 'modes: the key is in the file and not in the log')
    if os.name == 'nt':
        rights = subprocess.run(['icacls', key_file], capture_output=True, text=True).stdout
        check('Users:' not in rights and 'Everyone' not in rights and '(I)' not in rights, 'modes: other accounts on the PC have no rights to it')
    else:
        check(os.stat(key_file).st_mode & 0o077 == 0, 'modes: other accounts on the PC have no rights to it')
    with open(key_file, 'w') as f:
        f.write(text[:50])
    broken = Server(43125, folder=srv.folder)
    time.sleep(0.5)
    with open(key_file) as f:
        check(broken.p.poll() is not None and f.read() == text[:50], 'modes: a damaged key stops the server and is left alone')
    ban_key, listed = Key(), Key()
    srv = Server(43126, '--allowlist', 'on', '--max-per-ip', '0', files={'_allowlist.txt': '%s anna\n%s bad\n' % (listed.id, ban_key.id)})
    srv.cmd('ban key %s perm be nice' % ban_key.id)
    p = Player(43126, 'bad', ban_key)
    check(not p.join() and p.refusal()[0] == 4 and b'be nice' in p.refusal(), 'modes: a banned key is refused, with the reason')
    check(any(t == REFUSE for t, _, _ in p.got), 'modes: that answer is sealed')
    p = Player(43126, 'stranger')
    check(not p.join() and p.refusal()[0] == 5, 'modes: so is one that is not on the allowlist')
    check(Player(43126, 'anna', listed).join(), 'modes: a listed one gets in')


def test_password():
    def slow(password):
        def make(salt, kb, passes):
            out = subprocess.run([EXE, '--config', 'off', '--password-key', password, '%s:%d:%d' % (salt.hex(), kb, passes)], capture_output=True, text=True)
            seen.append(kb)
            return bytes.fromhex(out.stdout)
        return make
    seen = []
    Server(43127, '--password', 'open sesame', '--max-per-ip', '0')
    p = Player(43127, 'anna', password=slow('open sesame'))
    check(p.join(4) and seen == [65536], 'password: the right one gets in, with 64 MB')
    p = Player(43127, 'ben', password=slow('wrong'))
    check(not p.join(3) and p.refusal()[0] == 7, 'password: a wrong one is refused')
    p = Player(43127, 'cid')
    check(not p.join() and p.refusal() and b'password' in p.refusal(), "password: clients that can't do passwords are told")


def test_flood():
    srv = Server(43128, '--max-per-ip', '0')
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for _ in range(100):  # without a cookie nothing is remembered, whatever address they claim
        s.sendto(HDR.pack(0x544F, 1, JOIN, 1, 0, 0) + SecureLogin(Key(b'k' * 32), b'flood').join(), ('127.0.0.1', 43128))
    time.sleep(1.2)
    half = []
    for i in range(25):  # with a cookie, but they never finish
        p = Player(43128, 'half%d' % i, Key(b'k' * 32))
        real = p.login.answer
        p.login.answer = lambda t, b, real=real: real(t, b) if t == SECURE_RETRY else None
        p.send_plain(JOIN, p.login.join())
        p.pump(0.25, SECURE_RETRY)
        half.append(p)
    p = Player(43128, 'late', ip='127.0.0.2')
    check(p.join(), 'flood: somebody from another address still gets in')
    time.sleep(10.5)
    check(Player(43128, 'later').join(), 'flood: and the same address again once they timed out')
    check(srv.p.poll() is None, 'flood: the server is fine')


def main():
    tests = [test_login, test_encrypted, test_lost, test_fakes, test_old_login, test_modes, test_password, test_flood]
    if sys.argv[2:]:
        tests = [t for t in tests if t.__name__ in sys.argv[2:]]

    def run(test):
        try:
            test()
        except Exception as why:
            import traceback
            traceback.print_exc()
            check(False, '%s stopped: %r' % (test.__name__, why))
    threads = [threading.Thread(target=run, args=(t,)) for t in tests]
    [t.start() for t in threads]
    [t.join() for t in threads]
    for srv in started:
        if srv.p.poll() is None:
            srv.stop()
        if not fails:
            shutil.rmtree(srv.folder, ignore_errors=True)
    print('%d failed' % len(fails))
    sys.exit(len(fails))


if __name__ == '__main__':
    main()
