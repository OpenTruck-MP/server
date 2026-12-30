"""Prop layout test (OTP PROP_LAYOUT / SERVER_TEXT and the server's autosave, docs/04 + docs/07), no game needed.
usage: python tools/layout_test.py [server_exe] [port]
  default exe build/server/Release/opentruck_server.exe, port 42871. Starts its own server with a temporary --layouts folder:
  save/clear/load a named layout, list, bad name, then restart the server and check the autosave restored the props.
"""
import os, shutil, socket, struct, subprocess, sys, tempfile, time, random

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 42871
DIR = tempfile.mkdtemp(prefix='ot_layouts_')
MAGIC, VER = 0x544F, 1
JOIN, WELCOME, LEAVE = 0x01, 0x02, 0x04
PROP_SET, PROP_REMOVE, PROP_LIST, PROP_LAYOUT, SERVER_TEXT = 0x14, 0x15, 0x16, 0x17, 0x18
LO_SAVE, LO_LOAD, LO_LIST, LO_DELETE = 1, 2, 3, 4
PROP_FMT = '<I3d4fQQBB'


def start():
    return subprocess.Popen([EXE, '--config', 'off', '--http', 'off', '--auth', 'optional', '--prop-roles', 'all', '--port', str(PORT), '--layouts', DIR, '--name', 'layouttest'],
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class Client:
    def __init__(self):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.settimeout(0.05)
        self.seq, self.id = 0, 0
        self.props, self.texts = {}, []

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(struct.pack('<HBBIHH', MAGIC, VER, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def join(self):
        for _ in range(25):
            self.send(JOIN, struct.pack('<IHB', random.getrandbits(32), 1, 6) + b'layout')
            self.pump(0.2)
            if self.id:
                return
        raise SystemExit('FAIL: could not join')

    def pump(self, secs):
        end = time.time() + secs
        while time.time() < end:
            try:
                d, _ = self.s.recvfrom(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            magic, ver, typ, seq, player, _r = struct.unpack_from('<HBBIHH', d)
            b = d[12:]
            if typ == WELCOME:
                self.id = player
            elif typ == PROP_SET:
                f = struct.unpack_from(PROP_FMT, b)
                self.props[f[0]] = (f[1:4], b[62:62 + f[-1]].decode())
            elif typ == PROP_REMOVE:
                pid = struct.unpack_from('<I', b)[0]
                if pid == 0:
                    self.props.clear()
                else:
                    self.props.pop(pid, None)
            elif typ == SERVER_TEXT:
                self.texts.append(b[1:1 + b[0]].decode())

    def layout(self, op, name=''):
        n = name.encode()
        self.send(PROP_LAYOUT, struct.pack('<BB', op, len(n)) + n)
        self.pump(0.4)

    def leave(self):
        self.send(LEAVE)


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        srv.kill()
        raise SystemExit('RESULT FAIL')


def prop(pos, path):
    p = path.encode()
    return struct.pack(PROP_FMT, 0, *pos, 1.0, 0.0, 0.0, 0.0, 0, 0, 0, len(p)) + p


srv = start()
time.sleep(0.8)
c = Client()
c.join()
c.send(PROP_SET, prop((1.5, 2.0, 3.0), '/model/barrier/road/tx_plastic_barrier02.pmd'))
c.send(PROP_SET, prop((-4.0, 2.0, 9.25), '/vehicle/car/voltison_sedan_22/ai/ai_lod1.pmd'))
c.pump(0.5)
check(len(c.props) == 2, 'two props created')

c.layout(LO_SAVE, 'event1')
check(any("saved 2 prop(s) as layout 'event1'" in t for t in c.texts), f'save reply: {c.texts[-1:]}')
check(os.path.exists(os.path.join(DIR, 'event1.props')), 'event1.props written')

c.send(PROP_REMOVE, struct.pack('<I', 0))
c.pump(0.3)
check(not c.props, 'cleared')

c.layout(LO_LOAD, 'event1')
paths = sorted(p for _, p in c.props.values())
check(len(c.props) == 2 and any(pos == (1.5, 2.0, 3.0) for pos, _ in c.props.values()),
      f'load brought both back with exact positions {paths}')

c.layout(LO_LIST)
check(any('1 layout(s): event1' in t for t in c.texts), f'list: {c.texts[-1:]}')
c.layout(LO_SAVE, '../evil')
check(any('layout name must be' in t for t in c.texts), 'bad name refused')
c.layout(LO_LOAD, 'nope')
check(any("no layout 'nope'" in t for t in c.texts), 'missing layout reported')

c.pump(2.5)  # autosave fires 2 s after the last change
check(os.path.exists(os.path.join(DIR, '_autosave.props')), '_autosave.props written')
c.leave()
srv.kill()
srv.wait()

srv = start()  # restart: the autosave should come back
time.sleep(0.8)
c2 = Client()
c2.join()
c2.pump(0.5)
check(len(c2.props) == 2, f'after restart the autosave restored {len(c2.props)} prop(s)')
c2.layout(LO_DELETE, 'event1')
check(any("deleted layout 'event1'" in t for t in c2.texts) and not os.path.exists(os.path.join(DIR, 'event1.props')), 'delete')
c2.leave()
srv.kill()
srv.wait()
shutil.rmtree(DIR, ignore_errors=True)
print('RESULT PASS')
