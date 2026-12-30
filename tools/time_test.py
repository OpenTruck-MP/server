#!/usr/bin/env python3
"""Offline test of ot.time, onShutdown and onPluginShutdown (docs/18). Stdlib only. Starts its own server with
tools/plugin_tests/time_a and time_b (and time_c, a copy of time_b) and stops it the way a host does (about 10 s).

  python -I tools/time_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43135
JOIN, WELCOME, KEEPALIVE, WORLD_TIME = 1, 2, 5, 0x12
HDR = struct.Struct('<HBBIHH')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_time_')
for name, source in (('time_a', 'time_a'), ('time_b', 'time_b'), ('time_c', 'time_b')):
    folder = os.path.join(tmp, 'plugins', name)
    shutil.copytree(os.path.join(TOOLS, 'plugin_tests', source), folder)
    with open(os.path.join(folder, 'plugin.toml')) as f:
        toml = f.read()
    with open(os.path.join(folder, 'plugin.toml'), 'w') as f:
        f.write(toml.replace(source, name))
log = os.path.join(tmp, 'server.log')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def cmd(line, answer):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write(line + '\n')
    pump(lambda: answer in text()[at:], 3)
    check(answer in text()[at:], f'{line}: {answer}')
    return text()[at:]


s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(0.05)
key, pid, seq, got, alive = Key(), 0, 0, [], 0


def send(typ, body=b''):
    global seq
    seq += 1
    s.sendto(HDR.pack(0x544F, 1, typ, seq, pid, 0) + body, ('127.0.0.1', PORT))


def pump(until, seconds):
    global pid, alive
    end = time.monotonic() + seconds
    while time.monotonic() < end and not until():
        if pid and time.monotonic() - alive > 1:
            alive = time.monotonic()
            send(KEEPALIVE)
        try:
            d = s.recv(2048)
        except (socket.timeout, ConnectionResetError):
            continue
        typ = HDR.unpack_from(d)[2]
        got.append((typ, d[HDR.size:]))
        if typ == WELCOME:
            pid = HDR.unpack_from(d)[4]
        elif typ == AUTH_CHALLENGE:
            send(AUTH_PROOF, key.proof(d[HDR.size:]))
    return until()


flags = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == 'nt' else {}
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                            '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out, **flags)
try:
    time.sleep(1)
    check('at load unknown' in text() and 'after the wrong ones unknown' in text() and 'FAIL' not in text(), 'no time yet, and wrong times are errors')
    send(JOIN, struct.pack('<IHB', 77, 1, 3) + b'ann')
    check(pump(lambda: 'slower' in text(), 5) and 'set 23:59 x100' in text(), 'set the time and the rate')
    check(any(f'later 00:0{m} x100' in text() and f'slower 00:0{m} x20' in text() for m in (1, 2)), 'it runs on past midnight, a new rate keeps the time')
    def rates():
        return [struct.unpack_from('<df', b)[1] for t, b in got if t == WORLD_TIME]
    pump(lambda: rates()[-1:] == [20], 2)  # the log can be ahead of the packet
    times = [struct.unpack_from('<df', b) for t, b in got if t == WORLD_TIME]
    check(any(abs(a - 86340) < 60 and r == 100 for a, r in times) and times[-1][1] == 20, 'players get both')
    cmd('time 08:15', 'time of day set to 08:15')
    cmd('rate 3', 'time runs at rate 3.00')
    cmd('rate 101', 'usage: rate')

    after = cmd('plugin reload time_a', 'at load 08:1')
    check('goes: time_a true' in after and after.index('goes: time_a true') < after.index('unload, bye is nil'), 'a plugin hears about itself, then onUnload')
    check(after.count('disabled: 3 errors') == 2 and srv.poll() is None, 'two plugins that both break on it are stopped once each')
    check('goes: time_b' not in after, 'and the one that is going hears nothing more')
    at = len(text())
    cmd('plugin reload time_b', 'plugins: loaded time_b')
    check('goes: time_b' not in text()[at:], 'a plugin that was not running does not count')
    after = cmd('plugin unload time_b', 'time_b unloaded')
    check('goes: time_b false' in after, 'another plugin goes')

    at = len(text())
    got.clear()
    srv.send_signal(signal.CTRL_BREAK_EVENT if os.name == 'nt' else signal.SIGTERM)
    pump(lambda: srv.poll() is not None, 5)
    pump(lambda: False, 0.2)
    end = text()[at:]
    print(end)
    check(srv.poll() is not None and 'shutdown with 1 online' in end, 'onShutdown runs while the players are still there')
    check(any(b'bye everyone' in b for _, b in got), 'and they get what it sends')
    check(end.index('shutdown with') < end.index('goes: time_a true') < end.index('unload, bye is 1'), 'then the plugins unload')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
