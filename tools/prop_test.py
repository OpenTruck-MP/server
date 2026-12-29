"""World prop protocol test (OTP v1 PROP_SET / PROP_REMOVE / PROP_LIST, docs/04 + docs/07), no game needed.
usage: python tools/prop_test.py [host] [port]      (default 127.0.0.1 42870; use a test server started with
  --auth optional --prop-roles all, it creates/removes props)
  A joins and creates a prop; B joins later and must get it with the roster; A moves it, both see the move;
  A removes it, both see the removal and an empty PROP_LIST. Prints PASS/FAIL.
"""
import socket, struct, sys, time, random

HOST = sys.argv[1] if len(sys.argv) > 1 else '127.0.0.1'
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 42870
MAGIC, VER = 0x544F, 1
JOIN, WELCOME, PROP_SET, PROP_REMOVE, PROP_LIST, LEAVE, KEEPALIVE = 0x01, 0x02, 0x14, 0x15, 0x16, 0x04, 0x05
PROP_FMT = '<I3d4fQQBB'  # prop_body, 62 bytes
assert struct.calcsize(PROP_FMT) == 62

clients = []


def keepalive():
    """The server drops a player after 5 s of silence, also the one that isn't being pumped."""
    for c in clients:
        if c.id and time.time() - c.sent > 1:
            c.send(KEEPALIVE)


class Client:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.seq, self.id, self.name = 0, 0, name
        self.props, self.removed, self.lists = {}, [], []
        self.sent = 0.0
        clients.append(self)

    def send(self, typ, body=b''):
        self.seq += 1
        self.sent = time.time()
        self.s.sendto(struct.pack('<HBBIHH', MAGIC, VER, typ, self.seq, self.id, 0) + body, (HOST, PORT))

    def join(self):
        nm = self.name.encode()
        for _ in range(20):
            self.send(JOIN, struct.pack('<IHB', random.getrandbits(32), 1, len(nm)) + nm)
            self.pump(0.2)
            if self.id:
                return
        raise SystemExit(f'FAIL: {self.name} could not join {HOST}:{PORT}')

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            keepalive()
            try:
                d, _ = self.s.recvfrom(2048)
            except socket.timeout:
                continue
            if len(d) < 12:
                continue
            magic, ver, typ, seq, player, _r = struct.unpack_from('<HBBIHH', d)
            if magic != MAGIC or ver != VER:
                continue
            b = d[12:]
            if typ == WELCOME:
                self.id = player
            elif typ == PROP_SET and len(b) >= 62:
                f = struct.unpack_from(PROP_FMT, b)
                path = b[62:62 + f[-1]].decode()
                self.props[f[0]] = {'owner': player, 'pos': f[1:4], 'q': f[4:8], 'path': path}
            elif typ == PROP_REMOVE and len(b) >= 4:
                pid = struct.unpack_from('<I', b)[0]
                self.removed.append(pid)
                if pid == 0:
                    self.props.clear()
                else:
                    self.props.pop(pid, None)
            elif typ == PROP_LIST and len(b) >= 2:
                n = struct.unpack_from('<H', b)[0]
                self.lists.append(list(struct.unpack_from(f'<{n}I', b, 2)))


def prop_body(pid, pos, path):
    p = path.encode()
    return struct.pack(PROP_FMT, pid, *pos, 1.0, 0.0, 0.0, 0.0, 0, 0, 0, len(p)) + p


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        raise SystemExit('RESULT FAIL')


path = '/vehicle/car/voltison_sedan_22/ai/ai_lod1.pmd'
a = Client('propA')
a.join()
a.send(PROP_SET, prop_body(0, (100.0, 5.0, -200.0), path))
a.pump(0.5)
mine = [i for i, p in a.props.items() if p['path'] == path and p['owner'] == a.id]
check(len(mine) >= 1, f'A got its prop back with a server id {mine}')
pid = mine[-1]

b = Client('propB')
b.join()
b.pump(0.5)
check(pid in b.props and b.props[pid]['pos'] == (100.0, 5.0, -200.0), f'late joiner B got prop {pid} with the roster')
check(any(pid in l for l in b.lists), 'B got a PROP_LIST containing it')

a.send(PROP_SET, prop_body(pid, (110.0, 5.0, -200.0), path))
a.pump(0.3); b.pump(0.3)
check(b.props[pid]['pos'][0] == 110.0 and a.props[pid]['pos'][0] == 110.0, 'move reached A and B')

a.send(PROP_REMOVE, struct.pack('<I', pid))
a.pump(0.3); b.pump(0.3)
check(pid in b.removed and pid not in b.props, 'removal reached B')

b.lists.clear()
b.pump(5.5)  # the 5 s resend
check(b.lists and pid not in b.lists[-1], f'periodic PROP_LIST no longer has it ({b.lists[-1] if b.lists else None})')

a.send(PROP_SET, prop_body(0, (float('nan'), 0.0, 0.0), path))
a.pump(0.3)
check(not any(p['pos'][0] != p['pos'][0] for p in a.props.values()), 'NaN position refused')

for c in (a, b):
    c.send(LEAVE)
print('RESULT PASS')
