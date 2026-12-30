#!/usr/bin/env python3
"""Offline test of money (docs/18 "Money"). Stdlib only. Starts its own server with tools/plugin_tests/money_a and
money_b, reads what they log, uses the console commands and restarts the server (about 10 s).

  python -I tools/money_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43132
JOIN, WELCOME, LEAVE, KEEPALIVE = 1, 2, 4, 5
HDR = struct.Struct('<HBBIHH')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_money_')
for name in ('money_a', 'money_b'):
    shutil.copytree(os.path.join(TOOLS, 'plugin_tests', name), os.path.join(tmp, 'plugins', name))
db = os.path.join(tmp, '_money.sqlite')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def start(n, *args):
    log = os.path.join(tmp, f'server{n}.log')
    with open(log, 'w') as out:
        p = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                              '--cmd', os.path.join(tmp, 'cmd.txt'), *args], stdout=out, stderr=out)
    time.sleep(1)
    return p, log


def lines(log):
    with open(log, encoding='utf-8', errors='replace') as f:
        return [x.split('] ', 1)[1].strip() for x in f if '[money_' in x]


def visit(name, key):
    """Joins, stays a moment and leaves."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(0.05)
    pid = seq = 0

    def send(typ, body=b''):
        nonlocal seq
        seq += 1
        s.sendto(HDR.pack(0x544F, 1, typ, seq, pid, 0) + body, ('127.0.0.1', PORT))

    send(JOIN, struct.pack('<IHB', int.from_bytes(os.urandom(4), 'little') | 1, 1, len(name)) + name.encode())
    end = time.monotonic() + 1
    while time.monotonic() < end:
        try:
            d = s.recv(2048)
        except (socket.timeout, ConnectionResetError):
            continue
        typ = HDR.unpack_from(d)[2]
        if typ == WELCOME:
            pid = HDR.unpack_from(d)[4]
        elif typ == AUTH_CHALLENGE and key:
            send(AUTH_PROOF, key.proof(d[HDR.size:]))
    send(LEAVE)
    time.sleep(0.4)


def text(log):
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def cmd(line, answer):
    at = len(text(log))
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write(line + '\n')
    end = time.monotonic() + 3
    while time.monotonic() < end and answer not in text(log)[at:]:
        time.sleep(0.05)
    check(answer in text(log)[at:], f'{line}: {answer}')


key = Key()
srv, log = start(1)
try:
    visit('ann', key)
    got = lines(log)
    for line in got:
        if line.startswith(('PASS', 'FAIL')):
            check(line.startswith('PASS'), line[5:])
    check('join ann has 0' in got and 'add true nil' in got, 'a new player starts at 0 and can get money')
    check('b sees ann 200' in got, 'the other plugin sees the same balance')
    check('leave ann true 205' in got, 'money in onPlayerLeave')
    cmd(f'money add {key.id} 95', 'has 300')
    cmd(f'money add {key.id.upper()} -301', 'nothing changed: not enough money')
    cmd(f'money {key.id}', 'has 300')
    cmd('money', f'{key.id} ann: 300')
    for bad in ('money add', f'money add {key.id}', f'money add {key.id} lots', f'money set {key.id} 1.5', f'money set {key.id} nan', f'money set {key.id} 5 6'):
        cmd(bad, 'usage: money')
    cmd('money set 99 5', "no player with id or key '99'")
    srv.kill()  # no time to clean up
    srv.wait()

    srv, log = start(2)
    check('start 7' in lines(log), 'balances are there after the server was killed')
    visit('renamed', key)
    check('join renamed has 300' in lines(log), 'a balance follows the key, not the name')
    cmd('money', f'{key.id} renamed: 305')
    srv.kill()
    srv.wait()

    srv, log = start(3, '--auth', 'optional')
    visit('nokey', None)
    got = lines(log)
    check('join nokey has 0' in got and 'add false this player has no key' in got and 'PASS setMoney of nokey' in got, 'a player without a key has no money')
    srv.kill()
    srv.wait()

    con = sqlite3.connect(db)
    check(con.execute('SELECT balance FROM money WHERE key = ?', (key.id,)).fetchone() == (305,), 'the file opens in any SQLite tool')
    con.close()
    for f in (db, db + '-wal', db + '-shm'):
        if os.path.exists(f):
            os.remove(f)
    with open(db, 'wb') as f:
        f.write(b'not a database at all ' * 500)
    srv, log = start(4)
    cmd('money set 0123456789abcdef 5', "can't use the money file")
    with open(db, 'rb') as f:
        check(f.read(22) == b'not a database at all ', 'a damaged file is left as it was')
    check(text(log).count('Fix or move the file') == 1 and srv.poll() is None, 'the log says so once and the server goes on')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
