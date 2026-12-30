#!/usr/bin/env python3
"""--staff-devices (src/devices.cpp, shared/PROTOCOL.md "Device key"): a role only counts on a PC the host allowed. Stdlib only, starts
its own servers on 43164..43166 (about 20 s).

  python tools/device_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from otsecure import h  # noqa: E402
from secure_test import OldPlayer, Player, Server, WELCOME, check, fails, started  # noqa: E402

PLAYER_ROLE, DEVICE, DEVICE_STATE = 0x42, 0x49, 0x4A
NO_ROLE, OK, WAITING = 1, 2, 3


def device_key(pc, player):
    return Key(h(b'opentruck-device-key-v1\0' + player.login.found_key, 32, pc))


def proof(pc, player, both=None):
    key = device_key(pc, player)
    return key.public + key.sign(b'opentruck-device-v1\0' + (both or player.login.both))


def say(player, body, wait=1.0):
    time.sleep(0.55)  # the server answers twice a second
    before = len(player.got)
    player.send(DEVICE, body)
    player.pump(wait, DEVICE_STATE)
    return next((b[0] for t, _, b in player.got[before:] if t == DEVICE_STATE), None)


def role(player):
    """Our role as the server sent it last."""
    player.pump(0.4)
    roles = [b[9:].decode() for t, pid, b in player.got if t == PLAYER_ROLE and pid == player.id]
    return roles[-1] if roles else None


def joined(port, name, key):
    p = Player(port, name, key)
    p.ok = p.join()
    return p


def allow(srv, player, pc):
    srv.cmd('device allow %d %s' % (player.id, device_key(pc, player).public.hex()[:16]))


def test_on():
    srv = Server(43164, '--max-per-ip', '0', '--staff-devices', 'on')
    key, pc, stolen_pc = Key(), os.urandom(32), os.urandom(32)
    srv.cmd('role define owner #ff0000')
    srv.cmd('role set %s owner' % key.id)
    a, guest = joined(43164, 'anna', key), joined(43164, 'ben', Key())
    features = next(b for t, _, b in a.got if t == WELCOME)[5:9]
    check(features[0] & 8, 'on: WELCOME says so')
    check(role(a) == '', 'on: no role before the PC is known')
    check(say(a, proof(pc, a)) == WAITING and role(a) == '', 'on: a new PC waits for the host')
    check('device allow %d ' % a.id in srv.text(), 'on: the host reads what to type')
    check(say(guest, proof(os.urandom(32), guest)) == NO_ROLE, 'on: nobody asks for players without a role')
    srv.cmd('device allow %d 0123456789abcdef' % a.id)
    check(role(a) == '', 'on: allow with another device does nothing')
    allow(srv, a, pc)
    check(role(a) == 'owner' and a.got[-1] and any(t == DEVICE_STATE and b[0] == OK for t, _, b in a.got), 'on: allowed, the role counts and they hear it')

    thief = joined(43164, 'anna', key)
    check(thief.ok and role(thief) == '', "on: the same player key on another PC has no role")
    check(say(thief, proof(stolen_pc, thief)) == WAITING, 'on: and has to wait')
    check(say(thief, proof(pc, thief, a.login.both)) is None and role(thief) == '', "on: a message from the owner's login doesn't work in another one")
    bad = bytearray(proof(pc, thief))
    bad[40] ^= 1
    check(say(thief, bytes(bad)) is None and say(thief, proof(pc, thief)[:95]) is None and role(thief) == '', 'on: broken and short ones neither')
    # the same session goes on from another PC
    again = Player(43164, 'anna', key, nonce=thief.login.nonce)
    check(again.join() and role(again) == '', 'on: taking over a session starts without a role')
    check(say(again, proof(pc, again)) == OK and role(again) == 'owner', 'on: the allowed PC gets it right away')

    srv.stop()
    srv = Server(43164, '--max-per-ip', '0', '--staff-devices', 'on', folder=srv.folder)
    b = joined(43164, 'anna', key)
    check(say(b, proof(pc, b)) == OK and role(b) == 'owner', 'on: still allowed after a restart')
    srv.cmd('device forget %s' % key.id)
    check(role(b) == '' and [x[0] for t, _, x in b.got if t == DEVICE_STATE][-1] == WAITING, 'on: forget takes it away at once')


def test_old():
    srv = Server(43165, '--max-per-ip', '0', '--timeout', '60000', '--staff-devices', 'on')
    key = Key()
    srv.cmd('role define owner #ff0000')
    srv.cmd('role set %s owner' % key.id)
    old = OldPlayer(43165, 'olga', key)
    check(old.join() and old.id, 'old: a client from before gets in')
    old.pump(0.5)
    check(all(b[9:] == b'' for t, _, b in old.got if t == PLAYER_ROLE), 'old: but its role does not count')
    check('has a role but an old client' in srv.text() or old.pump(10) or 'has a role but an old client' in srv.text(), 'old: the host hears why')


def test_off():
    srv = Server(43166, '--max-per-ip', '0')
    key = Key()
    srv.cmd('role define owner #ff0000')
    srv.cmd('role set %s owner' % key.id)
    a = joined(43166, 'anna', key)
    features = next(b for t, _, b in a.got if t == WELCOME)[5:9]
    check(not features[0] & 8 and role(a) == 'owner', 'off: roles work as before')
    check(say(a, proof(os.urandom(32), a)) is None and role(a) == 'owner', 'off: a DEVICE changes nothing')


try:
    parts = [threading.Thread(target=f) for f in (test_on, test_old, test_off)]
    [t.start() for t in parts]
    [t.join() for t in parts]
finally:
    for s in started:
        s.stop()
        shutil.rmtree(s.folder, ignore_errors=True)
print('%d failed' % len(fails))
sys.exit(len(fails))
