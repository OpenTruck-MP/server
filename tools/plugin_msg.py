"""A fake player that talks to a server plugin over PLUGIN_MSG / PLUGIN_ACK (docs/18 "Plugin messages"), like a client
plugin's ot.net does. Same codec and resend rules as shared/plugin_msg.h.

    python tools/plugin_msg.py --port 42990 --plugin prop_editor --pos 100 0 200 \
        --say "/place /model/barrier/road/tx_plastic_barrier02.pmd" \
        --send '{"op": "place", "model": "/model/...pmd", "pose": {"x": 105, "y": 0, "z": 200, "heading": 90}}' \
        --time 4

Every PLUGIN_MSG the server sends is printed as JSON (and acked unless --no-ack). --send values go out 1 s after joining,
in order, 0.1 s apart (JSON; numbers stay numbers, lists = arrays, objects = maps). --hostile runs a set of bad messages
the server must drop (malformed bodies, bad values, an unknown plugin, a flood) and then one good --send.
"""
import argparse
import json
import math
import os
import random
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fake_client import Client, KEEPALIVE, log, yaw_quat  # noqa: E402

PLUGIN_MSG, PLUGIN_ACK = 0x83, 0x84
T_NIL, T_FALSE, T_TRUE, T_NUM, T_STR, T_ARRAY, T_MAP = range(7)
RESEND, GIVE_UP = 0.3, 5.0


def encode(v):
    if v is None:
        return bytes([T_NIL])
    if v is False:
        return bytes([T_FALSE])
    if v is True:
        return bytes([T_TRUE])
    if isinstance(v, (int, float)):
        return bytes([T_NUM]) + struct.pack('<d', float(v))
    if isinstance(v, str):
        b = v.encode()
        return bytes([T_STR]) + struct.pack('<H', len(b)) + b
    if isinstance(v, (list, tuple)):
        return bytes([T_ARRAY]) + struct.pack('<H', len(v)) + b''.join(encode(x) for x in v)
    if isinstance(v, dict):
        out = bytes([T_MAP]) + struct.pack('<H', len(v))
        for k, x in v.items():
            kb = k.encode()
            out += bytes([len(kb)]) + kb + encode(x)
        return out
    raise TypeError(type(v))


def decode(b, at=0, depth=0):
    tag = b[at]
    at += 1
    if tag == T_NIL:
        return None, at
    if tag in (T_FALSE, T_TRUE):
        return tag == T_TRUE, at
    if tag == T_NUM:
        (v,) = struct.unpack_from('<d', b, at)
        return (int(v) if v == int(v) else v), at + 8
    if tag == T_STR:
        (n,) = struct.unpack_from('<H', b, at)
        return b[at + 2:at + 2 + n].decode(errors='replace'), at + 2 + n
    (n,) = struct.unpack_from('<H', b, at)
    at += 2
    if tag == T_ARRAY:
        out = []
        for _ in range(n):
            v, at = decode(b, at, depth + 1)
            out.append(v)
        return out, at
    out = {}
    for _ in range(n):
        kl = b[at]
        k = b[at + 1:at + 1 + kl].decode()
        v, at = decode(b, at + 1 + kl, depth + 1)
        out[k] = v
    return out, at


def body(pid, stream, mid, value=None):
    idb = pid.encode()
    out = bytes([len(idb)]) + idb + struct.pack('<II', stream, mid)
    if value is not None:
        out += struct.pack('<H', len(value)) + value
    return out


class PluginClient(Client):
    def __init__(self, host, port, name, plugin, ack=True):
        super().__init__(host, port, name)
        self.plugin = plugin
        self.ack = ack
        self.stream = random.getrandbits(32) or 1
        self.next_mid = 1
        self.out = {}      # mid -> [encoded value, first sent, next resend]
        self.received = []
        self.acks = 0

    def queue(self, value_bytes, plugin=None, raw_body=None):
        if raw_body is not None:
            self.send(PLUGIN_MSG, raw_body)
            return
        mid = self.next_mid
        self.next_mid += 1
        self.out[mid] = [value_bytes, None, 0.0, plugin or self.plugin]

    def pump(self, now):
        for mid, m in list(self.out.items()):
            if m[1] is not None and now - m[1] > GIVE_UP:
                log(f'plugin msg {mid} never acked, given up')
                del self.out[mid]
            elif m[1] is None or now >= m[2]:
                m[1] = m[1] if m[1] is not None else now
                m[2] = now + RESEND
                self.send(PLUGIN_MSG, body(m[3], self.stream, mid, m[0]))

    def handle(self, data):
        typ = data[3] if len(data) > 3 else None
        b = data[12:]
        if typ == PLUGIN_ACK:
            n = b[0]
            pid = b[1:1 + n].decode()
            stream, mid = struct.unpack_from('<II', b, 1 + n)
            if stream != self.stream or pid != self.plugin:
                log(f'UNEXPECTED ack {pid} stream {stream} #{mid} (a hostile message was taken)')
            if stream == self.stream and mid in self.out:
                del self.out[mid]
                self.acks += 1
                log(f'ack {pid} #{mid}')
            return
        if typ == PLUGIN_MSG:
            n = b[0]
            pid = b[1:1 + n].decode()
            stream, mid, ln = struct.unpack_from('<IIH', b, 1 + n)
            raw = b[1 + n + 10:1 + n + 10 + ln]
            value, _ = decode(raw)
            if (stream, mid) not in [(s, m) for s, m, _ in self.received]:
                self.received.append((stream, mid, value))
                log(f'msg from {pid} #{mid}: {json.dumps(value)}')
            if self.ack:
                self.send(PLUGIN_ACK, body(pid, stream, mid))
            return
        super().handle(data)


def hostile(c, good):
    """Messages a server must drop without an ACK (and without running the plugin's handler)."""
    pid = c.plugin.encode()
    cases = [
        ('empty body', b''),
        ('id too long', bytes([40]) + b'x' * 40 + struct.pack('<IIH', 1, 1, 1) + bytes([T_NIL])),
        ('bad id chars', bytes([3]) + b'A!b' + struct.pack('<IIH', 1, 1, 1) + bytes([T_NIL])),
        ('len past the end', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, 50) + bytes([T_NIL])),
        ('mid 0', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 0, 1) + bytes([T_NIL])),
        ('unknown tag', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, 1) + bytes([9])),
        ('NaN', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, 9) + bytes([T_NUM]) + struct.pack('<d', math.nan)),
        ('trailing bytes', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, 2) + bytes([T_NIL, T_NIL])),
        ('array count lies', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, 3) + bytes([T_ARRAY]) + struct.pack('<H', 60000)),
    ]
    deep = encode(1)
    for _ in range(12):
        deep = bytes([T_ARRAY]) + struct.pack('<H', 1) + deep
    cases.append(('nested 12 deep', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, len(deep)) + deep))
    wide = bytes([T_ARRAY]) + struct.pack('<H', 300) + bytes([T_TRUE]) * 300
    cases.append(('300 values', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, len(wide)) + wide))
    key0 = bytes([T_MAP]) + struct.pack('<H', 1) + bytes([0]) + bytes([T_NIL])
    cases.append(('empty map key', bytes([len(pid)]) + pid + struct.pack('<IIH', 1, 1, len(key0)) + key0))
    cases.append(('unknown plugin', body('no_such_plugin', 1, 1, encode({'op': 'place'}))))
    for name, raw in cases:
        log(f'hostile: {name}')
        c.queue(None, raw_body=raw)
    log('hostile: flood of 100 (the server takes a burst of 40, then 20/s: the rest only through resends)')
    for i in range(100):
        c.queue(encode({'op': 'noise', 'i': i}))
    for v in good:
        c.queue(encode(v))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--host', default='127.0.0.1')
    ap.add_argument('--port', type=int, default=42870)
    ap.add_argument('--name', default='plugin_msg')
    ap.add_argument('--plugin', required=True)
    ap.add_argument('--pos', type=float, nargs=3, help='stand here (sends STATE at 10 Hz)')
    ap.add_argument('--say', action='append', default=[], help='a chat line (e.g. /place x) 1 s after joining')
    ap.add_argument('--send', action='append', default=[], help='a JSON value for the plugin, after the --say lines')
    ap.add_argument('--no-ack', action='store_true', help='never ack (server resend / give-up test)')
    ap.add_argument('--hostile', action='store_true')
    ap.add_argument('--time', type=float, default=5.0)
    a = ap.parse_args()

    c = PluginClient(a.host, a.port, a.name, a.plugin, ack=not a.no_ack)
    c.join()
    t_end = time.monotonic() + a.time
    sent_at, next_state, next_keep = None, 0.0, 0.0
    pending = [('say', s) for s in a.say] + [('send', json.loads(s)) for s in a.send]
    next_item = 0.0
    while time.monotonic() < t_end:
        now = time.monotonic()
        c.poll(0.02)
        if not c.joined():
            if now - c.last_join > 1:
                c.join()
            continue
        if sent_at is None:
            sent_at = now + 1.0
            next_item = sent_at
        if a.pos and now >= next_state:
            c.send_state({'pos': list(a.pos), 'q': list(yaw_quat(0)), 'vel': [0, 0, 0]})
            next_state = now + 0.1
        if now >= next_keep:
            c.send(KEEPALIVE)
            next_keep = now + 1
        if now >= next_item and pending:
            kind, item = pending.pop(0)
            if kind == 'say':
                c.say(item)
            elif a.hostile:
                c.hostile_done = True
                hostile(c, [item] + [v for k, v in pending if k == 'send'])
                pending = [p for p in pending if p[0] != 'send']
            else:
                c.queue(encode(item))
            next_item = now + 0.1 if kind == 'send' else now + 0.5
        elif now >= next_item and a.hostile and not pending and not getattr(c, 'hostile_done', False):
            c.hostile_done = True
            hostile(c, [])
        c.pump(now)
        c.chat_resend(now)
    c.leave()
    log(f'{len(c.received)} message(s) from the server, {c.acks} ack(s) for ours, {len(c.out)} still unacked')
    return 0


if __name__ == '__main__':
    sys.exit(main())
