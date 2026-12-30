#!/usr/bin/env python3
"""Offline test of p.truck, p.truckName, p.trailer and p.cargo, and the same on the admin page (src/vehicle_info.cpp). Stdlib
only, starts its own server (about 25 s).

  python tools/truck_test.py [path to opentruck_server.exe]
"""
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.request
import zlib

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT, HTTP = 43174, 43175
JOIN, WELCOME, KEEPALIVE, STATE, ACCESSORIES, CHAT_SEND = 1, 2, 5, 0x10, 0x11, 0x60
HDR, STATE_B = struct.Struct('<HBBIHH'), struct.Struct('<IB3d4f3f3fI')
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_truck_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'truck'), os.path.join(tmp, 'plugins', 'truck'))
log = os.path.join(tmp, 'server.log')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', f'127.0.0.1:{HTTP}', '--admin-token', 'test', '--auth', 'optional',
                            '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp, '--cmd', os.path.join(tmp, 'cmd.txt')],
                           stdout=out, stderr=subprocess.STDOUT)
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.settimeout(0.02)
me = seq = chats = 0


def send(typ, body=b''):
    global seq
    seq += 1
    sock.sendto(HDR.pack(0x544F, 1, typ, seq, me, 0) + body, ('127.0.0.1', PORT))


def parts(kind, *lists):
    """One set, every list its own packet."""
    whole = zlib.crc32(repr((kind, lists)).encode())
    for i, entries in enumerate(lists):
        send(ACCESSORIES, struct.pack('<IBBBB', whole, kind, i, len(lists), len(entries)) +
             b''.join(bytes([len(e)]) + e.encode() for e in entries))


def state(trailer):
    pose = struct.pack('<3d4f', 990, 5, -20, 1, 0, 0, 0) if trailer else b''
    send(STATE, STATE_B.pack(int(time.monotonic() * 1000) & 0xffffffff, 2 if trailer else 0, 1000, 5, -20, 1, 0, 0, 0, 0, 0, 0, 0, 0, 600, 7) + pose)


def seen():
    """(truck, truckName, trailer, cargo) as the plugin sees them."""
    global chats
    chats += 1
    line = b'/truck %d' % chats  # the chat drops the same line within 3 s
    send(KEEPALIVE)
    send(CHAT_SEND, struct.pack('<IB', chats, len(line)) + line)
    end = time.monotonic() + 3
    while time.monotonic() < end:
        with open(log, encoding='utf-8', errors='replace') as f:
            lines = re.findall(r'SEEN \[(.*?)\] \[(.*?)\] \[(.*?)\] \[(.*?)\]', f.read())
        if len(lines) >= chats:
            time.sleep(1.5)  # and more than one line per 1.5 s
            return lines[chats - 1]
        time.sleep(0.02)
    return None


def page():
    ask = urllib.request.Request(f'http://127.0.0.1:{HTTP}/api/players', headers={'Authorization': 'Bearer test'})
    p = json.load(urllib.request.urlopen(ask, timeout=3))[0]
    return p['truck'], p['truck_name'], p['trailer_type'], p['cargo']


def is_now(want, what):
    got = seen()
    check(got == want and page() == want, f'{what}: {want}' + ('' if got == want else f' (plugin {got}, page {page()})'))


T, O, J = '/def/vehicle/truck/', '/def/vehicle/trailer_owned/', '/def/vehicle/trailer/'
LOAD = '/def/vehicle/cargo/apples/a.sii;k=cargo.apples;s=2a6b;m=7,2,2'
try:
    time.sleep(0.7)
    send(JOIN, struct.pack('<IHB', 77, 1, 3) + b'Ann')
    end = time.monotonic() + 4
    while not me and time.monotonic() < end:
        try:
            d = sock.recv(2048)
        except (socket.timeout, ConnectionResetError):
            continue
        if d[3] == WELCOME:
            me = HDR.unpack_from(d)[4]
    check(me, 'joined')
    state(False)
    is_now(('', '', '', ''), 'nothing sent yet')
    parts(0, [T + 'peterbilt.389/data.sii', T + 'peterbilt.389/cabin/a.sii'])
    is_now(('peterbilt.389', 'Peterbilt 389', '', ''), 'a truck')
    parts(0, [T + 'scania.s_2016/cabin/a.sii'], [T + 'volvo.vnl2018/data.sii', T + 'mack.anthem/badge/a.sii'])
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', '', ''), "another truck's parts on it, in two packets")
    parts(1, [O + 'scs.box/data.sii', O + 'scs.box/body/dry.sii', LOAD])
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', '', ''), 'a trailer that is not coupled')
    state(True)
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', 'box', 'apples'), 'coupled, their own with cargo')
    parts(1, [J + 'scs_flatbed/single.sii'])
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', 'flatbed', ''), 'a job trailer without cargo')
    send(ACCESSORIES, struct.pack('<IBBBB', 5, 1, 0, 2, 1) + bytes([len(O) + 16]) + (O + 'scs.log/data.sii').encode())
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', 'flatbed', ''), 'half of a new set changes nothing')
    state(False)
    is_now(('volvo.vnl2018', 'Volvo VNL 2018', '', ''), 'uncoupled')
    for model, name in (('intnational.lonestar', 'International LoneStar'), ('westernstar.5700xe', 'Western Star 5700XE'), ('kenworth.t680_2022', 'Kenworth T680 2022'),
                        ('freightliner.cascadia2019', 'Freightliner Cascadia 2019'), ('volvo.fh16_2012', 'Volvo FH16 2012'), ('man.tgx_euro6', 'MAN TGX Euro 6')):
        parts(0, [T + model + '/data.sii'])
        is_now((model, name, '', ''), 'name')
finally:
    srv.kill()
    srv.wait()
    if fails:
        print(open(log, encoding='utf-8', errors='replace').read())
    shutil.rmtree(tmp, ignore_errors=True)
print(f'RESULT {"PASS" if not fails else "FAIL"}: {fails} failures')
sys.exit(1 if fails else 0)
