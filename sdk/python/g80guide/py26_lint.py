#!/usr/bin/env python3
"""Python 2.6 compatibility lint for the code that runs on the head unit (docs/31 section 5.8).

    python3 tools/excursion15/py26_lint.py [files...]

Default: every on-car tools/excursion15/*.py plus the three shared files with excursion 15 hooks.
Reports file:line for constructs Python 2.6.4 does not have (set/dict comprehensions, set
literals, multi-item with, auto-numbered '{}'.format, argparse, OrderedDict, check_output,
memoryview, nonlocal, f-strings, .hex() calls, int.bit_length, bytearray.fromhex) and runs
`python2.7 -m py_compile` on each file (skipped with a note when python2.7 is absent). Exits 1 on
any finding. Lines marked `# py26: ok` are exempt (e.g. a guarded memoryview for Python 3 only).
"""
import ast
import glob
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
HOST_ONLY = ('py26_lint.py', 'test_x15.py', 'test_cpstream.py', 'make_prewarm.py')
AUTO_FMT = re.compile(r'(?<!\{)\{(?:[!:][^{}]*)?\}')


def default_files():
    out = sorted([p for p in glob.glob(os.path.join(HERE, '*.py')) if os.path.basename(p) not in HOST_ONLY])
    out += [os.path.join(REPO, 'tools', 'excursion8', 'x8_receiver.py'),
            os.path.join(REPO, 'tools', 'excursion6', 'x6_carplay.py'),
            os.path.join(REPO, 'carplay', 'hu', 'roleswitch.py')]
    return out


def find_python27():
    for c in ('python2.7', os.path.expanduser('~/.pyenv/versions/2.7.18/bin/python2.7')):
        p = shutil.which(c) if not os.path.isabs(c) else (c if os.path.exists(c) else None)
        if p:
            try:
                if subprocess.call([p, '-c', 'import sys; sys.exit(sys.version_info[:2] != (2, 7))'],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0:
                    return p
            except OSError:
                pass
    return None


def check_source(src, name='<src>'):
    """[(line, message)] for one source text."""
    try:
        tree = ast.parse(src, name)
    except SyntaxError as e:
        return [(e.lineno or 0, 'syntax error (python 3 parse): %s' % e.msg)]
    lines = src.splitlines()
    out = []

    def add(node, msg):
        ln = getattr(node, 'lineno', 0)
        if 0 < ln <= len(lines) and '# py26: ok' in lines[ln - 1]:
            return
        out.append((ln, msg))
    for node in ast.walk(tree):
        if isinstance(node, ast.SetComp):
            add(node, 'set comprehension')
        elif isinstance(node, ast.DictComp):
            add(node, 'dict comprehension')
        elif isinstance(node, ast.Set):
            add(node, 'set literal {...}')
        elif isinstance(node, (ast.With, getattr(ast, 'AsyncWith', ast.With))) and len(node.items) > 1:
            add(node, 'with with several items')
        elif isinstance(node, ast.Nonlocal):
            add(node, 'nonlocal')
        elif isinstance(node, ast.JoinedStr):
            add(node, 'f-string')
        elif isinstance(node, ast.Import):
            for a in node.names:
                if a.name.split('.')[0] == 'argparse':
                    add(node, 'import argparse')
        elif isinstance(node, ast.ImportFrom):
            for a in node.names:
                if (node.module or '') == 'argparse' or a.name in ('OrderedDict', 'check_output'):
                    add(node, 'import of %s' % a.name)
        elif isinstance(node, ast.Attribute):
            if node.attr in ('OrderedDict', 'check_output'):
                add(node, '%s (not in 2.6)' % node.attr)
            if node.attr == 'fromhex' and isinstance(node.value, ast.Name) and node.value.id in ('bytearray', 'bytes'):
                add(node, '%s.fromhex (use binascii.unhexlify)' % node.value.id)
        elif isinstance(node, ast.Name) and node.id == 'memoryview':
            add(node, 'memoryview')
        elif isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute):
            if node.func.attr in ('hex', 'bit_length') and not node.args:
                add(node, '.%s() call' % node.func.attr)
            if node.func.attr == 'format':
                base = node.func.value
                s = None
                if isinstance(base, ast.Constant) and isinstance(base.value, str):
                    s = base.value
                if s is not None and AUTO_FMT.search(s.replace('{{', '').replace('}}', '')):
                    add(node, "auto-numbered '{}'.format")
            if node.func.attr == 'Popen' and any([k.arg == 'timeout' for k in node.keywords]):
                add(node, 'Popen(timeout=)')
    return sorted(out)


def main(argv):
    files = argv or default_files()
    bad = 0
    for f in files:
        try:
            src = open(f).read()
        except (IOError, OSError) as e:
            print('%s: cannot read: %s' % (f, e))
            bad += 1
            continue
        for ln, msg in check_source(src, f):
            print('%s:%d: %s' % (os.path.relpath(f), ln, msg))
            bad += 1
    py27 = find_python27()
    if py27 is None:
        print('note: python2.7 not found; py_compile skipped')
    else:
        for f in files:
            r = subprocess.run([py27, '-c', 'import py_compile, sys; py_compile.compile(sys.argv[1], '
                                'cfile="/dev/null", doraise=True)', f], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
            if r.returncode != 0:
                print('%s: python2.7 py_compile failed:\n%s' % (os.path.relpath(f), r.stdout.decode('utf-8', 'replace')))
                bad += 1
    print('py26_lint %s (%d files, %d findings, python2.7 %s)' % ('PASS' if not bad else 'FAIL', len(files), bad,
                                                                    'yes' if py27 else 'absent'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
