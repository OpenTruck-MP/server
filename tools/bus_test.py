#!/usr/bin/env python3
"""Offline test of ot.plugins (docs/18 "Plugins and each other"). Stdlib only. Starts its own server with
tools/plugin_tests/bus_a and bus_b and reads what bus_a logs (about 10 s).

  python -I tools/bus_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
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
PORT = 43136
JOIN, WELCOME, KEEPALIVE, CHAT_SEND = 1, 2, 5, 0x60
HDR = struct.Struct('<HBBIHH')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_bus_')
for name in ('bus_a', 'bus_b'):
    shutil.copytree(os.path.join(TOOLS, 'plugin_tests', name), os.path.join(tmp, 'plugins', name))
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


with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                            '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
try:
    time.sleep(0.7)
    send(JOIN, struct.pack('<IHB', 77, 1, 3) + b'ann')
    check(pump(lambda: '[bus_a] done' in text(), 12), 'the test plugin ran to the end')
    got = [x.split('[bus_a] ', 1)[1].strip() for x in text().splitlines() if '[bus_a] ' in x]
    for line in got:
        if line.startswith(('PASS', 'FAIL')):
            check(line.startswith('PASS'), line[5:])
    check('[bus_b] ping 1 ann' in text(), 'an event with a player')
    check('error in timer' not in text() and '[bus_a] error' not in text(), 'no errors in the caller')
    check(text().count("error in 'fail', called by bus_a") == 1, 'errors in a call are logged once in a while')
    cmd('plugin reload bus_b', 'loaded bus_b')
    at = len(text())
    pump(lambda: False, 1.2)
    msg = b'/slow'
    send(CHAT_SEND, struct.pack('<IB', 1, len(msg)) + msg)
    pump(lambda: 'cpu budget' in text()[at:], 3)
    pump(lambda: False, 0.3)
    after = text()[at:]
    print(after)
    check('error in /slow' in after or '[bus_a] error' in after, 'an endless call takes the time of the plugin that calls')
    check('bus_b disabled' not in after and srv.poll() is None, 'and the server and the other plugin go on')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
