#!/usr/bin/env python3
"""Offline test of INFO, what the server list shows (docs/04 "Server list"). Stdlib only. Starts its own servers on 43143.. (about 5 s).

  python -I tools/info_test.py [server exe]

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
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
HDR = struct.Struct('<HBBIHH')
INFO_REQ, INFO = 8, 9
PASSWORD, ALLOWLIST, TRAFFIC, PLUGINS = 1, 2, 4, 8
fails, servers = 0, []
tmp = tempfile.mkdtemp(prefix='ot_info_')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def start(port, *args, plugins='off'):
    folder = os.path.join(tmp, str(port))
    os.makedirs(folder)
    out = open(os.path.join(folder, 'log'), 'w')
    servers.append(subprocess.Popen([EXE, '--config', 'off', '--port', str(port), '--http', 'off', '--plugins', plugins, '--layouts', folder,
                                     '--cmd', os.path.join(folder, 'cmd.txt'), *args], stdout=out, stderr=out))


def ask(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(2)
    s.sendto(HDR.pack(0x544F, 1, INFO_REQ, 0, 0, 0) + struct.pack('<I', 0x1234), ('127.0.0.1', port))
    d = s.recv(2048)
    token, proto, players, most, name_len = struct.unpack_from('<IHBBB', d, HDR.size)
    at = HDR.size + 9
    game, flags, mode, desc_len = d[at + name_len:at + name_len + 4]
    end = at + name_len + 4 + desc_len
    text, more = d[at + name_len + 4:end], d[end:]
    return {'ok': HDR.unpack_from(d)[2] == INFO and token == 0x1234 and proto == 1 and len(text) == desc_len and len(more) == 4, 'name': d[at:at + name_len].decode(),
            'max': most, 'game': game, 'flags': flags, 'mode': mode, 'text': text.decode(), 'size': len(d)}


plugin = os.path.join(tmp, 'plugins', 'c')
os.makedirs(os.path.join(plugin, 'client'))
with open(os.path.join(plugin, 'plugin.toml'), 'w') as f:
    f.write('id = "c"\nversion = "1"\napi = 1\n')
with open(os.path.join(plugin, 'client', 'main.luau'), 'w') as f:
    f.write('return nil\n')
start(43143)
start(43144, '--name', 'Night haul', '--description', 'Convoys every evening at 20:00', '--mode', 'convoy', '--traffic', 'shared', '--password', 'x', '--allowlist', 'on',
      '--max', '16', plugins=os.path.join(tmp, 'plugins'))
start(43145, '--name', 'n' * 90, '--description', 'd' * 120, '--traffic', 'auto', '--game', 'ets2', '--mode', 'roleplay')
start(43146, '--description', 'caf\u00e9', '--traffic', 'local')
try:
    for args, want in ((['--description', 'd' * 121], 'bad --description'), (['--description', 'two\nlines'], 'bad --description'), (['--mode', 'fun'], 'bad --mode')):
        got = subprocess.run([EXE, '--config', 'off', '--port', '43147', *args], capture_output=True, text=True, timeout=5)
        check(got.returncode == 2 and want in got.stdout, f'refused: {got.stdout.strip()}')
    time.sleep(0.8)
    a, b, c, d = (ask(port) for port in (43143, 43144, 43145, 43146))
    check(a['ok'] and a['flags'] == 0 and a['mode'] == 0 and a['text'] == '', f'a plain server has no tags: {a}')
    check(b['ok'] and b['name'] == 'Night haul' and b['max'] == 16 and b['text'] == 'Convoys every evening at 20:00', 'name and description')
    check(b['mode'] == 2 and b['flags'] == PASSWORD | ALLOWLIST | TRAFFIC | PLUGINS, 'mode, password, allowlist, traffic and plugins')
    check(c['ok'] and len(c['name']) == 64 and len(c['text']) == 120 and c['game'] == 1 and c['mode'] == 4 and c['flags'] == TRAFFIC, 'the longest ones, on ETS2, with traffic auto')
    check(c['size'] < 512, f"it fits in what older clients read ({c['size']} bytes)")
    check(d['ok'] and d['text'] == 'caf\u00e9' and d['flags'] == TRAFFIC, 'other letters arrive as they were typed')
finally:
    for s in servers:
        s.kill()
        s.wait()
if fails:
    print('logs:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
