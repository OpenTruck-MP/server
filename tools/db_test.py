#!/usr/bin/env python3
"""Offline test of ot.db and `plugin export/import` (docs/18 "Storage"). Stdlib only. Starts its own server with
tools/plugin_tests/db as the only plugin and reads what that logs (about 10 s).

  python -I tools/db_test.py [server exe]

Prints PASS/FAIL per check; exit code = failures.
"""
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
EXE = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43131
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_db_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'db'), os.path.join(tmp, 'plugins', 'db'))
data = os.path.join(tmp, 'plugin_data')
db, file, before = (os.path.join(data, 'db' + x) for x in ('.sqlite', '.json', '.before_import.json'))
log = os.path.join(tmp, 'server.log')


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def wait(what, seconds=8):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if what() if callable(what) else what in text():
            return True
        time.sleep(0.1)
    return False


def cmd(line, answer):
    """Runs a console command, returns the log from there on once it has `answer` in it."""
    at = len(text())
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write(line + '\n')
    ok = wait(lambda: answer in text()[at:])
    check(ok, f'{line}: {answer}')
    return text()[at:]


def load(path):
    with open(path, encoding='utf-8') as f:
        return json.load(f)


def save(value):
    with open(file, 'w', encoding='utf-8') as f:
        f.write(value if isinstance(value, str) else json.dumps(value))


out = open(log, 'w')
srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                        '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out, cwd=tmp)
try:
    check(wait('[db] done'), 'the test plugin ran to the end')
    got = [x.split('[db] ', 1)[1].strip() for x in text().splitlines() if '[db] ' in x]
    for line in got:
        if line.startswith(('PASS', 'FAIL')):
            check(line.startswith('PASS'), line[5:])
    check(sum(x.startswith('error in timer') and 'cpu budget exceeded (50 ms)' in x for x in got) == 2, 'endless queries are stopped after 50 ms')
    check(not os.path.exists(os.path.join(tmp, 'stolen.sqlite')), 'no file outside its own')

    con = sqlite3.connect(db)
    key = '0123456789abcdef'
    odd = 'q"\\\n ü€🚚'
    con.executemany('INSERT INTO kv VALUES(?, ?, ?)', [(key, odd, json.dumps({'a': [1, 0.1, odd]})), (key, 'bad', '{broken')])
    con.commit()
    con.close()
    cmd('plugin export db', 'exported')
    first = load(file)
    check(first['plugin'] == {'starts': 1, 'before': 1, 'inside': 2, 'waiting': 1, 'waiting2': 1}, 'the file has the plugin values')
    check(first['players'] == {key: {odd: {'a': [1, 0.1, odd]}}}, "and the players', without the broken one")
    check("left out 'bad'" in text(), 'which the log tells')

    for bad, why in (('{"plugin": {', "isn't valid JSON"), ('{"plugin": {}}', 'it needs'), ({'plugin': {}, 'players': {'nora': {}}}, "isn't a player key"),
                     ({'plugin': {'a': 'x' * 70000}, 'players': {}}, 'too big'), ({'plugin': {'': 1}, 'players': {}}, 'a key must be')):
        save(bad)
        check('unloaded' not in cmd('plugin import db', 'nothing changed') and why in text(), f'refused: {why}')

    deep = 1
    for _ in range(16):
        deep = [deep]
    new = {'plugin': {'starts': 41, 'from': 'file', 'deep': deep, 'third': 1 / 3}, 'players': {key: {'x': False}, 'f' * 16: {'y': {}}}}
    save(new)
    after = cmd('plugin import db', '[db] start 42 file')
    check('imported 6 value(s)' in after and 'PASS rows after a restart' in after, 'the plugin starts again with the new values, its tables stay')
    old = load(before)
    check(old['plugin'].get('from') == 'unload' and old['players'] == first['players'], 'the old values are kept in a file')
    cmd('plugin export db', 'exported 6')
    new['plugin']['starts'] = 42
    back = load(file)
    back['players']['f' * 16]['y'] = back['players']['f' * 16]['y'] or {}  # an empty table can be [] or {}
    check(back == new, 'and an export has what was imported')
    cmd('plugin export nothere', 'has nothing saved')
    cmd('plugin import nothere', 'no file')
    save(new)
    os.replace(file, os.path.join(data, 'moved.json'))
    cmd('plugin import moved', 'imported 6 value(s)')
    check(srv.poll() is None, 'server still running')
finally:
    srv.kill()
    srv.wait()
    out.close()
if fails:
    print('server folder:', tmp)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print(f'{fails} failed')
sys.exit(fails)
