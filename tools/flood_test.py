#!/usr/bin/env python3
"""Packets in somebody else's name, against a real server: a flood of JOINs must not keep players out, and the server must not send
much to an address that only got named. Stdlib only, starts its own servers on 43150..43153 (about 15 s).

  python tools/flood_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import random
import shutil
import socket
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from secure_test import HDR, OldPlayer, Player, Server, check, fails, started  # noqa: E402

JOIN, INFO_REQ, INFO = 1, 8, 9


def join_packet(name=b'flood'):
    return HDR.pack(0x544F, 1, JOIN, 1, 0, 0) + struct.pack('<IHB', random.getrandbits(32), 1, len(name)) + name + b'\0'


def test_waiting():
    srv = Server(43150, '--max-per-ip', '2')
    stop, sent, s = threading.Event(), [0], []

    def flood():
        # many senders, 127.x.y.z stands for faked addresses
        for n in range(700):
            one = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            one.bind(('127.9.%d.%d' % (n // 200, n % 200 + 1), 0))
            s.append(one)
        while not stop.is_set():
            for one in s:
                one.sendto(join_packet(), ('127.0.0.1', 43150))
                sent[0] += 1
                if sent[0] % 5 == 0:
                    time.sleep(0.005)
    t = threading.Thread(target=flood)
    t.start()
    time.sleep(2.5)
    old, new = OldPlayer(43150, 'olga', Key()), Player(43150, 'anna')
    check(old.join(3) or old.join(3), 'waiting: a player with the old login gets in during a flood')
    check(new.join(), 'waiting: and one with the new login')
    stop.set()
    t.join()
    check(sent[0] > 1000 and srv.p.poll() is None, 'waiting: (%d JOINs)' % sent[0])
    # the same, all in the name of one address
    for _ in range(30):
        s[0].sendto(join_packet(), ('127.0.0.1', 43150))
    for n in range(12):
        one = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        one.bind(('127.7.7.7', 0))
        one.sendto(join_packet(), ('127.0.0.1', 43150))
        s.append(one)
    late = Player(43150, 'late', ip='127.7.7.7')
    check(late.join(), "waiting: JOINs in the name of an address don't use up its places")
    two, three = Player(43150, 'two', ip='127.7.7.7'), Player(43150, 'three', ip='127.7.7.7')
    check(two.join() and not three.join(), 'waiting: --max-per-ip still counts who is really in')


def test_reflect():
    Server(43151, '--max-per-ip', '0')
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('127.6.6.6', 0))
    s.settimeout(0.1)
    s.sendto(join_packet(), ('127.0.0.1', 43151))
    sizes, end = [], time.monotonic() + 11
    while time.monotonic() < end:
        try:
            sizes.append(len(s.recv(2048)))
        except socket.timeout:
            pass
    check(2 <= len(sizes) <= 6 and sum(sizes) < 350, 'reflect: one JOIN gets %d packets, %d bytes' % (len(sizes), sum(sizes)))


def test_info():
    text = 'd' * 120
    Server(43152, '--description', text, '--name', 'n' * 64)

    def ask(s, size, count):
        got = []
        for i in range(count):
            s.sendto(HDR.pack(0x544F, 1, INFO_REQ, 0, 0, 0) + struct.pack('<I', i) + bytes(size - 4), ('127.0.0.1', 43152))
            try:
                got.append(s.recv(2048))
            except socket.timeout:
                break
        return got
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(('127.5.5.5', 0))
    s.settimeout(0.5)
    short = ask(s, 4, 20)
    check(len(short) == 20 and all(b[3] == INFO and b[12 + 9:].startswith(b'n' * 64) for b in short), 'info: short requests all get an answer')
    check([text.encode() in b for b in short] == [True] * 10 + [False] * 10, 'info: the first ten with the description')
    check(all(b[-5] == 0 and len(b) == 12 + 9 + 64 + 8 for b in short[10:]), 'info: the others say it has none')
    t = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    t.bind(('127.5.5.6', 0))
    t.settimeout(0.5)
    check(struct.unpack('<I', short[0][-4:])[0] == 1, 'info: says it has the secure login')
    long = ask(t, 240, 20)
    check(len(long) == 20 and all(text.encode() in b and len(b) <= 252 for b in long), 'info: a filled up one always gets everything, never more than it sent')


def test_empty():
    Server(43153)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    anna = Player(43153, 'anna')
    check(anna.join(), 'empty: a player is in')
    for _ in range(3):
        s.sendto(b'', ('127.0.0.1', 43153))
    check(anna.alive() and Player(43153, 'bert').join(), 'empty: packets with nothing in them stop nobody')


def main():
    tests = [test_waiting, test_reflect, test_info, test_empty]

    def run(test):
        try:
            test()
        except Exception as why:
            check(False, '%s stopped: %r' % (test.__name__, why))
    threads = [threading.Thread(target=run, args=(t,)) for t in tests]
    [t.start() for t in threads]
    [t.join() for t in threads]
    for srv in started:
        srv.stop()
        shutil.rmtree(srv.folder, ignore_errors=True)
    print('%d failed' % len(fails))
    sys.exit(len(fails))


if __name__ == '__main__':
    main()
