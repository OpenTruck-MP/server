#!/usr/bin/env python3
"""Offline test of ot.http (docs/18 "Web requests"). Stdlib only. Starts a small website on 127.0.0.1:43190, a port nobody may
reach on 43191, and its own server with tools/plugin_tests/http_a (about 25 s).

  python -I tools/http_test.py [server exe] [--online]      (--online: also asks https://example.com, for the certificate check)

Prints PASS/FAIL per check; exit code = failures.
"""
import http.server
import json
import os
import re
import shutil
import signal
import socketserver
import subprocess
import sys
import tempfile
import threading
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
ONLINE = '--online' in sys.argv
args = [a for a in sys.argv[1:] if a != '--online']
EXE = args[0] if args else os.path.join(os.path.dirname(TOOLS), 'build', 'server', 'Release', 'opentruck_server.exe')
PORT = 43139
fails = 0
tmp = tempfile.mkdtemp(prefix='ot_http_')
shutil.copytree(os.path.join(TOOLS, 'plugin_tests', 'http_a'), os.path.join(tmp, 'plugins', 'http_a'))
log = os.path.join(tmp, 'server.log')
seen, forbidden = [], []


class Site(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def answer(self, status, body=b'', **headers):
        self.send_response(status)
        for name, value in headers.items():
            self.send_header(name.replace('_', '-'), value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        body = self.rfile.read(int(self.headers.get('Content-Length', 0)))
        path = self.path.split('?')[0]
        seen.append((time.monotonic(), self.command, self.path, body))
        to = {'/redirect': '/echo', '/to_other': 'http://127.0.0.1:43191/', '/to_site': 'https://google.com/', '/to_local': 'https://localhost/',
              '/loop': '/loop'}.get(path)
        if path == '/echo':
            got = {'method': self.command, 'path': self.path, 'body': body.decode('utf-8', 'replace'), 'size': len(body),
                   'type': self.headers.get('Content-Type'), 'key': self.headers.get('X-Key')}
            self.answer(200, json.dumps(got).encode(), Content_Type='application/json', X_Test='yes')
        elif to:
            self.answer(302, Location=to)
        elif path == '/badjson':
            self.answer(200, b'{oops', Content_Type='application/json')
        elif path == '/big':
            self.answer(200, b'x' * (1 << 20) + b'x')
        elif path == '/slow':
            time.sleep(2)
        elif path == '/bye':
            time.sleep(0.5)  # the server has to wait for this one when it stops
            seen.append((time.monotonic(), 'DONE', '/bye', body))
            self.answer(200)
        elif path == '/drip':
            self.send_response(200)
            self.end_headers()
            for _ in range(20):
                self.wfile.write(b'x')
                self.wfile.flush()
                time.sleep(0.2)
        else:
            self.answer(404 if path == '/nothing' else 200)

    do_POST = do_PUT = do_GET


class Quiet(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, *_):
        pass


class Forbidden(socketserver.BaseRequestHandler):
    def handle(self):
        forbidden.append(self.client_address)


sites = [Quiet(('127.0.0.1', 43190), Site), socketserver.TCPServer(('127.0.0.1', 43191), Forbidden)]
for site in sites:
    threading.Thread(target=site.serve_forever, daemon=True).start()


def check(ok, what):
    global fails
    print('PASS' if ok else 'FAIL', what, flush=True)
    fails += not ok


def text():
    with open(log, encoding='utf-8', errors='replace') as f:
        return f.read()


def wait(words, seconds, at=0):
    end = time.monotonic() + seconds
    while time.monotonic() < end and words not in text()[at:]:
        time.sleep(0.05)
    return words in text()[at:]


def reload(settings):
    at = len(text())
    with open(settings_file, 'w', encoding='utf-8') as f:
        f.write(settings)
    with open(os.path.join(tmp, 'cmd.txt'), 'w') as f:
        f.write('plugin reload http_a\n')
    wait('cmd: plugin reload', 3, at)
    time.sleep(0.3)
    return at


if ONLINE:  # its own plugin: http_a uses up its 60 a minute
    os.makedirs(os.path.join(tmp, 'plugins', 'http_b', 'server'))
    os.makedirs(os.path.join(tmp, 'plugin_settings'))
    with open(os.path.join(tmp, 'plugins', 'http_b', 'plugin.toml'), 'w') as f:
        f.write('id = "http_b"\nversion = "1"\napi = 1\nhttp = true\nallowed_hosts = ["*"]\n')
    with open(os.path.join(tmp, 'plugin_settings', 'http_b.toml'), 'w') as f:
        f.write('http = true\n')
    with open(os.path.join(tmp, 'plugins', 'http_b', 'server', 'init.luau'), 'w') as f:
        f.write('local ot = require("@opentruck")\nfor _, url in { "https://example.com/", "https://wrong.host.badssl.com/", "https://localtest.me/" } do\n'
                '  ot.http.get(url, function(reply, err) ot.log(`{url} {if reply then reply.status else err}`) end)\nend\n')
settings_file = os.path.join(tmp, 'plugin_settings', 'http_a.toml')
flags = subprocess.CREATE_NEW_PROCESS_GROUP if os.name == 'nt' else 0
with open(log, 'w') as out:
    srv = subprocess.Popen([EXE, '--config', 'off', '--port', str(PORT), '--http', 'off', '--plugins', os.path.join(tmp, 'plugins'), '--layouts', tmp,
                            '--cmd', os.path.join(tmp, 'cmd.txt')], stdout=out, stderr=out, creationflags=flags)
try:
    check(wait('off: false the host', 4), 'off until the host turns it on')
    check('http_a wants to use the web (sites: example.com, *.example.org' in text(), 'the log says what it wants and how to allow it')
    with open(settings_file, encoding='utf-8') as f:
        made = f.read()
    check('#http = true' in made and 'example.com' in made, 'its settings file has the line to turn it on')

    at = reload('http = "yes"\n')
    check('http must be true or false' in text()[at:], 'http = "yes" is refused')
    at = reload('http = true\nhttp_hosts = ["http://x/"]\n')
    check("isn't a site" in text()[at:], 'a bad site in http_hosts is refused')
    at = reload('http = true\nhttp_hosts = ["127.0.0.1:43190", "127.0.0.1:43192"]\n')
    check('can use the web, sites: example.com' in text()[at:] and 'and yours: 127.0.0.1:43190' in text()[at:], 'on, and the log lists the sites')
    check(wait('[http_a] done', 25, at), 'the test plugin ran to the end')
    for line in re.findall(r'\[http_a\] ((?:PASS|FAIL) .*)', text()[at:]):
        check(line.startswith('PASS'), line[5:])
    check('http: 127.0.0.1 answered 404' in text()[at:], 'a failure nobody listens to goes to the log')
    check(not forbidden, 'the port nobody allowed saw no connection')
    starts = [t for t, _, path, _ in seen if path == '/slow']
    check(srv.poll() is None and starts, 'the server is still fine')

    at = reload('http = true\nhttp_hosts = ["127.0.0.1:43190"]\n')
    check(any(path == '/bye' for _, _, path, _ in seen), 'onUnload can still send something')
    if ONLINE:
        check('WARNING: http_b can send anything to ANY website' in text(), 'a plugin that may use any site gets a warning')
        check(wait('https://example.com/ 200', 5), 'https works')
        check(wait("https://wrong.host.badssl.com/ the site's certificate isn't valid", 5), 'a wrong certificate is refused')
        check(wait('https://localtest.me/ localtest.me is a local address', 5), 'a public name for a local address is refused')
    time.sleep(2)  # the plugin just used up its 60 a minute: one comes back every second
    seen.clear()
    stopped = time.monotonic()
    if os.name == 'nt':
        srv.send_signal(signal.CTRL_BREAK_EVENT)
    else:
        srv.terminate()
    try:
        srv.wait(8)
    except subprocess.TimeoutExpired:
        pass
    late = [f'{kind} {path} after {at - stopped:.1f} s' for at, kind, path, _ in seen]
    check(srv.poll() is not None and any(x.startswith('DONE') for x in late), 'the server waits for the last request when it stops')
    if srv.poll() is None or len(late) != 2:
        print(f'  exit code {srv.poll()} after {time.monotonic() - stopped:.1f} s, requests {late}, the log ends with', *text().splitlines()[-6:], sep='\n  ')
finally:
    if srv.poll() is None:
        srv.kill()
        srv.wait()
if fails:
    print('log:', log)
else:
    shutil.rmtree(tmp, ignore_errors=True)
print('all passed' if not fails else f'{fails} failed')
sys.exit(fails)
