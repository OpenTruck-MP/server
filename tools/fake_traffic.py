"""AI traffic handover helpers for fake_client.py (docs/09 "Handover", docs/04 "Traffic"). Stdlib only.

--mirror N    act as the old owner A: copy the N moving cars of other players nearest to their owner and send them as our own,
              DELAY seconds behind the original (same pose and lane, so the copy drives ~30 m behind it instead of inside it).
              With our --center over 500 m from those cars the server hands them to the player next to them, who adopts
              its drawn copy; we then stop sending it (REMOVE). Each source car is mirrored once. --mirror-near M: only
              cars within M m of their owner (so the takeover happens where that player can see it). Trailer poses
              (TRAFFIC_TRAILERS) are copied too; --mirror-trailers: only cars with a trailer chain and trailer poses.
--accept      act as a new owner B that answers every offer with done (a new id) without a game: it keeps sending the car
              still at its last pose. Tests the old owner's side (destroying its copy) and renaming at third receivers.
Every fake with either flag sends TC_HANDOVER; every fake logs offers, done/refused relays and renames it sees.
"""
import struct
import time

TRAFFIC_CREATE, TRAFFIC_STATE, TRAFFIC_REMOVE = 0x19, 0x1a, 0x1b
TRAFFIC_LANE, TRAFFIC_HANDOVER, TRAFFIC_TRAILERS = 0x1d, 0x1e, 0x1f
TTRAILER_POSE = struct.Struct('<3i4h')                               # 20
STATE, TCREATE_B, TSTATE_H, TCAR_B, TREMOVE_H = 0x10, struct.Struct('<IBB'), struct.Struct('<IB'), struct.Struct('<I3i4hHI'), struct.Struct('<BH')
TLANE_H, TLANE_CAR = struct.Struct('<IB'), struct.Struct('<IQHBf')  # 5, 19
THANDOVER = struct.Struct('<BHII')                                   # 11: op, from, car, new_car
TH_OFFER, TH_DONE, TH_REFUSED = 0, 1, 2
TC_SHARED, TC_HANDOVER = 1, 2
OPS = {TH_OFFER: 'offer', TH_DONE: 'done', TH_REFUSED: 'refused'}
MAX_CARS_PER_PACKET, MAX_LANES_PER_PACKET = 39, 62


def log(*a):
    print(time.strftime('%H:%M:%S'), *a, flush=True)


def trailer_chain(tail):
    """The trailer chain from a TRAFFIC_CREATE body after the car id ('' when none or no spawn spec)."""
    try:
        count, off = tail[1], 2
        for _ in range(count):
            off += 1 + tail[off]
        off += 1 + tail[off]  # chain
        return tail[off + 1:off + 1 + tail[off]].decode(errors='replace')
    except IndexError:
        return ''


def lerp(a, b, u):
    return [x + (y - x) * u for x, y in zip(a, b)]


def qlerp(a, b, u):
    """Normalized lerp of two quaternions on the same hemisphere (q and -q are one rotation; a physics actor's sign flips)."""
    if sum(x * y for x, y in zip(a, b)) < 0:
        b = [-y for y in b]
    q = lerp(a, b, u)
    n = sum(x * x for x in q) ** 0.5
    return [x / n for x in q] if n > 1e-6 else list(a)


class Source:
    """Another player's car as we receive it: create body (after the car id), states and lanes on its owner's clock."""
    def __init__(self):
        self.create_tail = None
        self.keys = []   # (t_ms, pos, q, speed, lights)
        self.lanes = []  # (t_ms, item, lane, kind, dist)
        self.tkeys = []  # (t_ms, [(pos, q), ...]) trailer poses
        self.last_rx = 0.0


def right_of(q):
    """Unit vector to the right (+X) of a pose, flat on the ground. q = w, x, y, z."""
    w, x, y, z = q
    rx, rz = 1 - 2 * (y * y + z * z), 2 * (x * z - w * y)
    n = (rx * rx + rz * rz) ** 0.5
    return (rx / n, 0.0, rz / n) if n > 1e-6 else (0.0, 0.0, 0.0)


class TrafficExt:
    def __init__(self, cl, mirror=0, delay=2.0, accept=False, center=None, near=0, trailers_only=False, side=0.0):
        self.cl, self.mirror, self.delay, self.accept, self.near = cl, mirror, delay, accept, near
        self.trailers_only = trailers_only
        self.side = side  # m to the right of the original (negative = left), so a stopped copy isn't inside it
        self.center = center or [0, 0, 0]
        self.sources = {}     # (owner, car) -> Source
        self.player_pos = {}  # player id -> (x, y, z) from STATE
        self.mirrors = {}     # our car id -> (owner, car) source
        self.used = set()     # sources mirrored once already
        self.accepted = {}    # our car id -> [create_tail, pos, q, lights]
        self.next_id = 1000
        self.next_create = self.next_lane = self.next_state = 0.0
        self.stats = {'offers': 0, 'done_sent': 0, 'given': 0, 'renames': 0, 'refused_seen': 0, 'mirrored': 0}

    def caps(self):
        return TC_SHARED | (TC_HANDOVER if self.mirror or self.accept else 0)

    # ---- receiving ----
    def handle(self, typ, pid, b):
        """Called for every packet before fake_client's own handling; True = consumed."""
        now = time.monotonic()
        if typ == STATE and len(b) >= 29:
            self.player_pos[pid] = struct.unpack_from('<3d', b, 5)
        elif typ == TRAFFIC_CREATE and len(b) >= TCREATE_B.size and pid != self.cl.id:
            car = TCREATE_B.unpack_from(b)[0]
            self.sources.setdefault((pid, car), Source()).create_tail = b[4:]
        elif typ == TRAFFIC_STATE and len(b) >= TSTATE_H.size and pid != self.cl.id:
            t_ms, count = TSTATE_H.unpack_from(b)
            for i in range(count):
                if TSTATE_H.size + (i + 1) * TCAR_B.size > len(b):
                    break
                v = TCAR_B.unpack_from(b, TSTATE_H.size + i * TCAR_B.size)
                src = self.sources.get((pid, v[0]))
                if not src:
                    continue
                if src.keys and t_ms <= src.keys[-1][0]:
                    continue
                src.keys.append((t_ms, [x / 100.0 for x in v[1:4]], [x / 32767.0 for x in v[4:8]], v[8] / 100.0, v[9]))
                src.keys = src.keys[-100:]
                src.last_rx = now
        elif typ == TRAFFIC_REMOVE and len(b) >= TREMOVE_H.size and pid != self.cl.id:
            flags, count = TREMOVE_H.unpack_from(b)
            ids = struct.unpack_from(f'<{count}I', b, TREMOVE_H.size) if count else ()
            for k in [k for k in self.sources if k[0] == pid and (flags & 1 or k[1] in ids)]:
                del self.sources[k]
        elif typ == TRAFFIC_LANE and len(b) >= TLANE_H.size:
            t_ms, count = TLANE_H.unpack_from(b)
            for i in range(count):
                if TLANE_H.size + (i + 1) * TLANE_CAR.size > len(b):
                    break
                car, item, lane, kind, dist = TLANE_CAR.unpack_from(b, TLANE_H.size + i * TLANE_CAR.size)
                src = self.sources.get((pid, car))
                if src:
                    src.lanes.append((t_ms, item, lane, kind, dist))
                    src.lanes = src.lanes[-20:]
            return True
        elif typ == TRAFFIC_TRAILERS and len(b) >= 5:
            t_ms, count = TSTATE_H.unpack_from(b)
            off = 5
            for _ in range(count):
                if off + 5 > len(b):
                    break
                car, n = struct.unpack_from('<IB', b, off)
                off += 5
                if off + n * TTRAILER_POSE.size > len(b):
                    break
                poses = []
                for k in range(n):
                    v = TTRAILER_POSE.unpack_from(b, off + k * TTRAILER_POSE.size)
                    poses.append(([x / 100.0 for x in v[0:3]], [x / 32767.0 for x in v[3:7]]))
                off += n * TTRAILER_POSE.size
                src = self.sources.get((pid, car))
                if src and (not src.tkeys or t_ms > src.tkeys[-1][0]):
                    src.tkeys.append((t_ms, poses))
                    src.tkeys = src.tkeys[-100:]
            return True
        elif typ == TRAFFIC_HANDOVER and len(b) >= THANDOVER.size:
            self.on_handover(pid, *THANDOVER.unpack_from(b))
            return True
        return False

    def on_handover(self, pid, op, frm, car, new_car):
        if op == TH_OFFER:
            self.stats['offers'] += 1
            src = self.sources.get((frm, car))
            if not self.accept or not src or not src.keys:
                log(f'handover: offer of car {car} of player {frm}: refusing ({"no --accept" if not self.accept else "unknown car"})')
                self.cl.send(TRAFFIC_HANDOVER, THANDOVER.pack(TH_REFUSED, frm, car, 0))
                return
            mine = self.next_id
            self.next_id += 1
            k = src.keys[-1]
            self.accepted[mine] = [src.create_tail, k[1], k[2], k[4]]
            self.send_creates([mine])
            self.cl.send(TRAFFIC_HANDOVER, THANDOVER.pack(TH_DONE, frm, car, mine))
            self.stats['done_sent'] += 1
            log(f'handover: took car {car} of player {frm} as our car {mine} (held at its last pose)')
        elif op == TH_DONE and frm == self.cl.id:
            src = self.mirrors.pop(car, None)
            self.used.add((pid, new_car))  # the taker's new car is our copy: mirroring it again would chain forever
            self.cl.send(TRAFFIC_REMOVE, TREMOVE_H.pack(0, 1) + struct.pack('<I', car))
            self.stats['given'] += 1
            log(f'handover: our car {car} (mirror of {src}) is player {pid}\'s car {new_car} now; removed ours')
        elif op == TH_DONE:
            self.stats['renames'] += 1
            tc = self.cl.tcars.pop((frm, car), None)
            if tc is not None:
                self.cl.tcars[(pid, new_car)] = tc
            log(f'handover: car {car} of player {frm} is player {pid}\'s car {new_car} now (renamed {"ours" if tc else "nothing here"})')
        elif op == TH_REFUSED:
            self.stats['refused_seen'] += 1

    # ---- sending ----
    def send_creates(self, ids):
        for mine in ids:
            tail = self.accepted[mine][0] if mine in self.accepted else self.sources[self.mirrors[mine]].create_tail
            if tail:
                self.cl.send(TRAFFIC_CREATE, struct.pack('<I', mine) + tail)

    def sample(self, src, t):
        keys = src.keys
        if t <= keys[0][0]:
            return None
        for a, b in zip(keys, keys[1:]):
            if a[0] <= t <= b[0]:
                u = (t - a[0]) / (b[0] - a[0]) if b[0] > a[0] else 0
                return lerp(a[1], b[1], u), qlerp(a[2], b[2], u), a[3] + (b[3] - a[3]) * u, a[4]
        return None

    def sample_trailers(self, src, t):
        keys = src.tkeys
        if not keys or t < keys[0][0]:
            return None
        for a, b in zip(keys, keys[1:]):
            if a[0] <= t <= b[0] and len(a[1]) == len(b[1]):
                u = (t - a[0]) / (b[0] - a[0]) if b[0] > a[0] else 0
                return [(lerp(pa[0], pb[0], u), qlerp(pa[1], pb[1], u)) for pa, pb in zip(a[1], b[1])]
        return keys[-1][1] if t >= keys[-1][0] else None

    def pick_mirrors(self, now):
        if len(self.mirrors) >= self.mirror:
            return
        cands = []
        for key, src in self.sources.items():
            if key in self.used or not src.create_tail or len(src.keys) < 2 or now - src.last_rx > 1:  # lanes optional (fakes send none)
                continue
            span = (src.keys[-1][0] - src.keys[0][0]) / 1000.0
            p = src.keys[-1][1]
            from_us = ((p[0] - self.center[0]) ** 2 + (p[2] - self.center[2]) ** 2) ** 0.5
            owner = self.player_pos.get(key[0])
            if span < self.delay + 0.5 or src.keys[-1][3] < 5 or from_us < 550 or not owner:
                continue
            from_owner = ((p[0] - owner[0]) ** 2 + (p[2] - owner[2]) ** 2) ** 0.5
            if self.near and from_owner > self.near:
                continue
            if self.trailers_only and (not trailer_chain(src.create_tail) or not src.tkeys):
                continue
            cands.append((from_owner, key))
        for dist, key in sorted(cands)[:self.mirror - len(self.mirrors)]:
            mine = self.next_id
            self.next_id += 1
            self.mirrors[mine] = key
            self.used.add(key)
            self.stats['mirrored'] += 1
            self.send_creates([mine])
            log(f'mirror: our car {mine} copies car {key[1]} of player {key[0]} ({dist:.0f} m from its owner), {self.delay:.1f} s behind')

    def tick(self, now, t_ms):
        """Every STATE tick; sends at 10 Hz (states), 2 Hz (lanes), 0.2 Hz (creates). t_ms = our traffic clock."""
        if not (self.mirror or self.accepted) or now < self.next_state:
            return
        self.next_state = now + 0.1
        if self.mirror:
            self.pick_mirrors(now)
        cars, lanes, gone, trailers = [], [], [], []
        for mine, key in list(self.mirrors.items()):
            src = self.sources.get(key)
            if not src or now - src.last_rx > 3:
                gone.append(mine)
                continue
            t = src.keys[-1][0] - self.delay * 1000
            s = self.sample(src, t)
            if not s:
                continue
            pos, q, speed, lights = s
            shift = [self.side * r for r in right_of(q)]  # the trailers move by the same vector, so the hitch stays together
            pos = [a + b for a, b in zip(pos, shift)]
            cars.append(TCAR_B.pack(mine, *(round(x * 100) for x in pos), *(round(max(-1, min(1, x)) * 32767) for x in q),
                                    round(speed * 100), lights))
            tr = self.sample_trailers(src, t)
            if tr:
                tr = [([a + b for a, b in zip(p, shift)], tq) for p, tq in tr]
                trailers.append(struct.pack('<IB', mine, len(tr)) + b''.join(
                    TTRAILER_POSE.pack(*(round(x * 100) for x in p), *(round(max(-1, min(1, x)) * 32767) for x in q)) for p, q in tr))
            lane = [ln for ln in src.lanes if ln[0] <= t]
            if lane:  # the lane report just before the sampled time, advanced along the lane to it
                lt, item, idx, kind, dist = lane[-1]
                lanes.append(TLANE_CAR.pack(mine, item, idx, kind, dist + speed * (t - lt) / 1000.0))
        for mine, (tail, pos, q, lights) in self.accepted.items():
            cars.append(TCAR_B.pack(mine, *(round(x * 100) for x in pos), *(round(max(-1, min(1, x)) * 32767) for x in q), 0, lights))
        for mine in gone:
            del self.mirrors[mine]
            self.cl.send(TRAFFIC_REMOVE, TREMOVE_H.pack(0, 1) + struct.pack('<I', mine))
            log(f'mirror: our car {mine} lost its source; removed')
        if now >= self.next_create:
            self.next_create = now + 5
            self.send_creates(list(self.mirrors) + list(self.accepted))
        for i in range(0, len(cars), MAX_CARS_PER_PACKET):
            part = cars[i:i + MAX_CARS_PER_PACKET]
            self.cl.send(TRAFFIC_STATE, TSTATE_H.pack(t_ms & 0xFFFFFFFF, len(part)) + b''.join(part) +
                         struct.pack('<H', len(self.mirrors) + len(self.accepted)))
        for i in range(0, len(trailers), 15):  # <= 15 cars x 65 B per packet
            part = trailers[i:i + 15]
            self.cl.send(TRAFFIC_TRAILERS, TSTATE_H.pack(t_ms & 0xFFFFFFFF, len(part)) + b''.join(part))
        if lanes and now >= self.next_lane:
            self.next_lane = now + 0.5
            for i in range(0, len(lanes), MAX_LANES_PER_PACKET):
                part = lanes[i:i + MAX_LANES_PER_PACKET]
                self.cl.send(TRAFFIC_LANE, TLANE_H.pack(t_ms & 0xFFFFFFFF, len(part)) + b''.join(part))

    def summary(self):
        return dict(self.stats, mirroring=len(self.mirrors), accepted=len(self.accepted))
