#!/usr/bin/env python3
"""Offline test of the server tick (10 Hz, `onTick`). Stdlib only. Starts its own server with nobody on it and a plugin
that counts ticks, then again with packets coming in the whole time (about 13 s).

  python -I tools/tick_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43137
TICKS = 50
tmp = tempfile.mkdtemp(prefix='ot_tick_')
plugin = os.path.join(tmp, 'plugins', 'ticks')
os.makedirs(os.path.join(plugin, 'server'))
with open(os.path.join(plugin, 'plugin.toml'), 'w') as f:
    f.write('id = "ticks"\nname = "Tick test"\nversion = "1"\napi = 1\n')
with open(os.path.join(plugin, 'server', 'main.luau'), 'w') as f:
    f.write('''local ot = require("@opentruck")
local n, sum, longest = 0, 0, 0
ot.onTick(function(dt)
    n += 1
    if n <= 5 then return end
    sum += dt
    longest = math.max(longest, dt)
    if n == 5 + %d then ot.log(string.format("ticks avg %%.4f longest %%.4f", sum / %d, longest)) end
end)
''' % (TICKS, TICKS))
fails = 0


def run(busy):
    global fails
    log = os.path.join(tmp, f'{busy}.log')
    with open(log, 'w') as out:
        srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                                '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    found, end = None, time.monotonic() + 14
    try:
        while not found and time.monotonic() < end:
            if busy:
                s.sendto(b'x' * 20, ('127.0.0.1', PORT))
            time.sleep(0.007 if busy else 0.1)
            with open(log, encoding='utf-8', errors='replace') as f:
                found = re.search(r'ticks avg ([\d.]+) longest ([\d.]+)', f.read())
    finally:
        srv.kill()
        srv.wait()
        s.close()
    what = 'busy' if busy else 'quiet'
    avg, longest = (float(x) for x in found.groups()) if found else (9, 9)
    ok = 0.098 <= avg <= 0.103
    print('PASS' if ok else 'FAIL', f'{what} server: {TICKS} ticks, {avg * 1000:.1f} ms apart, longest {longest * 1000:.0f} ms', flush=True)
    fails += not ok


run(False)
run(True)
shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
