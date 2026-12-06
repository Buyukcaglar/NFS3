"""Alternating fixed-clock A/B runs of Vita eboot variants.

  python -I tools/vita/pairs.py --pairs 3 NAME=EBOOT NAME=EBOOT [...] [--secs 60] [--bench-args "..."]

A variant may add bench.py flags of its own after '@': base=eboot.bin par=eboot.bin@--parsound

For each pair, installs each variant in turn (the order alternates from pair to pair) with
console.py eboot, runs bench.py --clock fixed --no-shots --tag <prefix>_<name>_<i>, and reads the
"all first 10" line (the same race stretch in every run). Prints each run and then each variant's
mean. Ask the NFSSE and NFSHP2 sessions for the console first (it is shared). Leaves the last
variant installed: reinstall the one you want afterwards.
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
PY = sys.executable
FIRST10 = re.compile(r'all first 10: frame avg ([\d.]+) ms, GPU avg ([\d.]+) ms, main busy avg ([\d.]+) ms')


def run(args):
    p = subprocess.run([PY, '-I'] + args, cwd=ROOT, capture_output=True, text=True)
    return p.returncode, p.stdout + p.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('variants', nargs='+', help='NAME=path/to/eboot.bin[@--bench-flag ...]')
    ap.add_argument('--pairs', type=int, default=3)
    ap.add_argument('--secs', type=int, default=60)
    ap.add_argument('--prefix', default='ab')
    ap.add_argument('--bench-args', default='')
    a = ap.parse_args()
    vs = []
    for v in a.variants:
        name, rest = v.split('=', 1)
        path, _, flags = rest.partition('@')
        vs.append((name, path, flags.split()))
    res = {n: [] for n, _, _ in vs}
    for i in range(a.pairs):
        order = vs if i % 2 == 0 else vs[::-1]
        for name, path, flags in order:
            rc, out = run(['tools/vita/console.py', 'eboot', path])
            if rc or 'identical' not in out:
                sys.exit('install of %s failed:\n%s' % (name, out))
            tag = '%s_%s_%d' % (a.prefix, name, i + 1)
            rc, out = run(['tools/vita/bench.py', '--clock', 'fixed', '--no-shots', '--secs', str(a.secs),
                           '--tag', tag] + a.bench_args.split() + flags)
            m = FIRST10.search(out)
            if not m:
                print('%s: no result (rc %d)\n%s' % (tag, rc, out[-1500:]), flush=True)
                continue
            f, g, b = map(float, m.groups())
            res[name].append((f, g, b))
            print('%-24s first 10: frame %.2f  gpu %.2f  busy %.2f' % (tag, f, g, b), flush=True)
    print()
    for name, rs in res.items():
        if rs:
            n = len(rs)
            print('%-12s %d runs  frame %.2f  gpu %.2f  busy %.2f   (frames: %s)' % (
                name, n, sum(r[0] for r in rs) / n, sum(r[1] for r in rs) / n, sum(r[2] for r in rs) / n,
                ' '.join('%.2f' % r[0] for r in rs)))


if __name__ == '__main__':
    main()
