"""Player keys for the Python clients: Monocypher's EdDSA (edwards25519 with BLAKE2b, not SHA-512, so not Ed25519). Stdlib only.

For tests: it isn't constant time. shared/otp.h "Player keys" and docs/04 have the protocol side.
"""
import hashlib
import os

P = 2 ** 255 - 19
L = 2 ** 252 + 27742317777372353535851937790883648493
D = -121665 * pow(121666, P - 2, P) % P
AUTH_CHALLENGE, AUTH_PROOF = 0x40, 0x41
AUTH_DOMAIN = b'opentruck-auth-v1'


def _add(p, q):  # extended coordinates (x, y, z, t)
    a, b = (p[1] - p[0]) * (q[1] - q[0]) % P, (p[1] + p[0]) * (q[1] + q[0]) % P
    c, d = 2 * p[3] * q[3] * D % P, 2 * p[2] * q[2] % P
    e, f, g, h = b - a, d - c, d + c, b + a
    return e * f % P, g * h % P, f * g % P, e * h % P


def _mul(s, p):
    out = (0, 1, 1, 0)
    while s:
        if s & 1:
            out = _add(out, p)
        p = _add(p, p)
        s >>= 1
    return out


def _base():
    y = 4 * pow(5, P - 2, P) % P
    xx = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    x = pow(xx, (P + 3) // 8, P)
    if (x * x - xx) % P:
        x = x * pow(2, (P - 1) // 4, P) % P
    if x & 1:
        x = P - x
    return x, y, 1, x * y % P


B = _base()


def _pack(p):
    z = pow(p[2], P - 2, P)
    x, y = p[0] * z % P, p[1] * z % P
    return (y | (x & 1) << 255).to_bytes(32, 'little')


def _hash_int(*parts):
    return int.from_bytes(hashlib.blake2b(b''.join(parts)).digest(), 'little') % L


class Key:
    def __init__(self, seed=None):
        h = hashlib.blake2b(seed or os.urandom(32)).digest()
        self._a = (int.from_bytes(h[:32], 'little') & ((1 << 254) - 8)) | (1 << 254)
        self._prefix = h[32:]
        self.public = _pack(_mul(self._a, B))
        self.id = hashlib.blake2b(self.public, digest_size=32).digest()[:8].hex()  # as in _roles.txt and bans

    def sign(self, msg):
        r = _hash_int(self._prefix, msg)
        big_r = _pack(_mul(r, B))
        return big_r + ((r + _hash_int(big_r, self.public, msg) * self._a) % L).to_bytes(32, 'little')

    def proof(self, challenge):
        """The AUTH_PROOF body for an AUTH_CHALLENGE body."""
        return self.public + self.sign(AUTH_DOMAIN + challenge)
