"""Join a server like a player, read its client plugin manifest and download every bundle (docs/18 "Client plugins").

Checks what the game client does: the manifest parses, each bundle arrives through PLUGIN_GET / PLUGIN_CHUNK (with the
same 16-chunk windows and resends), its sha256 matches, and it unpacks. Optionally writes the files out.

    python tools/plugin_fetch.py [--host 127.0.0.1] [--port 42870] [--out DIR] [--drop 0.3]

--drop throws away that share of the chunks, to exercise the resends.
"""
import argparse
import hashlib
import os
import random
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fake_client import HDR, JOIN, JOIN_B, KEEPALIVE, LEAVE, MAGIC, VERSION, WELCOME  # noqa: E402

PLUGIN_MANIFEST, PLUGIN_GET, PLUGIN_CHUNK = 0x80, 0x81, 0x82
MANIFEST_H = struct.Struct('<IB')        # 5
ENTRY = struct.Struct('<32sIHBBB')       # 41, then id, name, version
GET = struct.Struct('<32sIB')            # 37
CHUNK_H = struct.Struct('<32sIIH')       # 42, then data
CHUNK, WINDOW = 1024, 16
PERMS = ['ui', 'nametags', 'telemetry', 'world', 'input', 'net', 'storage']


def parse_manifest(body):
    serial, count = MANIFEST_H.unpack_from(body)
    at, out = MANIFEST_H.size, []
    for _ in range(count):
        sha, size, perms, id_len, name_len, ver_len = ENTRY.unpack_from(body, at)
        at += ENTRY.size
        pid = body[at:at + id_len].decode()
        at += id_len
        name = body[at:at + name_len].decode()
        at += name_len
        ver = body[at:at + ver_len].decode()
        at += ver_len
        out.append({'sha': sha, 'size': size, 'perms': [p for i, p in enumerate(PERMS) if perms >> i & 1], 'id': pid,
                    'name': name, 'version': ver})
    return serial, out


def unpack_bundle(data):
    assert data[:4] == b'OTPB' and data[4] == 1, 'bad bundle header'
    (count,) = struct.unpack_from('<H', data, 5)
    at, files = 7, {}
    for _ in range(count):
        (plen,) = struct.unpack_from('<H', data, at)
        path = data[at + 2:at + 2 + plen].decode()
        (size,) = struct.unpack_from('<I', data, at + 2 + plen)
        at += 6 + plen
        files[path] = data[at:at + size]
        at += size
    assert at == len(data), 'trailing bytes in bundle'
    return files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--host', default='127.0.0.1')
    ap.add_argument('--port', type=int, default=42870)
    ap.add_argument('--name', default='plugin_fetch')
    ap.add_argument('--out', help='write each bundle\'s files under OUT/<id>/')
    ap.add_argument('--drop', type=float, default=0.0, help='share of chunks to ignore (resend test)')
    ap.add_argument('--timeout', type=float, default=15.0)
    a = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.05)
    addr, seq, my_id, nonce = (a.host, a.port), [0], [0], random.getrandbits(32)

    def send(typ, body=b''):
        seq[0] += 1
        sock.sendto(HDR.pack(MAGIC, VERSION, typ, seq[0], my_id[0], 0) + body, addr)

    name = a.name.encode()
    send(JOIN, JOIN_B.pack(nonce, VERSION, len(name)) + name)
    manifest, downloads, done = None, {}, {}
    gets = dropped = 0
    t_end, next_keep = time.monotonic() + a.timeout, 0.0
    while time.monotonic() < t_end:
        now = time.monotonic()
        if my_id[0] and now >= next_keep:
            send(KEEPALIVE)
            next_keep = now + 1
        for d in downloads.values():  # same windows and resend timing as session.cpp
            missing = [i for i, have in enumerate(d['have']) if not have]
            if missing and now >= d['next']:
                lo = missing[0]
                n = min(WINDOW, len(d['have']) - lo)
                send(PLUGIN_GET, GET.pack(d['e']['sha'], lo * CHUNK, n))
                d['window'], d['next'] = (lo, lo + n), now + 0.5
                gets += 1
                break
        if manifest is not None and len(done) == len(manifest):
            break
        try:
            pkt, _ = sock.recvfrom(2048)
        except socket.timeout:
            continue
        magic, ver, typ, _, player, _ = HDR.unpack_from(pkt)
        body = pkt[HDR.size:]
        if typ == WELCOME and not my_id[0]:
            my_id[0] = player
            print(f'joined as {player}')
        elif typ == PLUGIN_MANIFEST and manifest is None:
            serial, manifest = parse_manifest(body)
            print(f'manifest serial {serial}: {len(manifest)} plugin(s)')
            for e in manifest:
                print(f"  {e['id']} {e['version']} '{e['name']}' {e['size']} B sha256 {e['sha'].hex()[:16]}... {e['perms']}")
                chunks = (e['size'] + CHUNK - 1) // CHUNK
                downloads[e['sha']] = {'e': e, 'data': bytearray(e['size']), 'have': [False] * chunks, 'next': 0.0,
                                       'window': (0, 0)}
        elif typ == PLUGIN_CHUNK:
            sha, offset, total, length = CHUNK_H.unpack_from(body)
            d = downloads.get(sha)
            if not d or sha in done:
                continue
            if a.drop and random.random() < a.drop:
                dropped += 1
                continue
            idx = offset // CHUNK
            d['data'][offset:offset + length] = body[CHUNK_H.size:CHUNK_H.size + length]
            d['have'][idx] = True
            lo, hi = d['window']
            if all(d['have'][lo:hi]):
                d['next'] = 0.0
            if all(d['have']):
                data = bytes(d['data'])
                ok = hashlib.sha256(data).digest() == sha
                files = unpack_bundle(data)
                print(f"  got {d['e']['id']}: sha256 {'OK' if ok else 'MISMATCH'}, files {sorted(files)}")
                done[sha] = ok
                if a.out and ok:
                    for path, content in files.items():
                        dest = os.path.join(a.out, d['e']['id'], *path.split('/'))
                        os.makedirs(os.path.dirname(dest), exist_ok=True)
                        with open(dest, 'wb') as f:
                            f.write(content)
                del downloads[sha]
    send(LEAVE)
    if manifest is None:
        print('no PLUGIN_MANIFEST (server without client plugins, or not joined)')
        return 1
    print(f'{len(done)}/{len(manifest)} bundles, {gets} GETs, {dropped} chunks dropped on purpose')
    return 0 if len(done) == len(manifest) and all(done.values()) else 1


if __name__ == '__main__':
    sys.exit(main())
