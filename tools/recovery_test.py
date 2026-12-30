#!/usr/bin/env python3
"""Recovery keys against a real server (shared/PROTOCOL.md "Recovery key"): getting an account back, and what a thief could try.
Stdlib only, starts its own servers on 43140..43144 (about 20 s).

  python tools/recovery_test.py [server exe [test_move ...]]

Prints PASS/FAIL per check; exit code = failures.
"""
import os
import shutil
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from otkey import Key  # noqa: E402
from otsecure import Recovery  # noqa: E402
from secure_test import OldPlayer, Player, Server, check, fails, started, PLAYER_REMOVE  # noqa: E402

RECOVERY_SET, RECOVERY_STATE = 0x47, 0x48
OK, OTHER, MOVED, HOST, TIME = 1, 2, 3, 4, 5
NOW = int(time.time())


def say(player, body, wait=1.0):
    """Sends a RECOVERY_SET, gives the state that comes back (None = no answer)."""
    time.sleep(0.55)  # the server answers twice a second
    before = len(player.got)
    player.send(RECOVERY_SET, body)
    player.pump(wait, RECOVERY_STATE)
    return next((b[0] for t, _, b in player.got[before:] if t == RECOVERY_STATE), None)


def joined(port, name, key, recovery=None, made=NOW):
    p = Player(port, name, key)
    p.ok = p.join()
    p.state = say(p, recovery.vouch(key, made)) if recovery and p.ok else None
    return p


def text(srv, name):
    try:
        with open(os.path.join(srv.folder, name)) as f:
            return f.read()
    except OSError:
        return ''


def test_move():
    """The normal way: a stolen key, and the owner takes the account back."""
    srv = Server(43140, '--max-per-ip', '0', '--recovery-wait', '0')
    first, second, third, paper = Key(), Key(), Key(), Recovery()
    a = joined(43140, 'anna', first, paper)
    check(a.state == OK and say(a, paper.vouch(first, NOW)) == OK, 'move: the first recovery key is taken, again is fine')
    srv.cmd('role define owner #ff0000')
    srv.cmd('role set %s owner' % first.id)
    srv.cmd('money add %s 500' % first.id)
    b = joined(43140, 'anna', second, paper, NOW + 1)
    a.pump(0.3)
    check(b.state == MOVED, 'move: a new key with the same recovery key gets the account')
    check(a.has(PLAYER_REMOVE, a.id), 'move: whoever plays with the old key is out')
    b2 = joined(43140, 'anna', second, paper, NOW + 1)
    check(b2.ok and b2.state == OK, 'move: the new key joins again at once')
    check(('key %s (now %s), role owner' % (first.id, second.id)) in srv.text(), 'move: it has the role')
    srv.cmd('money add %d 1' % b2.id)
    check('501' in srv.text(), 'move: and the money')
    thief = Player(43140, 'thief', first)
    check(not thief.join() and thief.refusal()[0] == 5 and b'recovery' in thief.refusal(), 'move: the old key stays out')
    check(not OldPlayer(43140, 'thief', first).join(), 'move: also with the old login')
    srv.stop()
    srv = Server(43140, '--max-per-ip', '0', '--recovery-wait', '0', folder=srv.folder)
    check(not Player(43140, 'thief', first).join(), 'move: also after a restart')
    c = joined(43140, 'anna', third, paper, NOW + 2)
    check(c.state == MOVED and joined(43140, 'anna', third).ok and not Player(43140, 'x', second).join(), 'move: it works a second time')
    srv.cmd('role set %s owner' % third.id)
    srv.cmd('ban key %s perm bye' % first.id)
    d = Player(43140, 'anna', third)
    check(not d.join() and d.refusal()[0] == 4, 'move: a ban of the account counts for the new key')


def test_thief():
    """Somebody has the player key, but not the code."""
    srv = Server(43141, '--max-per-ip', '0', '--recovery-wait', '0')
    owner, mine, paper, his = Key(), Key(), Recovery(), Recovery()
    check(joined(43141, 'olga', owner, paper).state == OK, 'thief: the owner was here first')
    t = joined(43141, 'thief', owner)
    check(say(t, his.vouch(owner, NOW + 5)) == OTHER, "thief: the player key alone can't change the recovery key")
    m = joined(43141, 'thief', mine)
    check(say(m, his.vouch(mine, NOW + 5)) == OK, 'thief: and his own recovery key only gets his own account')
    check(say(m, paper.vouch(owner, NOW + 5), 0.6) is None, "thief: a statement for another player key isn't his")
    bad = bytearray(paper.vouch(mine, NOW + 5))
    for at in (0, 33, 60, 103):
        bad[at] ^= 1
        check(say(m, bytes(bad), 0.4) is None, 'thief: a changed statement counts for nothing (byte %d)' % at)
        bad[at] ^= 1
    check(say(m, paper.vouch(mine, NOW)[:103], 0.4) is None, 'thief: half of one neither')
    check(say(m, paper.vouch(mine, NOW + 5) + b'more') == MOVED, 'thief: (that one was right, with bytes a newer client adds)')
    # `owner` is the stolen key now: its old statement is real and could be from the owner's PC
    check(not Player(43141, 'thief', owner).join(), "thief: the replaced key can't use its old statement")
    fresh = Key()
    check(joined(43141, 'late', fresh, paper, NOW + 5).state == TIME, 'thief: an older or equal statement changes nothing')
    check(joined(43141, 'late', fresh, paper, NOW + 200000).state == TIME, 'thief: one from the future neither')
    old = OldPlayer(43141, 'old', Key())
    old.join()
    old.send(RECOVERY_SET, paper.vouch(old.key, NOW + 9))
    old.pump(0.5)
    check(not old.has(RECOVERY_STATE), "thief: it doesn't work with the old login")


def test_young():
    """A recovery key that is new here may be a thief's: the host decides."""
    srv = Server(43142, '--max-per-ip', '0')
    owner, new, paper, his = Key(), Key(), Recovery(), Recovery()
    check(joined(43142, 'olga', owner, his).state == OK, 'young: the thief sends his first')
    check(joined(43142, 'thief', Key(), his, NOW + 1).state == HOST, "young: but it doesn't get him the account yet")
    check(joined(43142, 'olga', owner, paper).state == OTHER and 'two recovery keys' in srv.text(), 'young: the owner comes with another one, the host hears about it')
    lines = text(srv, '_recovery.txt').splitlines()
    srv.stop()
    aged = [line.replace(line.split()[4], str(NOW - 20 * 86400)) if line.startswith('account ' + owner.id) else line for line in lines]
    srv = Server(43142, '--max-per-ip', '0', folder=srv.folder, files={'_recovery.txt': '\n'.join(aged) + '\n'})
    check(joined(43142, 'thief', Key(), his, NOW + 2).state == HOST, 'young: so it never works by itself, also not weeks later')
    p = joined(43142, 'olga', new)
    srv.cmd('recovery move %s %s' % (owner.id, new.id))
    p = joined(43142, 'olga', new, paper, NOW + 3)
    check(p.state == OK and ('key %s (now %s)' % (owner.id, new.id)) in srv.text(), 'young: the host gives it to the right one')
    check(not Player(43142, 'thief', owner).join(), 'young: and the stolen key is out')
    check(joined(43142, 'thief', Key(), his, NOW + 4).state == OK, "young: his recovery key is worth nothing now")
    kim, kims = Key(), Recovery()
    check(joined(43142, 'kim', kim, kims).state == OK, 'young: somebody else')
    srv.stop()
    aged = [' '.join(w if i != 4 else str(NOW - 20 * 86400) for i, w in enumerate(line.split())) if line.startswith('account ' + kim.id) else line
            for line in text(srv, '_recovery.txt').splitlines()]
    srv = Server(43142, '--max-per-ip', '0', folder=srv.folder, files={'_recovery.txt': '\n'.join(aged) + '\n'})
    check(joined(43142, 'kim', kim, his, NOW + 5).state in (OTHER, HOST), 'young: after the 14 days a thief')
    check(joined(43142, 'kim', Key(), kims, NOW + 6).state == MOVED, "young: can't get in the way of the owner anymore")


def test_file():
    """A damaged file must not let a replaced key back in."""
    gone = Key()
    srv = Server(43143, files={'_recovery.txt': 'gone %s\naccount nonsense\n' % gone.id})
    time.sleep(0.5)
    check(srv.p.poll() is not None and 'line 2 is damaged' in srv.text(), 'file: a damaged one stops the server and says where')
    srv = Server(43143, folder=srv.folder, files={'_recovery.txt': 'gone %s\n' % gone.id})
    check(not Player(43143, 'x', gone).join() and Player(43143, 'y').join(), 'file: fixed, it works')
    for line in ('recovery', 'recovery show ' + gone.id, 'recovery move', 'recovery move x y', 'recovery reset ' + gone.id, 'recovery show zz'):
        srv.cmd(line)
    check(srv.p.poll() is None and 'was replaced' in srv.text() and 'usage: recovery' in srv.text(), 'file: the commands say what is wrong')


def main():
    tests = [f for name, f in sorted(globals().items()) if name.startswith('test_') and (len(sys.argv) < 3 or name in sys.argv[2:])]
    threads = [threading.Thread(target=run, args=(t,)) for t in tests]
    try:
        [t.start() for t in threads]
        [t.join() for t in threads]
    finally:
        for srv in started:
            srv.stop()
        for folder in {srv.folder for srv in started}:
            shutil.rmtree(folder, ignore_errors=True)
    print(len(fails), 'failed')
    sys.exit(len(fails))


def run(test):
    try:
        test()
    except Exception as e:  # a test that dies is a failed one
        check(False, '%s: %r' % (test.__name__, e))


if __name__ == '__main__':
    main()
