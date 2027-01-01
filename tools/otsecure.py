"""The secure login (shared/PROTOCOL.md "Secure login") for the Python clients, written from the spec and not from secure.h, so
the tests notice when the two don't agree. Stdlib only, slow, not constant time: for tests.

  login = SecureLogin(key, name, nonce)
  login.join()                   JOIN body
  login.answer(type, body)       what to send for a SECURE_RETRY / SECURE_HELLO: (type, body) or None
  login.seal(packet), login.open(packet)      after SECURE_AUTH; open gives None for a fake, or a list of packets
"""
import hashlib
import os
import struct

from otkey import Key, P, L, B, _add, _mul, _pack, _hash_int, D

SECURE_RETRY, SECURE_HELLO, SECURE_AUTH, SPLIT = 0x43, 0x44, 0x45, 0x46
JOIN = 0x01
JF_PASSWORD, JF_SECURE, JF_ENCRYPT = 1, 2, 4
HF_ENCRYPT = 1
NAME = b'opentruck-secure-v1'
MASK = 0xFFFFFFFF


def x25519(secret, public):
    k = int.from_bytes(secret, 'little') & ((1 << 255) - 8) | 1 << 254
    u = int.from_bytes(public, 'little') & ((1 << 255) - 1)
    x2, z2, x3, z3, swap = 1, 0, u, 1, 0
    for t in reversed(range(255)):
        bit = k >> t & 1
        if swap ^ bit:
            x2, x3, z2, z3 = x3, x2, z3, z2
        swap = bit
        a, b, c, d = x2 + z2, x2 - z2, x3 + z3, x3 - z3
        aa, bb, da, cb = a * a % P, b * b % P, d * a % P, c * b % P
        e = aa - bb
        x3, z3 = (da + cb) ** 2 % P, u * (da - cb) ** 2 % P
        x2, z2 = aa * bb % P, e * (aa + 121665 * e) % P
    if swap:
        x2, z2 = x3, z3
    return (x2 * pow(z2, P - 2, P) % P).to_bytes(32, 'little')


def _rounds(s):
    def quarter(a, b, c, d):
        s[a] = s[a] + s[b] & MASK; v = s[d] ^ s[a]; s[d] = (v << 16 | v >> 16) & MASK
        s[c] = s[c] + s[d] & MASK; v = s[b] ^ s[c]; s[b] = (v << 12 | v >> 20) & MASK
        s[a] = s[a] + s[b] & MASK; v = s[d] ^ s[a]; s[d] = (v << 8 | v >> 24) & MASK
        s[c] = s[c] + s[d] & MASK; v = s[b] ^ s[c]; s[b] = (v << 7 | v >> 25) & MASK
    for _ in range(10):
        quarter(0, 4, 8, 12); quarter(1, 5, 9, 13); quarter(2, 6, 10, 14); quarter(3, 7, 11, 15)
        quarter(0, 5, 10, 15); quarter(1, 6, 11, 12); quarter(2, 7, 8, 13); quarter(3, 4, 9, 14)


def _state(key, rest):
    return list(struct.unpack('<4I', b'expand 32-byte k') + struct.unpack('<8I', key) + struct.unpack('<4I', rest))


def _block(key, counter, nonce8):
    start = _state(key, struct.pack('<Q', counter) + nonce8)
    s = list(start)
    _rounds(s)
    return struct.pack('<16I', *((a + b) & MASK for a, b in zip(s, start)))


def _hchacha(key, nonce16):
    s = _state(key, nonce16)
    _rounds(s)
    return struct.pack('<8I', *s[:4], *s[12:])


def _poly1305(key, data):
    r, s = int.from_bytes(key[:16], 'little') & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF, int.from_bytes(key[16:], 'little')
    a, p = 0, (1 << 130) - 5
    for i in range(0, len(data), 16):
        a = (a + int.from_bytes(data[i:i + 16] + b'\1', 'little')) * r % p
    return (a + s & (1 << 128) - 1).to_bytes(16, 'little')


def aead(key, nonce24, ad, text):
    """(the text en- or decrypted, the tag over `text` as cipher text): XChaCha20-Poly1305 as in RFC 8439 / draft-irtf-cfrg-xchacha."""
    sub = _hchacha(key, nonce24[:16])
    stream = b''.join(_block(sub, 1 + i, nonce24[16:]) for i in range((len(text) + 63) // 64))
    out = bytes(a ^ b for a, b in zip(text, stream))
    mac_key = _block(sub, 0, nonce24[16:])[:32]

    def tag(cipher):
        pad = lambda b: b + bytes(-len(b) % 16)
        return _poly1305(mac_key, pad(ad) + pad(cipher) + struct.pack('<QQ', len(ad), len(cipher)))
    return out, tag


def _unpack_point(raw):
    y = int.from_bytes(raw, 'little')
    sign, y = y >> 255, y & (1 << 255) - 1
    xx = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    x = pow(xx, (P + 3) // 8, P)
    if (x * x - xx) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    if (x * x - xx) % P or y >= P:
        return None
    if x & 1 != sign:
        x = P - x
    return x, y, 1, x * y % P


def verify(public, sig, msg):
    a, s = _unpack_point(public), int.from_bytes(sig[32:], 'little')
    if a is None or s >= L:
        return False
    minus = (P - a[0], a[1], 1, P - a[3])
    return _pack(_add(_mul(s, B), _mul(_hash_int(sig[:32], public, msg), minus))) == sig[:32]


def h(data, size=64, key=b''):
    return hashlib.blake2b(data, digest_size=size, key=key).digest()


DIGITS = '0123456789ABCDEFGHJKMNPQRSTVWXYZ'


class Recovery:
    """A recovery key (shared/PROTOCOL.md "Recovery key")."""

    def __init__(self, code=None):
        self.code = code or os.urandom(20)
        self.key = Key(h(b'opentruck-recovery-code-v1\0', 32, self.code))

    def text(self):
        number = int.from_bytes(self.code, 'big')
        digits = [number >> 5 * (31 - i) & 31 for i in range(32)] + [b & 31 for b in h(self.code, 4, b'check')]
        digits = ''.join(DIGITS[d] for d in digits)
        return '-'.join(digits[i:i + 4] for i in range(0, 36, 4))

    def vouch(self, player, made):
        """RECOVERY_SET body for the player's Key."""
        return self.key.public + struct.pack('<Q', made) + self.key.sign(b'opentruck-recovery-v1\0' + player.public + struct.pack('<Q', made))


class BadServer(Exception):
    pass


class SecureLogin:
    def __init__(self, key, name=b'secure', nonce=None, game=0, flags=JF_SECURE | JF_ENCRYPT, password=None, server_key=None):
        """password: function(salt, kb, passes) -> the 32-byte Argon2id key. server_key: refuse any other one."""
        self.key, self.password, self.server_key = key, password, server_key
        self.nonce = nonce or int.from_bytes(os.urandom(4), 'little') | 1
        self.secret = os.urandom(32)
        self.public = x25519(self.secret, (9).to_bytes(32, 'little'))
        self.head = struct.pack('<IHB', self.nonce, 1, len(name)) + name + bytes([game, flags | (JF_PASSWORD if password else 0)])
        self.cookie = bytes(16)
        self.auth = self.send_key = None
        self.encrypted = False
        self.counter, self.seen, self.halves = 0, set(), {}

    def join(self):
        return self.head + self.public + self.cookie

    def answer(self, kind, body):
        if kind == SECURE_RETRY and not self.auth:
            self.cookie = body[:16]
            return JOIN, self.join()
        if kind == SECURE_HELLO:
            if not self.auth:
                self._hello(body)
            return SECURE_AUTH, self.auth
        return None

    def _hello(self, body):
        sig, rest = body[:64], body[64:]
        theirs, self.found_key, salt, kb, passes = struct.unpack_from('<32s32s16sIB', rest)
        join = self.head + self.public + bytes(16)
        self.encrypted = bool(rest[85:86] and rest[85] & HF_ENCRYPT)
        self.both = h(NAME + b'\0' + struct.pack('<H', len(join)) + join + rest)
        if not verify(self.found_key, sig, NAME + b' server\0' + self.both):
            raise BadServer('signature')
        if self.server_key and self.server_key != self.found_key:
            raise BadServer('another key')
        self.master = h(x25519(self.secret, theirs) + self.public + theirs, key=self.both)
        proof = bytes(32)
        if kb and self.password:
            proof = h(b'opentruck-password-v1' + self.both[:32] + self.key.public, 32, self.password(salt, kb, passes))
        plain = self.key.public + self.key.sign(NAME + b' client\0' + self.both) + proof
        cipher, tag = aead(self.derive(b'client auth'), bytes(24), self.both, plain)
        self.auth = tag(cipher) + cipher
        everything = h(self.both + self.auth)
        self.send_key, self.open_key = self.derive(b'client to server', everything), self.derive(b'server to client', everything)

    def derive(self, label, more=b''):
        return h(label + b'\0' + more, 32, self.master)

    def crypt(self, key, counter, packet):
        """(the packet en- or decrypted, its tag if `packet` was the encrypted one, its tag if the result is)"""
        at = 12 if self.encrypted else len(packet)
        count = struct.pack('<I', counter)
        text, tag = aead(key, count + bytes(20), packet[:at] + count, packet[at:])
        return packet[:at] + text, tag(packet[at:]), tag(text)

    def seal(self, packet):
        self.counter += 1
        sealed, _, tag = self.crypt(self.send_key, self.counter, packet)
        return sealed + struct.pack('<I', self.counter) + tag

    def open(self, packet):
        """[] = a half of a SPLIT, None = fake or a repeat."""
        if not self.send_key or len(packet) < 32:
            return None
        inner, counter = packet[:-20], struct.unpack('<I', packet[-20:-16])[0]
        if counter in self.seen:
            return None
        inner, tag, _ = self.crypt(self.open_key, counter, inner)
        if tag != packet[-16:]:
            return None
        self.seen.add(counter)
        if inner[3] != SPLIT:
            return [inner]
        number, part, _ = struct.unpack_from('<IBB', inner, 12)
        halves = self.halves.setdefault(number, {})
        halves[part] = inner[18:]
        return [halves[0] + halves[1]] if len(halves) == 2 else []
