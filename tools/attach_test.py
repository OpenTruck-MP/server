"""Prop attachment protocol test (PROP_SET + prop_attach block, docs/04 + docs/07 "Attachment"), no game needed.
usage: python -I tools/attach_test.py [server exe] [port]
  default exe build/server/Release/opentruck_server.exe, port 42872 (one no game connects to:
  a game that joins the test server loads its fake model paths). Starts its own server with a temporary --layouts folder
  (never point this at the live server). Checks:
  attach to a joined player is relayed with the block; a late joiner gets it; an absent player or a too-big offset is
  kept as a world prop; light modes ride in flags bits 1..3; detach clears the block; layout save leaves attached props out; when the vehicle's player leaves,
  the props attached to them are removed (world props stay). Prints PASS/FAIL.
"""
import os, random, shutil, socket, struct, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 42872
HOST = '127.0.0.1'
MAGIC, VER = 0x544F, 1
JOIN, WELCOME, LEAVE, KEEPALIVE = 0x01, 0x02, 0x04, 0x05
PROP_SET, PROP_REMOVE, PROP_LIST, PROP_LAYOUT, SERVER_TEXT = 0x14, 0x15, 0x16, 0x17, 0x18
PROP_FMT = '<I3d4fQQBB'   # prop_body, 62 bytes
ATT_FMT = '<HBB3f4f'      # prop_attach, 32 bytes
PF_ATTACHED, PP_TRUCK, PP_CABIN, PP_TRAILER = 1, 1, 2, 3
LO_SAVE = 1
assert struct.calcsize(PROP_FMT) == 62 and struct.calcsize(ATT_FMT) == 32


CLIENTS = []


class Client:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.seq, self.id, self.name = 0, 0, name
        self.props, self.removed, self.texts = {}, [], []
        self.last_ka = 0.0
        self.left = False
        CLIENTS.append(self)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(struct.pack('<HBBIHH', MAGIC, VER, typ, self.seq, self.id, 0) + body, (HOST, PORT))

    def join(self):
        nm = self.name.encode()
        nonce = random.getrandbits(32)
        for _ in range(30):
            self.send(JOIN, struct.pack('<IHB', nonce, 1, len(nm)) + nm)
            self.pump(0.2)
            if self.id:
                return
        raise SystemExit(f'FAIL: {self.name} could not join {HOST}:{PORT}')

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            for c in CLIENTS:  # every joined test client, not only this one: the server drops a silent player after 5 s
                if c.id and not c.left and time.time() - c.last_ka > 1:
                    c.last_ka = time.time()
                    c.send(KEEPALIVE)
            try:
                d, _ = self.s.recvfrom(2048)
            except socket.timeout:
                continue
            except ConnectionResetError:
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
                n = f[-1]
                p = {'flags': f[-2], 'pos': f[1:4], 'path': b[62:62 + n].decode(), 'att': None}
                if f[-2] & PF_ATTACHED and len(b) >= 62 + n + 32:
                    a = struct.unpack_from(ATT_FMT, b, 62 + n)
                    p['att'] = {'player': a[0], 'part': a[1], 'off': a[3:6], 'q': a[6:10]}
                self.props[f[0]] = p
            elif typ == PROP_REMOVE and len(b) >= 4:
                pid = struct.unpack_from('<I', b)[0]
                self.removed.append(pid)
                if pid == 0:
                    self.props.clear()
                else:
                    self.props.pop(pid, None)
            elif typ == SERVER_TEXT and len(b) >= 1:
                self.texts.append(b[1:1 + b[0]].decode(errors='replace'))

    def prop(self, pid, path, pos=(100.0, 5.0, 200.0), att=None, light=0):
        p = path.encode()
        flags = (PF_ATTACHED if att else 0) | (light << 1)
        body = struct.pack(PROP_FMT, pid, *pos, 1.0, 0.0, 0.0, 0.0, 0, 0, flags, len(p)) + p
        if att:
            player, part, off = att
            body += struct.pack(ATT_FMT, player, part, 0, *off, 1.0, 0.0, 0.0, 0.0)
        self.send(PROP_SET, body)


SERVER_LOG = None


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        if SERVER_LOG and os.path.exists(SERVER_LOG):
            print('--- server log (tail) ---')
            print(''.join(open(SERVER_LOG, errors='replace').readlines()[-15:]))
        raise SystemExit('RESULT FAIL')


def newest(c, path):
    ids = [i for i, p in c.props.items() if p['path'] == path]
    return max(ids) if ids else 0


def main():
    global SERVER_LOG
    tmp = tempfile.mkdtemp(prefix='ot_attach_')
    SERVER_LOG = os.path.join(tmp, 'server.log')
    log = open(SERVER_LOG, 'w')
    srv = subprocess.Popen([EXE, '--config', 'off', '--http', 'off', '--auth', 'optional', '--prop-roles', 'all', '--port', str(PORT), '--layouts', tmp, '--name', 'attachtest'], stdout=log, stderr=log)
    try:
        time.sleep(0.5)
        sign, light, cone = '/model/sign/a.pmd', '/model/props/street/roadwork_light.pmd', '/model/cone.pmd'
        a, b = Client('attA'), Client('attB')
        a.join(); b.join()
        a.pump(0.3); b.pump(0.3)

        # attach to A's cabin roof
        a.prop(0, light, att=(a.id, PP_CABIN, (0.0, 2.8, 2.05)))
        a.pump(0.4); b.pump(0.4)
        lid = newest(b, light)
        check(lid and b.props[lid]['att'] is not None, 'attached prop relayed with its attach block')
        at = b.props[lid]['att']
        check(at['player'] == a.id and at['part'] == PP_CABIN and abs(at['off'][1] - 2.8) < 1e-4, 'block fields intact')

        # late joiner
        c = Client('attC')
        c.join(); c.pump(0.4)
        check(lid in c.props and c.props[lid]['att'] and c.props[lid]['att']['player'] == a.id, 'late joiner gets the attachment')

        # absent player / bad offset -> world prop
        a.prop(0, sign, att=(999, PP_TRUCK, (0.0, 1.0, 0.0)))
        a.prop(0, cone, att=(a.id, PP_TRUCK, (0.0, 100.0, 0.0)))
        a.pump(0.4); b.pump(0.4)
        sid, cid = newest(b, sign), newest(b, cone)
        check(sid and b.props[sid]['att'] is None and b.props[sid]['flags'] == 0, 'attach to an absent player -> world prop')
        check(cid and b.props[cid]['att'] is None, 'offset over the limit -> world prop')

        # move on the part (same id, new offset), then detach
        a.prop(lid, light, att=(a.id, PP_CABIN, (0.5, 2.8, 2.05)))
        a.pump(0.3); b.pump(0.3)
        check(abs(b.props[lid]['att']['off'][0] - 0.5) < 1e-4, 'offset change relayed')
        a.prop(lid, light, pos=(101.0, 7.0, 201.0))
        a.pump(0.3); b.pump(0.3)
        check(b.props[lid]['att'] is None and abs(b.props[lid]['pos'][1] - 7.0) < 1e-6, 'detach: block gone, world pose kept')

        # light modes (flags bits 1..3): kept on attached and world props, out-of-range values dropped
        a.prop(lid, light, att=(a.id, PP_CABIN, (0.0, 2.8, 2.05)), light=5)  # beacons
        a.prop(sid, sign, light=1)                                            # always on
        a.prop(cid, cone, light=7)                                            # not a mode
        a.pump(0.4); b.pump(0.4)
        check(b.props[lid]['flags'] == PF_ATTACHED | (5 << 1) and b.props[lid]['att'], 'light mode kept on an attached prop')
        check(b.props[sid]['flags'] == 1 << 1, 'light mode kept on a world prop')
        check(b.props[cid]['flags'] == 0, 'unknown light mode dropped')

        # attach two props to B (truck + trailer), save a layout: attached ones are left out
        a.prop(lid, light, att=(b.id, PP_TRUCK, (0.0, 3.0, 0.0)))
        a.prop(0, sign, att=(b.id, PP_TRAILER, (0.0, 4.0, 6.0)))
        a.pump(0.4); b.pump(0.4)
        tid = newest(b, sign)
        check(b.props[lid]['att']['player'] == b.id and b.props[tid]['att']['part'] == PP_TRAILER, 'attach to another player (truck, trailer)')
        world = sum(1 for p in a.props.values() if p['att'] is None)
        a.send(PROP_LAYOUT, struct.pack('<BB', LO_SAVE, 2) + b'at')
        a.pump(0.4)
        saved = open(os.path.join(tmp, 'at.props')).read().splitlines()
        rows = [l for l in saved if l and not l.startswith('#')]
        check(len(rows) == world, f'layout save leaves attached props out ({len(rows)} rows, {world} world props)')
        check(any('saved %d prop' % world in t for t in a.texts), 'save reply counts only world props')
        check(any(r.split()[10] == sign and r.split()[11] == '1' for r in rows), 'layout row keeps the light mode')

        # B leaves: its two attached props go, the rest stays
        before = set(a.props)
        b.send(LEAVE)
        b.left = True
        a.pump(0.5); c.pump(0.5)
        check(lid not in a.props and tid not in a.props, "leave removes the props attached to the player's vehicle")
        check(lid in a.removed and tid in a.removed and lid not in c.props, 'removal broadcast to everyone')
        check(set(a.props) == before - {lid, tid}, 'world props stay')
        print('RESULT PASS')
    finally:
        srv.terminate()
        srv.wait(5)
        log.close()
        shutil.rmtree(tmp, ignore_errors=True)


main()
