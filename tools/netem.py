#!/usr/bin/env python3
"""UDP network impairment proxy for sync tests (docs/04 "Sync quality"). Stdlib only.

Sits between clients and an opentruck server and adds latency, jitter, loss, duplicates and reordering, per direction.
Every client address gets its own upstream socket, so the server sees one address per client as usual.

  python tools/netem.py --listen 127.0.0.1:42878 --server 127.0.0.1:42870 --delay 60 --jitter 25 --loss 2
  then point clients at 127.0.0.1:42878 (fake_client.py --port 42878, sync_test.exe 127.0.0.1 42878 ...)

--delay/--jitter are one-way milliseconds (jitter: uniform +-jitter, so packets reorder when jitter is large),
--loss/--dup are percentages. --spike <every_s>:<ms> adds a periodic latency spike (wifi hiccup / route change):
every `every_s` seconds, packets in the next 300 ms get <ms> extra delay.
"""
import argparse
import heapq
import random
import select
import socket
import time


def hostport(s):
    h, p = s.rsplit(':', 1)
    return h, int(p)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--listen', type=hostport, default=('127.0.0.1', 42878))
    ap.add_argument('--server', type=hostport, default=('127.0.0.1', 42870))
    ap.add_argument('--delay', type=float, default=50, help='one-way ms')
    ap.add_argument('--jitter', type=float, default=10, help='+- ms, uniform')
    ap.add_argument('--loss', type=float, default=0, help='percent, each direction')
    ap.add_argument('--dup', type=float, default=0, help='percent duplicated')
    ap.add_argument('--spike', default='', help='<every_s>:<ms>, e.g. 10:300')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--duration', type=float, default=0, help='seconds, 0 = until Ctrl+C')
    a = ap.parse_args()
    rnd = random.Random(a.seed)
    spike_every, spike_ms = (float(x) for x in a.spike.split(':')) if a.spike else (0, 0)

    front = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    front.bind(a.listen)
    front.setblocking(False)
    up = {}      # client addr -> upstream socket
    owner = {}   # upstream socket -> client addr
    queue = []   # (due, seq, sock, data, addr)
    seq = 0
    stats = {'in': 0, 'lost': 0, 'dup': 0}
    t0 = time.monotonic()

    def schedule(sock, data, addr):
        nonlocal seq
        stats['in'] += 1
        if rnd.random() * 100 < a.loss:
            stats['lost'] += 1
            return
        now = time.monotonic()
        extra = spike_ms if spike_every and (now - t0) % spike_every < 0.3 else 0
        copies = 2 if rnd.random() * 100 < a.dup else 1
        stats['dup'] += copies - 1
        for _ in range(copies):
            d = max(0.0, a.delay + rnd.uniform(-a.jitter, a.jitter) + extra) / 1000.0
            seq += 1
            heapq.heappush(queue, (now + d, seq, sock, data, addr))

    print(f'netem: {a.listen[0]}:{a.listen[1]} -> {a.server[0]}:{a.server[1]}, delay {a.delay} +-{a.jitter} ms, '
          f'loss {a.loss}%, dup {a.dup}%' + (f', spike {spike_ms} ms every {spike_every} s' if spike_every else ''), flush=True)
    next_stat = time.monotonic() + 10
    while not a.duration or time.monotonic() - t0 < a.duration:
        now = time.monotonic()
        timeout = 0.05 if not queue else max(0.0, min(0.05, queue[0][0] - now))
        r, _, _ = select.select([front] + list(owner), [], [], timeout)
        for s in r:
            while True:
                try:
                    data, addr = s.recvfrom(4096)
                except (BlockingIOError, ConnectionResetError):
                    break
                if s is front:  # client -> server
                    u = up.get(addr)
                    if u is None:
                        u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                        u.bind(('0.0.0.0', 0))
                        u.setblocking(False)
                        up[addr] = u
                        owner[u] = addr
                        print(f'netem: new client {addr[0]}:{addr[1]}', flush=True)
                    schedule(u, data, a.server)
                else:  # server -> client
                    schedule(front, data, owner[s])
        now = time.monotonic()
        while queue and queue[0][0] <= now:
            _, _, sock, data, addr = heapq.heappop(queue)
            try:
                sock.sendto(data, addr)
            except OSError:
                pass
        if now >= next_stat:
            next_stat = now + 10
            print(f'netem: {stats["in"]} packets, {stats["lost"]} lost, {stats["dup"]} duplicated, {len(up)} clients', flush=True)


if __name__ == '__main__':
    main()
