"""Deterministic-mode check of the PC build (NFS3_DET=1, see src/runtime/core.c).

Runs the benchmark key script in deterministic mode and compares the per-frame guest-memory hashes
with a saved reference. A lifter change that translates correctly leaves every hash unchanged; the
first differing frame narrows down where it went wrong.

  python -I tools/det_check.py --save NAME        run and save the hashes as the reference NAME
  python -I tools/det_check.py --ref NAME         run and compare with reference NAME
  options: --frames N (default 6000), --exe PATH, --keys SCRIPT (default: the PS3 tool's 'bench')
Logs and references live in _work/bench (never shared: game data).

Natives (src/runtime/native.c) are checked against the lifted code itself: --env NFS3_NATIVE_OFF=1
turns all of them off, a list of hex addresses only those. The reference for every change is the
lifted code plus the quad native 0x4c12e0, whose clip shortcut changes memory on purpose (PS3, PC):
  python -I tools/det_check.py --save liftq --env NFS3_NATIVE_OFF=<every native but 4c12e0>
"""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
BENCH = os.path.join(WORK, 'bench')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'ps3'))


def hashes(log):
    out = []
    with open(log, encoding='utf-8', errors='replace') as f:
        for line in f:
            if line.startswith('det: frame '):
                p = line.split()
                out.append((int(p[2]), p[4], p[7]))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--save')
    ap.add_argument('--ref')
    ap.add_argument('--frames', type=int, default=6000)
    ap.add_argument('--exe', default=os.path.join(WORK, 'build-pc', 'nfs3.exe'))
    ap.add_argument('--keys')
    ap.add_argument('--game', default=os.path.join(WORK, 'game'), help='game folder (default _work/game)')
    ap.add_argument('--tag', default='run')
    ap.add_argument('--env', action='append', default=[], help='extra NAME=VALUE for the run')
    a = ap.parse_args()
    if not (a.save or a.ref):
        ap.error('give --save NAME or --ref NAME')
    if a.keys is None:
        import console
        a.keys = console.SCRIPTS['bench']
    os.makedirs(BENCH, exist_ok=True)
    user = os.path.join(BENCH, 'user_' + a.tag)
    shutil.rmtree(user, ignore_errors=True)
    log = os.path.join(BENCH, 'det_%s.log' % a.tag)
    env = dict(os.environ, NFS3_KEYS=a.keys, NFS3_DET='1', NFS3_DET_FRAMES=str(a.frames))
    env['PATH'] = r'C:\msys64\ucrt64\bin;' + env.get('PATH', '')
    for kv in a.env:
        k, v = kv.split('=', 1)
        env[k] = v
    with open(log, 'w') as f:
        r = subprocess.run([a.exe, '--user', user, a.game], env=env, stdout=f, stderr=subprocess.STDOUT,
                           timeout=3600)
    got = hashes(log)
    print('%d frames hashed (exit %d), log %s' % (len(got), r.returncode, log))
    if a.save:
        with open(os.path.join(BENCH, 'ref_%s.txt' % a.save), 'w') as f:
            f.write(''.join('%d %s %s\n' % g for g in got))
        print('saved reference', a.save)
    if a.ref:
        ref = []
        with open(os.path.join(BENCH, 'ref_%s.txt' % a.ref)) as f:
            for line in f:
                n, t, h = line.split()
                ref.append((int(n), t, h))
        for g, w in zip(got, ref):
            if g != w:
                print('MISMATCH at frame %d (t %s s): got %s, reference %s' % (g[0], g[1], g[2], w[2]))
                sys.exit(1)
        if len(got) < len(ref):
            print('MISMATCH: run ended after %d of %d frames' % (len(got), len(ref)))
            sys.exit(1)
        print('identical to reference %s over %d frames' % (a.ref, len(ref)))


if __name__ == '__main__':
    main()
