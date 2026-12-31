#!/usr/bin/env python3
"""The force a wheel makes of the calls written by NFS3_FFSIM / NFS4_FFSIM (input_sdl.c).

  ff_sim.py calls.csv [--from MS --to MS]

Plays the vibrations (effects 1, 2 and the jolt 3) at 1 kHz as three kinds of driver would and prints, for the time
effect 1 (the road) runs, the mean force (a steady pull; + is one side, - the other), its RMS (the vibration) and
the longest time on one side:
  restart    an update starts the effect over at the phase it is given (DirectInput without DIEP_NORESTART)
  nophase    the same, but the driver does not know phases: every start is at the beginning
  keep       an update changes the effect and lets it run on
1 = the wheel's strongest. Steering springs are left out."""
import argparse, math, csv

def shape(kind, x):
    x -= math.floor(x)
    if kind == 'sine': return math.sin(2 * math.pi * x)
    return 4 * x if x < .25 else 2 - 4 * x if x < .75 else 4 * x - 4      # a triangle from 0 up

def play(rows, model, t0, t1):
    fx = {k: None for k in (1, 2, 3)}; on = {k: None for k in (1, 2, 3)}   # on: [start ms, phase]
    out = {1: [], 'all': []}; i = 0
    for t in range(t0, t1):
        while i < len(rows) and rows[i][0] <= t:
            ms, what, k, kind, mag, per, ph, _, length = rows[i]; i += 1
            if k not in fx: continue
            if what in ('new', 'update'):
                old = fx[k]; fx[k] = (kind, mag / 32767, max(per, 1), ph / 36000, length)
                if what == 'update' and on[k]:
                    if model == 'keep' and old: on[k] = [ms, on[k][1] + (ms - on[k][0]) / old[2]]
                    else: on[k] = [ms, 0.0]
            elif what == 'run': on[k] = [ms, 0.0]
            else: on[k] = None
        f = {}
        for k in fx:
            f[k] = 0.0
            if on[k] and fx[k]:
                kind, mag, per, ph, length = fx[k]; dt = t - on[k][0]
                if length >= 0 and dt >= length: continue
                f[k] = abs(mag) * shape(kind, dt / per) if model == 'nophase' else mag * shape(kind, on[k][1] + dt / per + ph)
        if on[1]: out[1].append(f[1]); out['all'].append(sum(f.values()))
    return out

def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('file'); a.add_argument('--from', dest='a', type=int); a.add_argument('--to', dest='b', type=int)
    a = a.parse_args(); rows = []
    for r in csv.reader(open(a.file)):
        if len(r) == 9: rows.append((int(r[0]), r[1], int(r[2]), r[3], *map(int, r[4:])))
    rows = [r for r in rows if r[3] not in ('spring', 'constant')]
    if not rows: raise SystemExit('no vibrations in the file')
    base = rows[0][0]; t0 = a.a if a.a is not None else 0; t1 = a.b if a.b is not None else rows[-1][0] - base + 1
    rows = [(r[0] - base,) + r[1:] for r in rows]
    n = sum(1 for r in rows if r[2] == 1 and r[1] == 'update' and t0 <= r[0] < t1)
    for model in ('restart', 'nophase', 'keep'):
        o = play(rows, model, t0, t1)
        for name, f in (('road', o[1]), ('all', o['all'])):
            if not f: print(model, 'the road effect never ran'); break
            m = sum(f) / len(f); rms = math.sqrt(sum(x * x for x in f) / len(f)); best = run = 0; s = 0
            for x in f:
                q = (x > 0) - (x < 0)
                run = run + 1 if q and q == s else 1; s = q; best = max(best, run if q else 0)
            print('%-8s %-5s %6.1f s, %d updates: mean %+.3f, RMS %.3f, longest on one side %d ms'
                  % (model, name, len(f) / 1000, n, m, rms, best))
if __name__ == '__main__': main()
