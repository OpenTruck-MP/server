#!/usr/bin/env python3
"""Offline test of shared ban lists (docs/04 "Shared ban lists", src/admin/shared_bans.cpp): a small website on 127.0.0.1 has the lists.
Stdlib only, starts its own servers (about 30 s).

  python -I tools/ban_list_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import http.server
import os
import random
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
PORT, SITE = 43203, 43204
JOIN, WELCOME, REFUSE, KEEPALIVE, PLAYER_REMOVE = 1, 2, 3, 5, 7
HDR = struct.Struct('<HBBIHH')
URL = f'http://127.0.0.1:{SITE}/bans.txt'
fails, servers = 0, []
tmp = tempfile.mkdtemp(prefix='ot_banlist_')
log, lists = os.path.join(tmp, 'server.log'), os.path.join(tmp, '_shared_bans.txt')
page = {'status': 200, 'body': '', 'asked': 0}


class Site(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        page['asked'] += 1
        body = page['body'].encode()
        self.send_response(page['status'])
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


threading.Thread(target=http.server.ThreadingHTTPServer(('127.0.0.1', SITE), Site).serve_forever, daemon=True).start()


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def start():
    with open(log, 'a') as out:
        servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--auth', 'required', '--http', 'off', '--plugins', 'off',
                                         '--max-per-ip', '0', '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out))
    time.sleep(1)


def stop():
    servers[-1].kill()
    servers[-1].wait()


class Player:
    """Joins and keeps the connection. .state: 'in', or 'out: <why>'."""

    def __init__(self, name, key):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.name, self.key, self.id, self.seq, self.state = name, key, 0, 0, ''
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        self.run(0.8)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def run(self, secs):
        end = time.monotonic() + secs
        while time.monotonic() < end:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                time.sleep(0.02)
                continue
            typ, about, body = d[3], HDR.unpack_from(d)[4], d[HDR.size:]
            if typ == AUTH_CHALLENGE:
                self.send(AUTH_PROOF, self.key.proof(body))
            elif typ == WELCOME:
                self.id, self.state = about, 'in'
            elif typ == REFUSE or (typ == PLAYER_REMOVE and about == self.id):
                self.state = f'out {body[0]}: ' + (body[2:2 + body[1]].decode() if len(body) > 1 else '')
        if self.id:
            self.send(KEEPALIVE)
        return self.state


def console(line, wait=0.9):
    at = len(text())
    with open(os.path.join(tmp, 'cmd.new'), 'w') as f:
        f.write(line + '\n')
    os.replace(os.path.join(tmp, 'cmd.new'), os.path.join(tmp, 'cmd.txt'))
    time.sleep(wait)
    return text()[at:]


try:
    ann, bob, cat = Key(), Key(), Key()
    page['body'] = f'# a list\n{bob.id} ramming at the port\n{Key().id}\n'
    start()
    check(Player('Bob', bob).state == 'in', 'nobody is on a list yet')
    check("ban lists" not in text(), 'nothing is said without lists')
    got = console(f'banlist add {URL}', 1.5)
    check('added ' + URL in got and '2 players on ' + URL in got, 'a list is added and read', got)
    check('banned player' in text() and page['asked'] == 1, 'Bob, who is on, is removed')
    got = Player('Bob', bob).state
    check(got == "out 4: you're on a ban list this server uses: ramming at the port", "and can't come back", got)
    check(Player('Ann', ann).state == 'in', 'others can')

    page['status'] = 500
    got = console('banlist update', 1.5)
    check('answered 500. The last copy stays in use' in got, 'a broken site', got)
    check('ramming' in Player('Bob', bob).state, 'changes nothing')
    page.update(status=200, body='<!doctype html>\n<p>Not found\n')
    check("isn't a ban list" in console('banlist update', 1.5), 'neither does some web page')

    stop()
    page['status'] = 500
    start()
    check('1 lists' in text() and '2 players from the last time' in text(), 'the copy is there after a restart')
    check('ramming' in Player('Bob', bob).state, 'and used')

    console(f'banlist ignore {bob.id}')
    check(Player('Bob', bob).state == 'in', 'ignore lets Bob in')
    page.update(status=200, body=f'{cat.id} {"x" * 500}\n{ann.id} no\n{bob.id} no\n')
    console('role define mod #ff0000')
    console(f'role set {ann.id} mod')
    got = console('banlist update', 1.5)
    check('3 players on' in got, 'a new version of the list', got)
    got = Player('Cat', cat).state
    check('xxx' in got and len(got) < 210, 'a long reason is cut', got)
    check(Player('Ann', ann).state == 'in', 'who has a role here is safe')

    console(f'ban key {cat.id} 7d stole #4 trailers')
    console('ban name Zed')
    got = console('banlist export')
    with open(os.path.join(tmp, 'ban_list.txt'), encoding='utf-8') as f:
        mine = f.read().splitlines()[1:]
    check('1 bans written' in got and mine == [f'{cat.id} stole  4 trailers'], 'export has keys only', mine)

    got = console(f'banlist remove {URL}')
    with open(lists, encoding='utf-8') as f:
        left = f.read()
    check('removed ' + URL in got and URL not in left and f'ignore {bob.id}' in left and '# Ban lists' in left, 'remove keeps the rest of the file', left)
    got = console('banlist')
    check('ban lists: 0' in got and f'{bob.id} may play' in got, 'banlist', got)
    with open(lists, 'a') as f:
        f.write(f'{URL}\nhello there\n')
    time.sleep(5.5)
    check('the file changed, 1 lists' in text() and 'line 5 ignored' in text(), 'the file can be edited by hand', text()[-600:])
    check('ignored, it needs' not in console('banlist add ftp://x'), 'a bad address is refused')
finally:
    stop()
    if fails:
        print(text())
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
