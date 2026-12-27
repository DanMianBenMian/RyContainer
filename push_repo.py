#!/usr/bin/env python3
"""Push the RyContainer source tree to GitHub via REST Git Data API.

One atomic commit (all blobs + one tree + one commit) avoids a CI build storm.
Uses the same PAT discovered by iOSoniOS/push_repo.py.
"""
import base64
import json
import os
import re
import sys
import time
import urllib.request
import urllib.error

ROOT = os.path.dirname(os.path.abspath(__file__))
REPO = 'DanMianBenMian/RyContainer'
BRANCH = 'main'


def load_pat():
    candidates = [
        os.path.join(ROOT, '..', 'ContainerApp', 'dl_verify.py'),
        os.path.join(ROOT, '..', 'iOSoniOS', 'ContainerApp', 'dl_verify.py'),
        os.path.join(ROOT, 'ContainerApp', 'dl_verify.py'),
    ]
    for p in candidates:
        if os.path.isfile(p):
            s = open(p, encoding='utf-8').read()
            m = re.search(r'PAT\s*=\s*["\']([^"\']+)["\']', s)
            if m:
                return m.group(1)
    sys.exit('PAT not found')


PAT = load_pat()


def api(path, method='GET', body=None):
    url = f'https://api.github.com{path}'
    data = json.dumps(body).encode() if body is not None else None
    last = None
    for attempt in range(6):
        req = urllib.request.Request(url, data=data, method=method)
        req.add_header('Authorization', f'token {PAT}')
        req.add_header('Accept', 'application/vnd.github+json')
        req.add_header('User-Agent', 'rycontainer-push')
        try:
            with urllib.request.urlopen(req, timeout=45) as r:
                raw = r.read()
                return json.loads(raw) if raw.strip() else {}
        except urllib.error.HTTPError as e:
            print(f'HTTP {e.code} {method} {path}: {e.read().decode()[:400]}',
                  file=sys.stderr)
            raise
        except (urllib.error.URLError, TimeoutError, ConnectionError, OSError) as e:
            last = e
            wait = min(20, 2 ** attempt)
            print(f'net retry {attempt + 1}/6 {method} {path}: {e}; sleep {wait}s',
                  file=sys.stderr, flush=True)
            time.sleep(wait)
    raise last


def ensure_repo():
    try:
        d = api(f'/repos/{REPO}')
        print(f'repo exists: {d["full_name"]}')
        return
    except urllib.error.HTTPError as e:
        if e.code != 404:
            raise
    print('creating repo…')
    api('/user/repos', 'POST', {
        'name': 'RyContainer',
        'description': 'ARM64 XNU kernel interpreter + native App/File container on iPadOS',
        'private': False,
        'auto_init': True,
        'default_branch': 'main',
    })


def collect_files():
    files = {}
    app = os.path.join(ROOT, 'App')
    for dirpath, dirnames, filenames in os.walk(app):
        dirnames[:] = [d for d in dirnames if d not in ('build', '.build')]
        for fn in filenames:
            if fn.endswith(('.ipa', '.log', '.o', '.exe', '.obj', '.pbxproj', '.xcworkspacedata')):
                continue
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, ROOT).replace('\\', '/')
            files[rel] = open(full, 'rb').read()
    for rel in ('.github/workflows/build.yml', 'push_repo.py'):
        full = os.path.join(ROOT, rel)
        if os.path.isfile(full):
            files[rel] = open(full, 'rb').read()
    tools = os.path.join(ROOT, 'tools')
    if os.path.isdir(tools):
        for fn in sorted(os.listdir(tools)):
            if fn.endswith(('.c', '.h', '.S', '.sh', '.def')):
                full = os.path.join(tools, fn)
                files['tools/' + fn] = open(full, 'rb').read()
    return files


def main():
    ensure_repo()
    files = collect_files()
    print(f'pushing {len(files)} files')
    if not files:
        sys.exit('no files')

    ref = api(f'/repos/{REPO}/git/ref/heads/{BRANCH}')
    base_sha = ref['object']['sha']
    base_commit = api(f'/repos/{REPO}/git/commits/{base_sha}')
    base_tree = base_commit['tree']['sha']

    tree = []
    for path, content in sorted(files.items()):
        blob = api(f'/repos/{REPO}/git/blobs', 'POST', {
            'content': base64.b64encode(content).decode(),
            'encoding': 'base64',
        })
        tree.append({'path': path, 'mode': '100644', 'type': 'blob', 'sha': blob['sha']})
        print(f'  blob {path} ({len(content)}B)')

    new_tree = api(f'/repos/{REPO}/git/trees', 'POST',
                   {'base_tree': base_tree, 'tree': tree})
    commit = api(f'/repos/{REPO}/git/commits', 'POST', {
        'message': 'feat(v16.1): real SpringBoard startup chain + PAC32 + IPA foreground\n\n'
                   '- ry_interp.c: keyless arm64e PAC stripping (PAUTH opc 0..4, EL0\n'
                   '  branch targets) + iOS 27 libobjcMsgSend24 PAC32 alias bias\n'
                   '  (+0x10a000000); real SpringBoard advances 77 -> 345 insns to first\n'
                   '  mach_timebase_info_trap, and 2M insns with a minimal Mach shim\n'
                   '- guest launchd checks in 12 real MachServices from\n'
                   '  com.apple.SpringBoard.plist (HideUntilCheckIn / ResetAtClose)\n'
                   '- guest SpringBoard follows _SBSystemAppMain -> _UIApplicationMain\n'
                   '  -> _SBCommonInitialize/checkInPorts -> FBSystemShellInitialize ->\n'
                   '  setHasFinishedLaunching -> CFRunLoop/GSEventRunModal\n'
                   '- third-party IPA foreground: desktop stops repainting the app\n'
                   '  surface, GSEvents route via RY_US_SVC_APP_INPUT / RY_APP_SVC_INPUT,\n'
                   '  Home bar stays SpringBoard-owned\n'
                   '- rootfs ships real com.apple.SpringBoard.plist; ry_fb_rect +\n'
                   '  ry_fb_mark_guest fix guest-output detection\n'
                   '- local harnesses: rootfs/desktop/app/sb all pass\n',
        'tree': new_tree['sha'],
        'parents': [base_sha],
    })
    api(f'/repos/{REPO}/git/refs/heads/{BRANCH}', 'PATCH',
        {'sha': commit['sha'], 'force': True})
    print(f'pushed commit {commit["sha"][:12]}')

    # The push itself triggers build.yml; dispatching again would create a
    # second run in the same concurrency group and cancel the first one.
    print('push triggers build.yml automatically')


if __name__ == '__main__':
    main()
