#!/usr/bin/env python3
"""Offline test of plugin storage (docs/18 "Storage"). Stdlib only. Starts its own server with tools/plugin_tests/store as the only
plugin, reads what that logs, kills the server and starts it again (about 10 s).

  python -I tools/store_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import json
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
PORT = 43130
JOIN, WELCOME, LEAVE, KEEPALIVE = 1, 2, 4, 5
HDR = struct.Struct('<HBBIHH')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_store_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'store'), os.path.join(tmp, 'plugins', 'store'))
db = os.path.join(tmp, 'plugin_data', 'store.sqlite')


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
        return [x.split('[store] ', 1)[1].strip() for x in f if '[store] ' in x]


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


key = Key()
srv, log = start(1)
try:
    for line in lines(log):
        if line.startswith(('PASS', 'FAIL')):
            check(line.startswith('PASS'), line[5:])
    check(lines(log)[0] == 'start 1' and len(lines(log)) == 20, 'the test plugin ran')
    visit('ann', key)
    check('join ann visits nil left nil' in lines(log), 'a new player has nothing')
    check('leave ann saved true' in lines(log), 'saving in onPlayerLeave works')
    srv.kill()  # no time to clean up
    srv.wait()

    srv, log = start(2)
    got = lines(log)
    check(got[0] == 'start 2', 'values are there after the server was killed')
    for line in got:
        if line.startswith(('PASS', 'FAIL')):
            check(line.startswith('PASS'), line[5:])
    visit('renamed', key)
    check('join renamed visits 1 left true' in lines(log), "a player's values follow the key, not the name")
    srv.kill()
    srv.wait()
    srv, log = start(3, '--auth', 'optional')
    visit('nokey', None)
    check('join nokey visits nil left nil' in lines(log) and 'set false' in lines(log), 'a player without a key gets nothing saved')
    srv.kill()
    srv.wait()

    con = sqlite3.connect(db)
    rows = dict(con.execute("SELECT key, value FROM kv WHERE scope = ?", (key.id,)).fetchall())
    check(rows == {'visits': '2', 'left': 'true'}, 'the file opens in any SQLite tool')
    check(json.loads(con.execute("SELECT value FROM kv WHERE scope = '' AND key = 'table'").fetchone()[0])['text'] == 'q"\\\n\tü€🚚', 'values are plain JSON')
    con.execute("UPDATE kv SET value = '{broken' WHERE key = 'table'")
    con.commit()
    con.close()
    with open(os.path.join(tmp, 'plugins', 'store', 'server', 'init.luau'), 'w') as f:
        f.write('local ot = require("@opentruck")\nlocal n = 0\nlocal big = string.rep("x", 60000)\n'
                'ot.log("broken", ot.store.get("table"))\n'
                'local t = 0\nt = ot.every(0.1, function()\n    for _ = 1, 20 do\n        n += 1\n        local ok, why = ot.store.set("fill" .. n, big)\n'
                '        if not ok then\n            ot.log("full", n > 900 and n < 1200, why, ot.store.get("fill5") == big, ot.store.get("starts"))\n'
                '            ot.cancel(t)\n            return\n        end\n    end\nend)\n')
    srv, log = start(4)
    end = time.monotonic() + 20
    while time.monotonic() < end and not any(x.startswith('full') for x in lines(log)):
        time.sleep(0.3)
    got = lines(log)
    check('broken nil' in got, 'a broken value reads as nil')
    check("full true the plugin's storage is full true 3" in got, f'full at 64 MB, and what was saved stays ({got[-1]})')
    srv.kill()
    srv.wait()
    for f in (db, db + '-wal', db + '-shm'):
        if os.path.exists(f):
            os.remove(f)
    with open(db, 'wb') as f:
        f.write(b'not a database at all ' * 500)
    with open(os.path.join(tmp, 'plugins', 'store', 'server', 'init.luau'), 'w') as f:
        f.write('local ot = require("@opentruck")\not.log("get", ot.store.get("a"))\not.log("set", ot.store.set("a", 1))\n')
    srv, log = start(5)
    got = lines(log)
    check('get nil' in got and any(x.startswith("set false can't use") for x in got), 'a damaged file: refused, the server goes on')
    with open(db, 'rb') as f:
        check(f.read(22) == b'not a database at all ', 'and it is left as it was')
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
