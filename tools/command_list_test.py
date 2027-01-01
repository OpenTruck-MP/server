#!/usr/bin/env python3
"""Offline test of the command list players get for their chat (COMMANDS, docs/04 "Chat", src/command_list.cpp): by role, with plugins'
commands and zone names. Stdlib only, starts its own server (about 20 s).

  python tools/command_list_test.py [path to opentruck_server.exe]
"""
import os
import random
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43330
JOIN, WELCOME, STATE, COMMANDS = 1, 2, 0x10, 0x63
HDR, STATE_B, HEAD = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI'), struct.Struct('<IBBB')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_commands_')
cmd, log = (os.path.join(tmp, name) for name in ('cmd.txt', 'server.log'))
PLUGIN = '''local ot = require("@opentruck")
ot.onCommand("roll", function() end, "[how many sides] - roll a die")
ot.onCommand("cam", function() end, "<on|off> <player>")
ot.onCommand("plain", function() end)
ot.onCommand("odd", function() end, "<never closed")
ot.onCommand("list", function() end, "- my own list")
ot.onCommand("long", function() end, string.rep("é", 300))
'''


def check(ok, what, got=None):
    global fails
    print('PASS' if ok else 'FAIL', what, '' if ok or got is None else f'(got {got})', flush=True)
    fails += not ok


class Player:
    def __init__(self, name):
        self.s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.s.setblocking(False)
        self.id, self.seq, self.packets, self.pages, self.sizes = 0, 0, 0, {}, []
        self.send(JOIN, struct.pack('<IHB', random.getrandbits(32) | 1, 1, len(name)) + name.encode())
        players.append(self)

    def send(self, typ, body=b''):
        self.seq += 1
        self.s.sendto(HDR.pack(0x544F, 1, typ, self.seq, self.id, 0) + body, ('127.0.0.1', PORT))

    def step(self):
        while True:
            try:
                d = self.s.recv(2048)
            except (BlockingIOError, ConnectionResetError):
                break
            if d[3] == WELCOME:
                self.id = HDR.unpack_from(d)[4]
            elif d[3] == COMMANDS:
                self.packets += 1
                self.sizes.append(len(d))
                version, page, pages, count = HEAD.unpack_from(d, HDR.size)
                at, lines = HDR.size + HEAD.size, []
                for _ in range(count):
                    lines.append(d[at + 1:at + 1 + d[at]].decode())
                    at += 1 + d[at]
                if at != len(d):
                    lines = ['bad']
                self.pages.setdefault((version, pages), {})[page] = lines
                self.last = (version, pages)
        if self.id:
            self.send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 0, 10, 5, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7))

    def lines(self):
        pages = self.pages.get(getattr(self, 'last', None), {})
        return [line for i in sorted(pages) for line in pages[i]] if pages and len(pages) == self.last[1] else []


def run(secs):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        for p in players:
            p.step()
        time.sleep(0.04)


def console(line, wait=1.5):
    with open(cmd + '.new', 'w', encoding='utf-8') as f:
        f.write(line + '\n')
    os.replace(cmd + '.new', cmd)
    run(wait)


players = []
os.makedirs(os.path.join(tmp, 'plugins', 'cmds', 'server'))
with open(os.path.join(tmp, 'plugins', 'cmds', 'plugin.toml'), 'w') as f:
    f.write('id = "cmds"\nname = "Command test"\nversion = "1"\napi = 1\n')
with open(os.path.join(tmp, 'plugins', 'cmds', 'server', 'init.luau'), 'w', encoding='utf-8') as f:
    f.write(PLUGIN)
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--auth', 'optional', '--public-map', 'off',
                            '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', cmd], stdout=out, stderr=subprocess.STDOUT)
try:
    time.sleep(0.7)
    ann = Player('ann')
    run(2.5)
    got = ann.lines()
    check('msg <player> <text>\tA private message' in got and 'group leave\tLeave your group' in got, 'the built-in commands', got)
    check(not any(line.startswith(('zone', 'reports', '<zone>')) for line in got), 'not the ones their role may not use', got)
    check('roll [how many sides]\troll a die' in got and 'cam <on|off> <player>' in got and 'plain' in got, "a plugin's, with what they take", got)
    check('odd\t<never closed' in got, 'a bracket that never closes is just text', got)
    check([line for line in got if line.startswith('list')] == ['list\tmy own list'], "a plugin's command instead of ours with the same name", got)
    check([len(line.encode()) for line in got if line.startswith('long')] == [205], 'a long text is cut to 200 bytes, between two letters')
    check(ann.packets == 2 * ann.last[1], 'sent twice', ann.packets)
    run(3)
    check(ann.packets == 2 * ann.last[1], 'then quiet', ann.packets)

    console('role allow member server.zones')
    got = ann.lines()
    check('zone add <name> <radius>\tA circle where you are, in metres' in got and not any(line.startswith('<zone>') for line in got), 'a new permission shows up by itself', got)
    check(not any(line.startswith('reports') for line in got), 'only that one')
    console('zone add depot 100 5000 0')
    check('<zone>\tdepot' in ann.lines(), 'zone names', ann.lines()[-1:])
    with open(os.path.join(tmp, '_zones.txt'), 'w') as f:
        f.writelines(f'a_zone_with_a_name_{i:03d} {i * 500} 0 100\n' for i in range(120))
    run(7)
    got = ann.lines()
    names = [name for line in got if line.startswith('<zone>') for name in line.split('\t')[1:]]
    check(len(names) == 60 and len(set(names)) == 60 and ann.last[1] > 1, 'many zones: 60 names, in more pages', (len(names), ann.last))
    check(max(ann.sizes) <= 1180, 'no packet is too big', max(ann.sizes))
    bo = Player('bo')
    run(2.5)
    check(bo.lines() == got, 'someone who joins later gets the same')
    console('role disallow member server.zones')
    check(ann.lines() and not any(line.startswith(('zone', '<zone>')) for line in ann.lines()), 'and it goes away again', ann.lines())
    console('plugin unload cmds')
    check('list\tWho is online' in ann.lines() and not any(line.startswith('roll') for line in ann.lines()), 'so do those of a plugin', ann.lines())
finally:
    srv.kill()
    srv.wait()
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failures')
sys.exit(1 if fails else 0)
