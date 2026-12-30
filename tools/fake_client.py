#!/usr/bin/env python3
"""Fake opentruck player (OTP v1, docs/04-our-protocol.md). Stdlib only.

Joins a server and sends STATE packets at the server's rate (20 Hz unless it asks otherwise), prints what the server relays, and can record relayed states.

  python tools/fake_client.py [--host 127.0.0.1] [--port 42870] [--name fake1] [--duration 0] MODE ...

Modes:
  circle  [--center X,Y,Z | --from-state] [--radius 20] [--speed 8] [--trailer]
          drive a circle; --from-state centres it on the game's truck (%LOCALAPPDATA%\\opentruck\\state.json)
  replay  FILE [--loop] [--offset DX,DY,DZ]      replay a recorded CSV (from `record` or the core's `net record`)
  record  FILE [--player ID]                     stand still at --center and record every relayed STATE to FILE
  idle    [--center X,Y,Z]                       just join, stand still and print events
  line    [--center X,Y,Z] [--heading DEG] [--speed 15] [--brake-at S] [--throttle 1]
          drive straight from --center (heading 0 = towards -Z, 90 = towards -X); with --brake-at, full brake after S
          seconds (4 m/s^2 to a stop). For contact events (docs/18 "Contact")
  --drive sends the STATE drive block (pedals, gear, size estimates: --truck-box BACK,FRONT,HALFWIDTH, 0,0,0 = unknown)
  info                                           ask the server for its name / players / protocol (no join), exit

Chat (docs/04 "Chat"): every mode prints the chat lines it receives. --say TEXT (repeatable) sends lines once joined,
--say-gap S apart; --chat-stdin sends every line typed on stdin (Ctrl+C quits). Lines are resent until the server's CHAT_ACK.

AI traffic (docs/09, docs/04 "Traffic"): every mode prints the traffic owner and the cars it receives. With --traffic N, a
client the server names traffic owner drives N fake AI cars on circles around its centre and sends them (CREATE every 5 s,
STATE at 10 Hz, REMOVE all on exit). Handover (docs/09 "Handover", tools/fake_traffic.py): --mirror N sends copies of
other players' cars as an old owner whose cars get taken over, --accept takes every offered car without a game.

CSV columns: t,pid,flags,x,y,z,qw,qx,qy,qz,vx,vy,vz,steer,speed,rpm,tx,ty,tz,tqw,tqx,tqy,tqz (trailer columns empty when
there is no trailer). The game convention: forward is local -Z, yaw quaternion (cos a/2, 0, sin a/2, 0).
"""
import argparse
import csv
import json
import math
import os
import random
import select
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # -I leaves the script's folder out
from fake_traffic import TrafficExt  # noqa: E402
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

MAGIC, VERSION, DEFAULT_PORT = 0x544F, 1, 42870
JOIN, WELCOME, REFUSE, LEAVE, KEEPALIVE, PLAYER_ADD, PLAYER_REMOVE, STATE, ACCESSORIES = (
    0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x10, 0x11)
SERVER_TEXT = 0x18  # u8 len + text (plugins' p:send / broadcast, layout replies)
SF_PAUSED, SF_TRAILER, SF_VALID, SF_DRIVE = 1, 2, 4, 16
DRIVE_B = struct.Struct('<BBBb6h')        # 16: throttle, brake, clutch, gear, truck box cm x3, trailer box cm x3
CHAT_SEND, CHAT_MSG, CHAT_ACK = 0x60, 0x61, 0x62
RAYCAST, RAYCAST_HIT = 0x71, 0x72  # plugins' ot.world.raycast: we answer flat ground 1 m below our last position
RAYCAST_B, RAYCAST_HIT_B = struct.Struct('<I3df'), struct.Struct('<IBd3f')
GHOST = 0x70  # u8 owned, u8 count, count x u16 ids (a plugin's ghost policy, docs/18 "World")
CHAT_SEND_B = struct.Struct('<IB')         # 5, then text
CHAT_MSG_B = struct.Struct('<IBHIIBBB')    # 18, then name, role, text
CHAT_KINDS = {0: 'player', 1: 'server', 2: 'system', 3: 'private'}
MAX_CHAT = 200
HDR = struct.Struct('<HBBIHH')            # 12
JOIN_B = struct.Struct('<IHB')            # 7
WELCOME_B = struct.Struct('<HHB')         # 5
STATE_B = struct.Struct('<IB3d4f3ffffI')  # 73
TRAILER_B = struct.Struct('<3d4f')        # 40
ACC_H = struct.Struct('<IBBBB')           # 8
INFO_REQ, INFO = 0x08, 0x09
TRAFFIC_CREATE, TRAFFIC_STATE, TRAFFIC_REMOVE, TRAFFIC_OWNER = 0x19, 0x1a, 0x1b, 0x1c
MAP_SHARE = 0x76
TCREATE_B = struct.Struct('<IBB')         # 6, then count x (u8 len, path)
TSTATE_H = struct.Struct('<IB')           # 5, then count x TCAR_B
TCAR_B = struct.Struct('<I3i4hHI')        # 30
TREMOVE_H = struct.Struct('<BH')          # 3, then count x u32
TR_ALL = 1
FAKE_CAR_CHAIN = 'traffic.magnum'  # the traffic unit the receiver spawns (TRAFFIC_CREATE spawn spec)
FAKE_CAR_PATHS = ['/def/vehicle/ai/magnum/chassis.sii', '/def/vehicle/ai_wheel/front_18in_3.sii',
                  '/def/vehicle/ai_wheel/rear_18in_3.sii']
INFO_B = struct.Struct('<IHBBB')          # 9, then name
REASONS = {0: 'left', 1: 'timeout', 2: 'replaced', 3: 'server shutdown', 4: 'kicked', 5: 'banned'}
REFUSALS = {1: 'protocol version', 2: 'server full', 3: 'bad name', 4: 'banned', 5: 'kicked (rejoin later)'}
RM_KICKED, RM_BANNED = 4, 5
CLIENT_UPDATE = 0x50                      # s->c: body empty or the build id (docs/04 "Client update")


def admin_text(b):
    # kick/ban body: u8 code, u8 len, text (docs/04 "Admin")
    if len(b) >= 2 and len(b) >= 2 + b[1]:
        return b[2:2 + b[1]].decode(errors='replace')
    return ''
CSV_COLS = ['t', 'pid', 'flags', 'x', 'y', 'z', 'qw', 'qx', 'qy', 'qz', 'vx', 'vy', 'vz', 'steer', 'speed', 'rpm',
            'tx', 'ty', 'tz', 'tqw', 'tqx', 'tqy', 'tqz']


def fnv1a(data, h=2166136261):
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


def yaw_quat(a):
    return (math.cos(a / 2), 0.0, math.sin(a / 2), 0.0)


def vec3(s):
    v = [float(x) for x in s.split(',')]
    if len(v) != 3:
        raise argparse.ArgumentTypeError('expected X,Y,Z')
    return v


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


class Client:
    def __init__(self, host, port, name):
        self.addr = (host, port)
        self.name = name.encode()[:32]
        self.game = None  # games.h id sent after the name (None = old JOIN without it, which servers take as ATS)
        self.nonce = random.getrandbits(32)
        self.key = Key()  # a new player key every run
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setblocking(False)
        self.seq = 0
        self.id = 0
        self.last_rx = 0.0
        self.last_join = 0.0
        self.peers = {}        # id -> {'name', 'states', 'last_seq', 'acc': {kind: {hash, parts}}}
        self.t0 = time.monotonic()
        self.acc_paths = []
        self.trl_paths = []    # trailer accessory entries (ACCESSORIES kind 1)
        self.next_acc = 0.0
        self.on_state = None   # callback(pid, dict)
        self.towner = 0
        self.state_hz = 20  # the server's STATE rate (WELCOME, TRAFFIC_OWNER bytes 4..5)
        self.tcars = {}        # (owner, car) -> {'paths', 'type', 'states', 'pos'}
        self.t_creates = self.t_states = self.t_removes = self.t_unknown = 0
        self.chat_cid = int(time.time() * 1000) & 0xFFFFFFFF  # rises across runs, like the client's
        self.chat_out = {}     # cid -> [text bytes, next resend, tries]
        self.chat_seen = []    # recent mids (the server sends every line twice)
        self.chat_rx = []      # received lines: {'mid', 'kind', 'from', 'to', 'name', 'role', 'text'}
        self.chat_acked = 0
        self.ext = None        # TrafficExt (handover tests)

    def say(self, text):
        data = text.encode('utf-8')[:MAX_CHAT]
        if not data:
            return
        self.chat_cid = (self.chat_cid + 1) & 0xFFFFFFFF
        self.chat_out[self.chat_cid] = [data, 0.0, 0]
        self.chat_resend(time.monotonic())

    def chat_resend(self, now):
        """Send unacked lines: at once, then 0.5 s, 1 s, 2 s later; give up after 5 tries."""
        for cid, item in list(self.chat_out.items()):
            if not self.joined() or now < item[1]:
                continue
            if item[2] >= 5:
                log(f'chat: line {cid} never acked, dropped')
                del self.chat_out[cid]
                continue
            self.send(CHAT_SEND, CHAT_SEND_B.pack(cid, len(item[0])) + item[0])
            item[2] += 1
            item[1] = now + 0.5 * (2 ** (item[2] - 1))

    def send(self, typ, body=b'', player=None):
        self.seq = (self.seq + 1) & 0xFFFFFFFF
        pkt = HDR.pack(MAGIC, VERSION, typ, self.seq, self.id if player is None else player, 0) + body
        try:
            self.sock.sendto(pkt, self.addr)
        except OSError:
            pass  # e.g. port unreachable reported late; the timeout logic rejoins

    def join(self):
        self.send(JOIN, JOIN_B.pack(self.nonce, VERSION, len(self.name)) + self.name +
                  (bytes([self.game]) if self.game is not None else b''))
        self.last_join = time.monotonic()

    def joined(self):
        return self.id != 0

    def leave(self):
        if self.joined():
            self.send(LEAVE)

    def send_state(self, st):
        self.last_pos = st['pos']
        drive = st.get('drive')
        flags = SF_VALID | (SF_TRAILER if st.get('trailer') else 0) | (SF_PAUSED if st.get('paused') else 0) |             (SF_DRIVE if drive else 0)
        body = STATE_B.pack(int((time.monotonic() - self.t0) * 1000) & 0xFFFFFFFF, flags, *st['pos'], *st['q'], *st['vel'],
                            st.get('steer', 0.0), st.get('speed', 0.0), st.get('rpm', 0.0), self.acc_hash())
        if st.get('trailer'):
            body += TRAILER_B.pack(*st['trailer'][0], *st['trailer'][1])
        if drive:
            body += DRIVE_B.pack(*(max(0, min(255, round(v * 255))) for v in drive['pedals']), drive['gear'],
                                 *(round(v * 100) for v in drive['truck_box']), *(round(v * 100) for v in drive['trailer_box']))
        self.send(STATE, body)

    def acc_hash(self, paths=None):
        h = 2166136261
        for p in self.acc_paths if paths is None else paths:
            h = fnv1a(p.encode() + b'\0', h)
        return h

    def send_accessories(self, kind=0):
        """Chunk the path list (kind 0 truck, 1 trailer) into parts that fit MAX_PACKET (1200)."""
        paths = self.trl_paths if kind else self.acc_paths
        entries = [p.encode()[:255] for p in paths]
        parts, cur, size = [], [], 12 + ACC_H.size
        for e in entries:
            if cur and size + 1 + len(e) > 1200:
                parts.append(cur)
                cur, size = [], 12 + ACC_H.size
            cur.append(e)
            size += 1 + len(e)
        parts.append(cur)
        h = self.acc_hash(paths)
        for i, part in enumerate(parts):
            body = ACC_H.pack(h, kind, i, len(parts), len(part)) + b''.join(bytes([len(e)]) + e for e in part)
            self.send(ACCESSORIES, body)

    def poll(self, timeout):
        r, _, _ = select.select([self.sock], [], [], timeout)
        if not r:
            return
        while True:
            try:
                data, _ = self.sock.recvfrom(2048)
            except (BlockingIOError, ConnectionResetError):
                return
            except OSError:
                return
            self.handle(data)

    def handle(self, data):
        if len(data) < HDR.size:
            return
        magic, ver, typ, seq, pid, _ = HDR.unpack_from(data)
        if magic != MAGIC or ver != VERSION:
            return
        b = data[HDR.size:]
        self.last_rx = time.monotonic()
        if self.ext and self.ext.handle(typ, pid, b):
            return
        if typ == WELCOME:
            hz, tmo, mx = WELCOME_B.unpack_from(b)
            if self.id != pid:
                log(f'welcome: id {pid} ({hz} Hz, timeout {tmo} ms, max {mx})')
            self.id = pid
            self.next_acc = 0
            if 1 <= hz <= 60:
                self.state_hz = hz
        elif typ == AUTH_CHALLENGE:
            self.send(AUTH_PROOF, self.key.proof(b))
        elif typ == REFUSE:
            why = admin_text(b)
            log(f'refused: {REFUSALS.get(b[0], b[0])}' + (f' ({why})' if why else ''))
            sys.exit(1)
        elif typ == CHAT_ACK and len(b) >= 4:
            cid = struct.unpack_from('<I', b)[0]
            if self.chat_out.pop(cid, None) is not None:
                self.chat_acked += 1
        elif typ == CHAT_MSG and len(b) >= CHAT_MSG_B.size:
            mid, kind, to, role_rgb, name_rgb, nl, rl, tl = CHAT_MSG_B.unpack_from(b)
            if mid in self.chat_seen:
                return
            self.chat_seen = (self.chat_seen + [mid])[-64:]
            off = CHAT_MSG_B.size
            name = b[off:off + nl].decode(errors='replace')
            role = b[off + nl:off + nl + rl].decode(errors='replace')
            text = b[off + nl + rl:off + nl + rl + tl].decode(errors='replace')
            line = {'mid': mid, 'kind': CHAT_KINDS.get(kind, kind), 'from': pid, 'to': to, 'name': name, 'role': role,
                    'text': text}
            self.chat_rx.append(line)
            who = (f'[{role}] ' if role else '') + (f'{name} ({pid})' if pid else '')
            if kind == 3:
                who += f' -> {to}'
            log(f'chat {line["kind"]}: ' + (f'{who}: ' if who else '') + text)
        elif typ == SERVER_TEXT and b:
            log('server text: ' + b[1:1 + b[0]].decode(errors='replace'))
        elif typ == PLAYER_ADD:
            name = b[1:1 + b[0]].decode(errors='replace')
            if pid not in self.peers:
                log(f'player {pid} "{name}" is here')
            self.peers.setdefault(pid, {'name': name, 'states': 0, 'last_seq': None, 'acc': {}, 'gone': None})
            self.peers[pid]['gone'] = None
        elif typ == PLAYER_REMOVE:
            reason = REASONS.get(b[0] if b else 0, '?')
            if pid == self.id and b and b[0] in (RM_KICKED, RM_BANNED):  # like the client: stay off
                why = admin_text(b)
                log(f'{reason} by the server' + (f': {why}' if why else '') + '; exiting')
                sys.exit(3)
            if pid == self.id:
                log(f'server removed us ({reason}); rejoining')
                self.id = 0
                return
            p = self.peers.get(pid)
            log(f'player {pid} "{p["name"] if p else "?"}" removed ({reason})')
            if p:
                p['gone'] = reason
        elif typ == STATE:
            p = self.peers.get(pid)
            if not p or len(b) < STATE_B.size:
                return
            if p['last_seq'] is not None and ((seq - p['last_seq']) & 0xFFFFFFFF) >= 0x80000000:
                return  # old/duplicate
            p['last_seq'] = seq
            v = STATE_B.unpack_from(b)
            st = {'time_ms': v[0], 'flags': v[1], 'pos': v[2:5], 'q': v[5:9], 'vel': v[9:12], 'steer': v[12], 'speed': v[13],
                  'rpm': v[14], 'acc_hash': v[15], 'trailer': None}
            if v[1] & SF_TRAILER and len(b) >= STATE_B.size + TRAILER_B.size:
                t = TRAILER_B.unpack_from(b, STATE_B.size)
                st['trailer'] = (t[0:3], t[3:7])
            p['states'] += 1
            if p['states'] == 1:
                log(f'first state from {pid}: pos ({st["pos"][0]:.1f}, {st["pos"][1]:.1f}, {st["pos"][2]:.1f})'
                    f'{" + trailer" if st["trailer"] else ""}')
            if self.on_state:
                self.on_state(pid, st)
        elif typ == TRAFFIC_OWNER and len(b) >= 2:
            o = struct.unpack_from('<H', b)[0]
            mode = b[2] if len(b) >= 3 else None  # newer servers: 0 local, 1 off (docs/09 §4b)
            if o != self.towner or mode != getattr(self, 'tmode', -1):
                log(f'traffic owner: {o}{" (us)" if o and o == self.id else ""}, server traffic '
                    f'{ {0: "local", 1: "off", None: "(not sent)"}.get(mode, mode) }')
            self.towner = o
            self.tmode = mode
            tflags = b[6] if len(b) >= 7 else 0  # newer servers: TF_SHARED = every player sends its own cars
            if tflags != getattr(self, 'tflags', 0):
                log(f'server traffic flags {tflags:02x}{" (shared: everyone sends)" if tflags & 1 else ""}')
            self.tflags = tflags
            if not getattr(self, 'legacy', False):
                self.send(TRAFFIC_OWNER, bytes([self.ext.caps() if self.ext else 1]))  # TC_SHARED (+ TC_HANDOVER)
            if getattr(self, 'map', None):
                self.send(MAP_SHARE, bytes([self.map == 'on']))
            if len(b) >= 6:  # newer servers: u16 state_hz (server --hz / `hz <n>`)
                hz = struct.unpack_from('<H', b, 4)[0]
                if 1 <= hz <= 60 and hz != self.state_hz:
                    log(f'server asks for STATE at {hz} Hz (was {self.state_hz})')
                    self.state_hz = hz
        elif typ == RAYCAST and len(b) >= RAYCAST_B.size:
            req, x, top, z, length = RAYCAST_B.unpack_from(b)
            ground = getattr(self, 'last_pos', [0, 0, 0])[1] - 1
            hit = top >= ground >= top - length
            log(f'raycast {req} at ({x:.0f}, {z:.0f}) from {top:.0f}: {"ground " + format(ground, ".1f") if hit else "miss"}')
            self.send(RAYCAST_HIT, RAYCAST_HIT_B.pack(req, 1 if hit else 0, ground, 0.0, 1.0, 0.0))
        elif typ == GHOST and len(b) >= 2:
            ids = list(struct.unpack_from('<%dH' % b[1], b, 2)) if len(b) >= 2 + 2 * b[1] else []
            ghost = (b[0], sorted(ids))
            if ghost != getattr(self, 'ghost', None):
                log(f'ghost policy: {"server" if b[0] else "clients"}{", ghosts " + str(sorted(ids)) if b[0] else ""}')
            self.ghost = ghost
        elif typ == TRAFFIC_CREATE and len(b) >= TCREATE_B.size:
            car, ttype, count = TCREATE_B.unpack_from(b)
            off, paths = TCREATE_B.size, []
            for _ in range(count):
                n = b[off]
                paths.append(b[off + 1:off + 1 + n].decode(errors='replace'))
                off += 1 + n
            self.t_creates += 1
            if (pid, car) not in self.tcars:
                log(f'traffic car {car} from {pid}: type {ttype}, {", ".join(paths)}')
                self.tcars[(pid, car)] = {'paths': paths, 'type': ttype, 'states': 0, 'pos': None}
        elif typ == TRAFFIC_STATE and len(b) >= TSTATE_H.size:
            _, count = TSTATE_H.unpack_from(b)
            end = TSTATE_H.size + count * TCAR_B.size
            if len(b) >= end + 2:  # newer owners: their own AI car count
                self.t_owncount[pid] = struct.unpack_from('<H', b, end)[0]
            for i in range(count):
                v = TCAR_B.unpack_from(b, TSTATE_H.size + i * TCAR_B.size)
                c = self.tcars.get((pid, v[0]))
                if not c:
                    self.t_unknown += 1
                    continue
                c['states'] += 1
                c['pos'] = tuple(x / 100.0 for x in v[1:4])
                c['speed'] = v[8] / 100.0
                c['lights'] = v[9]
                self.t_states += 1
        elif typ == TRAFFIC_REMOVE and len(b) >= TREMOVE_H.size:
            flags, count = TREMOVE_H.unpack_from(b)
            ids = struct.unpack_from(f'<{count}I', b, TREMOVE_H.size) if count else ()
            gone = [k for k in self.tcars if k[0] == pid and (flags & TR_ALL or k[1] in ids)]
            for k in gone:
                del self.tcars[k]
            self.t_removes += len(gone)
            if gone:
                log(f'traffic: {len(gone)} car(s) of {pid} removed{" (all)" if flags & TR_ALL else ""}')
        elif typ == CLIENT_UPDATE:
            # a real client checks its update site now; this one only reports it (the server sends it 3x)
            self.n_update = getattr(self, 'n_update', 0) + 1
            build = b.decode(errors='replace')
            log(f'server asks us to update' + (f' to {build}' if build else '') + f' (copy {self.n_update})')
        elif typ == ACCESSORIES:
            p = self.peers.get(pid)
            if not p or len(b) < ACC_H.size:
                return
            h, kind, part, parts, count = ACC_H.unpack_from(b)
            a = p['acc'].get(kind)
            if not a or a['hash'] != h:
                a = p['acc'][kind] = {'hash': h, 'parts': [None] * parts}
            off, paths = ACC_H.size, []
            for _ in range(count):
                n = b[off]
                paths.append(b[off + 1:off + 1 + n].decode(errors='replace'))
                off += 1 + n
            if part < len(a['parts']):
                a['parts'][part] = paths
            if all(x is not None for x in a['parts']):
                allp = [x for part in a['parts'] for x in part]
                if not a.get('logged'):
                    a['logged'] = True
                    log(f'player {pid} {"trailer" if kind else "truck"} accessories ({len(allp)}): '
                        + ', '.join(allp[:4]) + (' ...' if len(allp) > 4 else ''))


def read_state_json():
    path = os.path.join(os.environ.get('LOCALAPPDATA', ''), 'opentruck', 'state.json')
    with open(path) as f:
        s = json.load(f)
    return [s['x'], s['y'], s['z']]


def load_path(fn):
    rows = []
    with open(fn, newline='') as f:
        for r in csv.DictReader(f):
            st = {'t': float(r['t']), 'pos': [float(r['x']), float(r['y']), float(r['z'])],
                  'q': [float(r['qw']), float(r['qx']), float(r['qy']), float(r['qz'])],
                  'vel': [float(r['vx']), float(r['vy']), float(r['vz'])],
                  'steer': float(r['steer']), 'speed': float(r['speed']), 'rpm': float(r.get('rpm') or 0), 'trailer': None}
            if r.get('tx'):
                st['trailer'] = ([float(r['tx']), float(r['ty']), float(r['tz'])],
                                 [float(r['tqw']), float(r['tqx']), float(r['tqy']), float(r['tqz'])])
            rows.append(st)
    if not rows:
        sys.exit(f'{fn}: no rows')
    return rows


def nlerp(a, b, u):
    sign = -1.0 if sum(x * y for x, y in zip(a, b)) < 0 else 1.0
    q = [x + (sign * y - x) * u for x, y in zip(a, b)]
    n = math.sqrt(sum(x * x for x in q)) or 1.0
    return [x / n for x in q]


def path_at(path, tt):
    """The recorded pose at time tt, interpolated between the two rows around it (a replay must not quantize to rows: a
    100 ms-old row stamped with the send time is metres off at highway speed)."""
    k = 0
    while k + 1 < len(path) and path[k + 1]['t'] <= tt:
        k += 1
    a = path[k]
    if k + 1 >= len(path):
        return dict(a)
    b = path[k + 1]
    span = b['t'] - a['t']
    u = min(1.0, max(0.0, (tt - a['t']) / span)) if span > 0 else 0.0
    if span > 1.0:  # a pause or teleport in the recording: don't glide across it
        u = 0.0
    lerp = lambda x, y: [p + (q - p) * u for p, q in zip(x, y)]
    st = dict(a)
    st['pos'], st['vel'], st['q'] = lerp(a['pos'], b['pos']), lerp(a['vel'], b['vel']), nlerp(a['q'], b['q'], u)
    for key in ('steer', 'speed', 'rpm'):
        st[key] = a[key] + (b[key] - a[key]) * u
    if a['trailer'] and b['trailer']:
        st['trailer'] = (lerp(a['trailer'][0], b['trailer'][0]), nlerp(a['trailer'][1], b['trailer'][1], u))
    return st


def query_info(host, port, timeout=2.0):
    """INFO_REQ -> INFO (docs/04). Prints one line; exit code 0 if the server answered."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    token = random.randint(1, 0xFFFFFFFF)
    s.sendto(HDR.pack(MAGIC, VERSION, INFO_REQ, 0, 0, 0) + struct.pack('<I', token), (host, port))
    t0 = time.monotonic()
    try:
        while True:
            data, _ = s.recvfrom(2048)
            if len(data) < HDR.size + INFO_B.size:
                continue
            magic, ver, typ, _, _, _ = HDR.unpack_from(data)
            if magic != MAGIC or typ != INFO:
                continue
            tok, proto, players, mx, nl = INFO_B.unpack_from(data, HDR.size)
            if tok != token:
                continue
            name = data[HDR.size + INFO_B.size:HDR.size + INFO_B.size + nl].decode('utf-8', 'replace')
            ms = (time.monotonic() - t0) * 1000
            print(f'{host}:{port}: "{name}", {players}/{mx} players, protocol {proto}'
                  f'{"" if proto == VERSION else " (not ours)"}, {ms:.0f} ms')
            more = data[HDR.size + INFO_B.size + nl:]  # game, flags, mode, description (docs/04 "Server list")
            if len(more) >= 4:
                tags = [tag for bit, tag in ((1, 'password'), (2, 'allowlist'), (4, 'traffic'), (8, 'plugins')) if more[1] & bit]
                mode = ('none', 'freeroam', 'convoy', 'company', 'roleplay')[more[2]] if more[2] < 5 else more[2]
                print(f'  mode {mode}, tags: {", ".join(tags) or "none"}, "{more[4:4 + more[3]].decode("utf-8", "replace")}"')
            return 0
    except socket.timeout:
        print(f'{host}:{port}: no answer within {timeout:.0f} s')
        return 1
    except ConnectionResetError:  # Windows reports an ICMP "port unreachable" this way
        print(f'{host}:{port}: nothing listening on that port')
        return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host', default='127.0.0.1')
    ap.add_argument('--port', type=int, default=DEFAULT_PORT)
    ap.add_argument('--name', default='fake%d' % random.randint(1, 999))
    ap.add_argument('--game', choices=['ats', 'ets2'], help='game byte in JOIN (default: none, an old client = ATS)')
    ap.add_argument('--map', choices=['on', 'off'], help='may we be on the public map (MAP_SHARE; default: not sent, an old client)')
    ap.add_argument('--duration', type=float, default=0, help='seconds, 0 = until Ctrl+C')
    ap.add_argument('--rebind-after', type=float, default=0,
                    help='test: after N s switch to a new socket (new port) and rejoin with the same nonce, like a core hot reload')
    ap.add_argument('--silent-after', type=float, default=0, help='test: stop sending after N s (server should time us out)')
    ap.add_argument('--pause-every', type=float, default=0,
                    help='test: drive N s, then stand still and send SF_PAUSED for N s, repeat (rv ghosting of paused players)')
    ap.add_argument('--traffic', type=int, default=0, help='as traffic owner (or under --traffic shared), send N fake AI cars '
                    'around the centre')
    ap.add_argument('--traffic-chain', default=FAKE_CAR_CHAIN,
                    help='the chain those cars carry (validation test: e.g. cargo.meat is well-formed but no traffic unit)')
    ap.add_argument('--mirror', type=int, default=0, help='handover test: send copies of N moving cars of other players as ours '
                    '(fake_traffic.py); put --center over 500 m from them')
    ap.add_argument('--mirror-delay', type=float, default=2.0, help='seconds the copies run behind their originals')
    ap.add_argument('--mirror-side', type=float, default=0, help='m the copies drive to the right of their originals (negative = left)')
    ap.add_argument('--mirror-trailers', action='store_true', help='only mirror cars with trailers (their poses are copied)')
    ap.add_argument('--mirror-near', type=float, default=0, help='only mirror cars within this many m of their owner (0 = any)')
    ap.add_argument('--accept', action='store_true', help='handover test: take every offered car (done) without a game')
    ap.add_argument('--legacy', action='store_true', help='traffic as an older client: no TC_SHARED caps, no car count')
    ap.add_argument('--accessories', default='/def/vehicle/truck/fake.truck/chassis.sii,/def/vehicle/truck/fake.truck/paint.sii',
                    help='comma-separated accessory entries to announce ("" = none), or @file with one entry per line '
                         '(as the game command `defdump <file>` writes: data_path[;o=<wheel offset>][;p=<paint colours>])')
    ap.add_argument('--trailer-accessories', default='',
                    help='trailer accessory entries (ACCESSORIES kind 1), same formats as --accessories; with circle --trailer '
                         'an rv-mode client builds the trailer from them (e.g. @file written by `defdump <file>` on a trailer)')
    sub = ap.add_subparsers(dest='mode', required=True)
    c = sub.add_parser('circle')
    c.add_argument('--center', type=vec3)
    c.add_argument('--from-state', action='store_true')
    c.add_argument('--radius', type=float, default=20)
    c.add_argument('--speed', type=float, default=8)
    c.add_argument('--trailer', action='store_true', help='also send a rigid trailer pose 9 m behind')
    r = sub.add_parser('replay')
    r.add_argument('file')
    r.add_argument('--loop', action='store_true')
    r.add_argument('--offset', type=vec3, default=[0, 0, 0])
    rec = sub.add_parser('record')
    rec.add_argument('file')
    rec.add_argument('--player', type=int, default=0, help='only this player id (0 = all)')
    rec.add_argument('--center', type=vec3, default=[0, 0, 0])
    i = sub.add_parser('idle')
    i.add_argument('--center', type=vec3, default=[0, 0, 0])
    ln = sub.add_parser('line')
    ln.add_argument('--center', type=vec3, default=[0, 0, 0])
    ln.add_argument('--heading', type=float, default=0, help='degrees: 0 = towards -Z, 90 = towards -X')
    ln.add_argument('--speed', type=float, default=15)
    ln.add_argument('--brake-at', type=float, default=0, help='seconds; 0 = never brake')
    ln.add_argument('--throttle', type=float, default=1)
    ap.add_argument('--drive', action='store_true', help='send the STATE drive block (pedals, gear, size estimate)')
    ap.add_argument('--truck-box', type=vec3, default=[0, 0, 0], help='BACK,FRONT,HALFWIDTH metres for --drive (0,0,0 = unknown)')
    sub.add_parser('info')
    ap.add_argument('--say', action='append', default=[], help='chat line to send once joined (repeatable)')
    ap.add_argument('--say-gap', type=float, default=0.5, help='seconds between --say lines')
    ap.add_argument('--chat-stdin', action='store_true', help='send each line typed on stdin as chat')
    a = ap.parse_args()

    if a.mode == 'info':
        sys.exit(query_info(a.host, a.port))

    cl = Client(a.host, a.port, a.name)
    if a.game: cl.game = {'ats': 0, 'ets2': 1}[a.game]
    cl.legacy = a.legacy
    cl.map = a.map
    cl.t_owncount = {}
    if not a.legacy:  # handover messages (logs renames; takes part only with --mirror / --accept)
        cl.ext = TrafficExt(cl, mirror=a.mirror, delay=a.mirror_delay, accept=a.accept, center=getattr(a, 'center', None),
                            near=a.mirror_near, trailers_only=a.mirror_trailers, side=a.mirror_side)
    def entries(spec):
        if spec.startswith('@'):
            with open(spec[1:], encoding='utf-8') as f:
                return [ln.strip() for ln in f if ln.strip() and not ln.startswith('#')]
        return [p for p in spec.split(',') if p]
    cl.acc_paths = entries(a.accessories)
    cl.trl_paths = entries(a.trailer_accessories)
    log(f'{a.name}: announcing {len(cl.acc_paths)} accessory entries, {len(cl.trl_paths)} trailer entries')
    log(f'{a.name}: joining {a.host}:{a.port} (mode {a.mode})')

    writer, rec_file, rec_n = None, None, 0
    if a.mode == 'record':
        rec_file = open(a.file, 'w', newline='')
        writer = csv.writer(rec_file)
        writer.writerow(CSV_COLS)
        rec_t0 = [None]

        def on_state(pid, st):
            nonlocal rec_n
            if a.player and pid != a.player:
                return
            t = st['time_ms'] / 1000.0
            if rec_t0[0] is None:
                rec_t0[0] = t
            tr = st['trailer']
            writer.writerow([f'{t - rec_t0[0]:.3f}', pid, st['flags'], *(f'{x:.4f}' for x in st['pos']),
                             *(f'{x:.6f}' for x in st['q']), *(f'{x:.4f}' for x in st['vel']), f'{st["steer"]:.4f}',
                             f'{st["speed"]:.4f}', f'{st["rpm"]:.1f}'] +
                            ([*(f'{x:.4f}' for x in tr[0]), *(f'{x:.6f}' for x in tr[1])] if tr else [''] * 7))
            rec_n += 1
        cl.on_state = on_state

    path = load_path(a.file) if a.mode == 'replay' else None
    center = None
    if a.mode == 'circle':
        center = read_state_json() if a.from_state else (a.center or [0, 0, 0])
        log(f'circle centre ({center[0]:.1f}, {center[1]:.1f}, {center[2]:.1f}) r={a.radius} v={a.speed}')
    elif a.mode in ('record', 'idle', 'line'):
        center = a.center

    stdin_lines = None
    if a.chat_stdin:
        import queue
        import threading
        stdin_lines = queue.Queue()

        def read_stdin():
            for ln in sys.stdin:
                stdin_lines.put(ln.rstrip())
        threading.Thread(target=read_stdin, daemon=True).start()
    say_queue, next_say = list(a.say), 0.0

    start = time.monotonic()
    next_state = 0.0
    t_next_create, t_sent = 0.0, False
    try:
        while True:
            now = time.monotonic()
            if a.duration and now - start >= a.duration:
                break
            if a.rebind_after and now - start >= a.rebind_after:
                a.rebind_after = 0
                cl.sock.close()
                cl.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                cl.sock.setblocking(False)
                cl.id = 0
                log('test: new socket, rejoining with the same nonce')
            if a.silent_after and now - start >= a.silent_after:
                cl.poll(0.05)
                continue
            if not cl.joined():
                if now - cl.last_join >= 1.0:
                    cl.join()
            elif now - cl.last_rx > 5.0:
                log('server silent for 5 s; rejoining')
                cl.id = 0
                cl.peers.clear()
            if cl.joined() and now >= next_state:
                interval = 1.0 / cl.state_hz
                next_state = max(next_state + interval, now - interval)
                t = now - start
                paused = False
                if a.pause_every > 0:  # drive P s, stand still with SF_PAUSED for P s, repeat
                    cycles, rem = divmod(t, 2 * a.pause_every)
                    paused = rem >= a.pause_every
                    if paused != getattr(cl, 'was_paused', False):
                        log('paused' if paused else 'unpaused')
                        cl.was_paused = paused
                    t = cycles * a.pause_every + min(rem, a.pause_every)
                if a.mode == 'circle':
                    th = t * a.speed / a.radius
                    pos = [center[0] + a.radius * math.cos(th), center[1], center[2] + a.radius * math.sin(th)]
                    st = {'pos': pos, 'q': yaw_quat(math.pi - th),
                          'vel': [-a.speed * math.sin(th), 0.0, a.speed * math.cos(th)],
                          'steer': -min(1.0, math.atan(4.5 / a.radius) / 0.6), 'speed': a.speed}
                    if a.trailer:  # rigid, 9 m behind along local +Z
                        fwd = (-math.sin(math.pi - th), -math.cos(math.pi - th))
                        st['trailer'] = ([pos[0] - 9 * fwd[0], pos[1], pos[2] - 9 * fwd[1]], st['q'])
                elif a.mode == 'replay':
                    dur = path[-1]['t'] - path[0]['t']
                    tt = (t % dur if a.loop and dur > 0 else min(t, dur)) + path[0]['t']
                    st = path_at(path, tt)
                    st['pos'] = [st['pos'][j] + a.offset[j] for j in range(3)]
                    if st['trailer']:
                        st['trailer'] = ([st['trailer'][0][j] + a.offset[j] for j in range(3)], st['trailer'][1])
                elif a.mode == 'line':
                    yaw = math.radians(a.heading)
                    fx, fz = -math.sin(yaw), -math.cos(yaw)
                    braking = a.brake_at > 0 and t >= a.brake_at
                    if braking:  # constant 4 m/s^2 down to a stop
                        tb = min(t - a.brake_at, a.speed / 4)
                        dist, v = a.speed * a.brake_at + a.speed * tb - 2 * tb * tb, max(0.0, a.speed - 4 * tb)
                    else:
                        dist, v = a.speed * t, a.speed
                    st = {'pos': [center[0] + fx * dist, center[1], center[2] + fz * dist], 'q': yaw_quat(yaw),
                          'vel': [fx * v, 0.0, fz * v], 'speed': v,
                          'pedals': (0.0 if braking else a.throttle, 1.0 if braking else 0.0, 0.0)}
                    if braking != getattr(cl, 'was_braking', False):
                        log('braking' if braking else 'driving')
                        cl.was_braking = braking
                else:
                    st = {'pos': center, 'q': (1.0, 0.0, 0.0, 0.0), 'vel': [0, 0, 0]}
                if a.drive:
                    st['drive'] = {'pedals': st.get('pedals', (0.0, 0.0, 0.0)), 'gear': 8 if st.get('speed') else 0,
                                   'truck_box': a.truck_box, 'trailer_box': [0, 0, 0]}
                if paused:
                    st['paused'] = True
                    st['vel'], st['speed'] = [0.0, 0.0, 0.0], 0.0
                cl.send_state(st)
                if a.traffic and (cl.towner == cl.id or (getattr(cl, 'tflags', 0) & 1 and not a.legacy)):
                    base = center or st['pos']
                    if now >= t_next_create:
                        t_next_create = now + 5
                        for k in range(a.traffic):
                            body = TCREATE_B.pack(k + 1, 0, len(FAKE_CAR_PATHS)) + b''.join(
                                bytes([len(x)]) + x.encode() for x in FAKE_CAR_PATHS)
                            # spawn spec (docs/09): u8 len + chain, u8 len + trailer chain, u16 variant, u32 seed
                            body += bytes([len(a.traffic_chain)]) + a.traffic_chain.encode() + b'\0' + struct.pack('<HI', 0xffff, 0x1000 + k)
                            cl.send(TRAFFIC_CREATE, body)
                    cars = []
                    for k in range(a.traffic):  # car k: radius 30 + 10k m, 10 m/s, brake lights on every other car
                        r = 30 + 10 * k
                        th = t * 10 / r + k
                        q = yaw_quat(math.pi - th)
                        cars.append(TCAR_B.pack(k + 1, round((base[0] + r * math.cos(th)) * 100), round(base[1] * 100),
                                                round((base[2] + r * math.sin(th)) * 100), *(round(x * 32767) for x in q),
                                                1000, 0x4203 | (0x20 if k % 2 else 0)))
                    tail = b'' if a.legacy else struct.pack('<H', a.traffic)  # our own car count (shared tie-break)
                    cl.send(TRAFFIC_STATE, TSTATE_H.pack(int(t * 1000) & 0xFFFFFFFF, len(cars)) + b''.join(cars) + tail)
                    t_sent = True
                if cl.ext:
                    cl.ext.tick(now, int(t * 1000))
                    t_sent = t_sent or bool(cl.ext.mirrors or cl.ext.accepted)
                if now >= cl.next_acc and cl.acc_paths:  # on join, then every 5 s
                    cl.next_acc = now + 5
                    cl.send_accessories()
                    if cl.trl_paths:
                        cl.send_accessories(1)
            if cl.joined():
                if say_queue and now >= next_say and now - cl.last_join >= 0.3:
                    cl.say(say_queue.pop(0))
                    next_say = now + a.say_gap
                while stdin_lines is not None and not stdin_lines.empty():
                    cl.say(stdin_lines.get())
                cl.chat_resend(now)
            cl.poll(0.02)
    except KeyboardInterrupt:
        pass
    if t_sent:
        cl.send(TRAFFIC_REMOVE, TREMOVE_H.pack(TR_ALL, 0))
    cl.leave()
    if rec_file:
        rec_file.close()
        log(f'recorded {rec_n} states to {a.file}')
    print('SUMMARY', json.dumps({'name': a.name, 'id': cl.id, 'peers': {
        str(k): {'name': v['name'], 'states': v['states'], 'gone': v['gone'],
                 'accessories': {str(kk): sum(len(p or []) for p in vv['parts']) for kk, vv in v['acc'].items()}}
        for k, v in cl.peers.items()},
        'chat': {'received': cl.chat_rx, 'acked': cl.chat_acked, 'unacked': len(cl.chat_out)},
        'traffic': {'owner': cl.towner, 'cars': len(cl.tcars), 'creates': cl.t_creates, 'states': cl.t_states,
                    'unknown': cl.t_unknown, 'removed': cl.t_removes,
                    'by_owner': {str(o): sum(1 for k in cl.tcars if k[0] == o) for o in sorted({k[0] for k in cl.tcars})},
                    'owner_counts': {str(k): v for k, v in cl.t_owncount.items()},
                    'sample': [{'owner': k[0], 'car': k[1], 'paths': len(v['paths']), 'states': v['states'],
                                'pos': v['pos'], 'lights': v.get('lights')} for k, v in list(cl.tcars.items())[:3]]},
        'handover': cl.ext.summary() if cl.ext else None}),
          flush=True)


if __name__ == '__main__':
    main()
