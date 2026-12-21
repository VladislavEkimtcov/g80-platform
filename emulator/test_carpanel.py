#!/usr/bin/env python3
"""Host test: the emulator's web car panel (carpanel.py) starts with this repo alone and answers its media
endpoints. Until 2026-12-21 it imported the lab's tools/manage_images.py, which the repo split left behind,
so `g80emu web` died at start and every tap of tests/emulator_e2e.sh was lost. No VM is needed: the media
calls that would talk to QEMU are not made.
"""
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
FAILS = []


def check(cond, what):
    print(('ok   ' if cond else 'FAIL ') + what)
    if not cond:
        FAILS.append(what)


def free_port():
    s = socket.socket()
    s.bind(('127.0.0.1', 0))
    p = s.getsockname()[1]
    s.close()
    return p


def get(port, path, data=None):
    req = urllib.request.Request('http://127.0.0.1:%d%s' % (port, path), data=data)
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def main():
    port = free_port()
    tmp = tempfile.mkdtemp(prefix='g80panel_test.')
    card = os.path.join(tmp, 'card')
    os.makedirs(os.path.join(card, 'g80apps'))
    open(os.path.join(card, 'g80apps', 'readme.txt'), 'w').write('x')
    log = open(os.path.join(tmp, 'panel.txt'), 'w')
    # ports nobody listens on: the panel must start without a VM
    p = subprocess.Popen([sys.executable, os.path.join(HERE, 'carpanel.py'), '--port', str(port), '--qmp', '1',
                          '--mon', '1', '--run-dir', tmp], stdout=log, stderr=subprocess.STDOUT)
    try:
        code = None
        end = time.time() + 10
        while time.time() < end and p.poll() is None:
            try:
                code, _ = get(port, '/')
                break
            except OSError:
                time.sleep(0.2)
        check(p.poll() is None and code == 200, 'panel starts and serves its page (no lab tools needed)')
        code, body = get(port, '/api/media/catalog')
        check(code == 200 and json.loads(body) == [], 'catalog: empty (the card recipes stay in the lab)')
        code, body = get(port, '/api/media/inspect?target=' + card)
        j = json.loads(body)
        check(code == 200 and [f['path'] for f in j.get('files', [])] == ['g80apps/readme.txt'], 'inspect lists a folder')
        code, body = get(port, '/api/media/build', data=b'{"id": "game"}')
        check(code == 400 and 'no image catalog' in json.loads(body).get('error', ''), 'build: a clear 400, no crash')
    finally:
        p.kill()
        p.wait()
        log.close()
    if FAILS:
        print(open(os.path.join(tmp, 'panel.txt')).read()[-2000:])
    print('test_carpanel %s' % ('FAIL' if FAILS else 'PASS'))
    return 1 if FAILS else 0


if __name__ == '__main__':
    sys.exit(main())
