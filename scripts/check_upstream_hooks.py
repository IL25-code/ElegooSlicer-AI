#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-only
# AISlicer: checks our hooks in upstream ElegooSlicer files (docs/plan/upstream-hooks.md) after a merge.
# Fails when an upstream file we changed is not in the hooks list (deleted files: its "Deleted upstream files"
# table, where a path ending in / covers a folder), a listed file lost its AISlicer marker
# (or has fewer markers than at --ref, or a conflict marker), or GLCanvas3D::render() no longer matches the
# version src/aislicer/render/CanvasCapture.cpp was synced with. See docs/plan/upstream-merge.md.
# Usage: python scripts/check_upstream_hooks.py [--base REV] [--upstream REF] [--ref REV] | --self-test
import argparse, difflib, hashlib, os, re, subprocess, sys

OURS = ['docs', 'src/aislicer', 'tests/aislicer', 'tools/aislicer-mcp', 'tools/connector']
HOOKS_DOC = 'docs/plan/upstream-hooks.md'
DELETED_HEADING = '## Deleted upstream files'
CANVAS_CPP = 'src/slic3r/GUI/GLCanvas3D.cpp'
CAPTURE_CPP = 'src/aislicer/render/CanvasCapture.cpp'
RENDER_SIG = 'void GLCanvas3D::render(bool only_init)'
SYNC_RE = re.compile(rb'render\(\) body hash: ([0-9a-f]{12})')


def git(*args, check=True):
    r = subprocess.run(['git', *args], capture_output=True)
    if check and r.returncode != 0:
        sys.exit(f"git {' '.join(args)} failed: {r.stderr.decode(errors='replace').strip()}")
    return r.stdout if r.returncode == 0 else None


def doc_paths(doc_text):
    """Backticked tokens in the table rows of the hooks list."""
    return {t for line in doc_text.splitlines() if line.startswith('|') for t in re.findall(r'`([^`\s]+)`', line)}


def deleted_paths(doc_text):
    """Backticked paths in the first column of the table rows (the deleted-files table)."""
    return {t for line in doc_text.splitlines() if line.startswith('|')
            for t in re.findall(r'`([^`\s]+)`', line.split('|')[1])}


def is_listed_deletion(path, deleted):
    return any(path == d or (d.endswith('/') and path.startswith(d)) for d in deleted)


def came_back(deleted_path, upstream_files, exists=os.path.exists):
    """Upstream files under a listed deletion that are present; our own files in such a folder are fine."""
    return [f for f in upstream_files if is_listed_deletion(f, {deleted_path}) and exists(f)]


def function_body(src, signature):
    """Text of the function from signature to its closing brace, or None."""
    # shortcut: counts braces without skipping strings/comments; fine for render(), upgrade if a brace in a string breaks it.
    start = src.find(signature)
    if start < 0:
        return None
    depth, i = 0, src.index('{', start)
    for j in range(i, len(src)):
        depth += {'{': 1, '}': -1}.get(src[j], 0)
        if depth == 0:
            return src[start:j + 1]
    return None


def body_hash(body):
    return hashlib.sha1(''.join(body.split()).encode()).hexdigest()[:12]


def markers(data):
    return data.lower().count(b'aislicer')


def self_test():
    src = 'int x;\nvoid GLCanvas3D::render(bool only_init)\n{\n  if (a) { b(); }\n}\nvoid other() {}\n'
    body = function_body(src, RENDER_SIG)
    assert body.endswith('b(); }\n}') and 'other' not in body
    assert function_body(src, 'void missing()') is None
    assert body_hash(body) == body_hash(body.replace('\n', '\n    '))  # whitespace does not count
    assert body_hash(body) != body_hash(body.replace('b()', 'c()'))
    doc = '| `version.inc`, `src/a.cpp` | `x()` |\nnot a row `b.cpp`\n'
    assert doc_paths(doc) == {'version.inc', 'src/a.cpp', 'x()'}
    dels = deleted_paths('| Path | Why |\n|---|---|\n| `sandboxes/`, `Build.PL` | uses `x.cpp` |\n')
    assert dels == {'sandboxes/', 'Build.PL'}
    assert is_listed_deletion('sandboxes/a/b.cpp', dels) and is_listed_deletion('Build.PL', dels)
    assert not is_listed_deletion('sandboxes.txt', dels) and not is_listed_deletion('x.cpp', dels)
    present = {'.github/ours.yml', '.github/bot.yml', 'Build.PL'}.__contains__
    assert came_back('.github/', ['.github/ci.yml', 'x.cpp'], present) == []
    assert came_back('.github/', ['.github/ci.yml', '.github/bot.yml'], present) == ['.github/bot.yml']
    assert came_back('Build.PL', ['Build.PL'], present) == ['Build.PL']
    assert markers(b'// AISlicer: x\n# aislicer') == 2
    assert SYNC_RE.search(b'// GLCanvas3D::render() body hash: 0123456789ab').group(1) == b'0123456789ab'
    print('self-test passed')


def main():
    ap = argparse.ArgumentParser(description='Check the AISlicer hooks in upstream files.')
    ap.add_argument('--base', help='upstream commit our changes sit on (default: MERGE_HEAD during a merge, '
                                   'else merge-base of HEAD and --upstream)')
    ap.add_argument('--upstream', default='elegoo-gh/main', help='upstream ref (default elegoo-gh/main)')
    ap.add_argument('--ref', default='HEAD', help='marker counts must not drop below this commit (default HEAD)')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    os.chdir(git('rev-parse', '--show-toplevel').decode().strip())

    base = a.base
    if not base:
        merging = git('rev-parse', '-q', '--verify', 'MERGE_HEAD', check=False)
        base = merging.decode().strip() if merging else git('merge-base', 'HEAD', a.upstream).decode().strip()
    base = git('rev-parse', '--short', base + '^{commit}').decode().strip()
    print(f'base {base}, ref {a.ref}')

    fails = []
    hooks_text, _, deleted_text = open(HOOKS_DOC, encoding='utf-8').read().partition(DELETED_HEADING)
    doc, deleted = doc_paths(hooks_text), deleted_paths(deleted_text)
    in_base = set(git('ls-tree', '-r', '--name-only', base).decode().splitlines())
    excludes = [f':!{d}' for d in OURS]
    changed = git('diff', '--name-only', '--no-renames', '--diff-filter=MDT', base, '--', '.', *excludes).decode().splitlines()
    for f in changed:
        if f not in doc and not (not os.path.exists(f) and is_listed_deletion(f, deleted)):
            fails.append(f'{f}: changed since {base} but not in {HOOKS_DOC}')
    for d in sorted(deleted):
        if not any(is_listed_deletion(f, {d}) for f in in_base):
            fails.append(f'{d}: listed as deleted but not an upstream file at {base}')
        elif back := came_back(d, in_base):
            fails.append(f'{d}: listed as deleted but {min(back)} is present (did a merge bring it back?)')

    listed = sorted(p for p in doc if p in in_base or os.path.isfile(p))
    for f in listed:
        if not os.path.isfile(f):
            fails.append(f'{f}: in {HOOKS_DOC} but gone')
            continue
        if f not in in_base:
            continue  # one of our own files named in the list
        data = open(f, 'rb').read()
        if markers(data) == 0:
            fails.append(f'{f}: no AISlicer marker left')
        before = git('show', f'{a.ref}:{f}', check=False)
        if before is not None and markers(data) < markers(before):
            fails.append(f'{f}: {markers(data)} AISlicer markers, {markers(before)} at {a.ref}')
        if re.search(rb'^(<<<<<<<|>>>>>>>) ', data, re.M):
            fails.append(f'{f}: conflict markers')
    print(f'{len(changed)} upstream files changed since {base}, {len(listed)} files in {HOOKS_DOC}, '
          f'{len(deleted)} deleted paths listed')

    # CanvasCapture repeats the scene passes of GLCanvas3D::render(): a changed render() needs a look.
    now = function_body(open(CANVAS_CPP, encoding='utf-8', errors='replace').read(), RENDER_SIG)
    synced = SYNC_RE.search(open(CAPTURE_CPP, 'rb').read())
    if now is None:
        fails.append(f'{CANVAS_CPP}: {RENDER_SIG} not found')
    elif synced is None:
        fails.append(f'{CAPTURE_CPP}: no "render() body hash: <12 hex>" line')
    elif body_hash(now) != synced.group(1).decode():
        fails.append(f'GLCanvas3D::render() changed (hash {body_hash(now)}, {CAPTURE_CPP} synced with '
                     f'{synced.group(1).decode()}): bring render_scene_for_capture/render_offscreen in step, then '
                     f'put the new hash in {CAPTURE_CPP}')
        old = function_body((git('show', f'{a.ref}:{CANVAS_CPP}', check=False) or b'').decode(errors='replace'), RENDER_SIG)
        if old and old != now:
            sys.stdout.writelines(difflib.unified_diff(old.splitlines(True), now.splitlines(True),
                                                       f'render() at {a.ref}', 'render() now'))
    else:
        print(f'GLCanvas3D::render() unchanged (hash {body_hash(now)})')

    for f in fails:
        print('FAIL', f)
    print('OK' if not fails else f'{len(fails)} problem(s)')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
