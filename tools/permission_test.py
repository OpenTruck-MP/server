#!/usr/bin/env python3
"""Offline test of permissions (docs/18 "Permissions"): role allow / disallow and p:can. Stdlib only. Starts its own server with
tools/plugin_tests/permission as the only plugin, which logs what each player can do (about 15 s).

  python -I tools/permission_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
from otkey import AUTH_CHALLENGE, AUTH_PROOF, Key  # noqa: E402

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43133
JOIN, WELCOME, LEAVE, KEEPALIVE = 1, 2, 4, 5
HDR = struct.Struct('<HBBIHH')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_permission_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'permission'), os.path.join(tmp, 'plugins', 'permission'))
log, roles = os.path.join(tmp, 'server.log'), os.path.join(tmp, '_roles.txt')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def wait(want, at=0, seconds=4):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if want in text()[at:]:
            return True
        time.sleep(0.05)
    return False


def cmd(line, answer, then=None):
    """A console command: `answer` must show up in the log, and then what the test plugin sees change."""
    at = len(text())
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write(line + '\n')
    check(wait(answer, at), f'{line}: {answer}')
    if then:
        check(wait(then, at), f'  then {then}')


class Player(threading.Thread):
    """Joins with a key and stays on until stop()."""

    def __init__(self, name, key):
        super().__init__(daemon=True)
        self.name_, self.key, self.on = name, key, True
        self.start()

    def run(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.settimeout(0.05)
        pid = seq = 0

        def send(typ, body=b''):
            nonlocal seq
            seq += 1
            s.sendto(HDR.pack(0x544F, 1, typ, seq, pid, 0) + body, ('127.0.0.1', PORT))

        send(JOIN, struct.pack('<IHB', int.from_bytes(os.urandom(4), 'little') | 1, 1, len(self.name_)) + self.name_.encode())
        alive = time.monotonic()
        while self.on:
            if time.monotonic() - alive > 1:
                alive = time.monotonic()
                send(KEEPALIVE)
            try:
                d = s.recv(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            typ = HDR.unpack_from(d)[2]
            if typ == WELCOME:
                pid = HDR.unpack_from(d)[4]
            elif typ == AUTH_CHALLENGE:
                send(AUTH_PROOF, self.key.proof(d[HDR.size:]))
        send(LEAVE)

    def stop(self):
        self.on = False
        self.join()


def start():
    with open(log, 'a') as out:
        p = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                              '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
    time.sleep(1)
    return p


boss, bob = Key(), Key()
with open(roles, 'w') as f:
    f.write(f'role Admin #ff0000\nrole Helper #00ff00\nplayer {boss.id} Admin - boss\nallow admin zones.edit\nallow admin Bad!\n')
srv = start()
try:
    check('roles: line 5 ignored' in text(), 'a bad line in _roles.txt is told')
    a, b = Player('boss', boss), Player('bob', bob)
    check(wait('boss can [zones.edit]'), 'a permission from _roles.txt')
    check(wait('bob can []'), 'a player without a role can do nothing')
    cmd('role allow admin jobs.*', 'role admin: may jobs.*', 'boss can [jobs.post,jobs.remove,zones.edit]')
    cmd('role allow ADMIN Jobs.Post', 'role admin: may jobs.post')
    cmd('role disallow admin jobs.post', 'lost jobs.post, but still has it from jobs.*')
    cmd('role disallow admin jobs.*', 'role admin: lost jobs.*', 'boss can [zones.edit]')
    cmd('role allow member jobs.post', 'role everyone: may jobs.post', 'bob can [jobs.post]')
    check(wait('boss can [jobs.post,zones.edit]'), 'what everyone may, a role may too')
    cmd('role disallow member jobs.post', 'role everyone: lost jobs.post', 'bob can []')
    cmd('role allow helper *', 'role helper: may *')
    cmd(f'role set {bob.id} helper', 'role Helper', 'bob can [jobs.post,jobs.remove,jobsx.post,zones.edit]')
    cmd('roles', 'helper may: *')
    cmd('role allow nobody jobs.post', "no role 'nobody'")
    for bad in ('jobs..post', '.jobs', 'jobs.*.x', '**', 'a' * 49):
        cmd(f'role allow admin {bad}', 'a permission is like')
    cmd('role allow admin', 'usage: roles')
    cmd('role disallow admin fines.give', "admin doesn't have 'fines.give'")

    b.stop()
    check(wait('bob left false'), 'someone who left can do nothing')
    a.stop()
    srv.kill()
    srv.wait()
    at = len(text())
    srv = start()
    a, b = Player('boss', boss), Player('bob', bob)
    check(wait('bob can [jobs.post,jobs.remove,jobsx.post,zones.edit]', at) and wait('boss can [zones.edit]', at), 'the same after a restart')
    cmd('role delete helper', 'role helper deleted', 'bob can []')
    at = len(text())
    cmd('role define Helper #00ff00', 'role Helper defined')
    time.sleep(0.4)
    check('bob can' not in text()[at:], 'a new role with an old name starts without permissions')
    with open(os.path.join(tmp, '_roles_synced.txt'), 'w') as f:
        f.write('allow helper jobs.remove\n')
    check(wait('bob can [jobs.remove]', at, 8), 'permissions in the synced list count')
    cmd('role disallow helper jobs.remove', 'the synced list gives it')
    with open(roles) as f:
        check('jobs.remove' not in f.read(), "and aren't written to _roles.txt")
    check('FAIL' not in text() and '[permission] error' not in text(), 'p:can refuses names that are wrong')
    a.stop()
    b.stop()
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
