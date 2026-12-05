"""Reproducible PS3 race benchmark over webMAN (the console's address: NFS3_PS3_IP, see console.py).

  python -I tools/ps3/bench.py --tag NAME [--secs 60] [--clock fixed|free] [--runs N]
         [--frames N] [--flags worker,vjob,...] [--other-eboot FILE --other-label NAME] [--shots]
         [--port KEY=VALUE ...] [--other-port KEY=VALUE ...] [--shot-frame N]

One run: the benchmark key script (console.SCRIPTS 'bench': the saved single race, the test autopilot
from the countdown for --secs seconds), then the game is quit and the log and the raw per-frame
records (USER/frames.csv) are fetched. Each run gets a manifest (tools/bench_manifest.py) that names
the build, the settings in effect and the hashes of the game's config.dat and the port's port.txt as
they were on the console; results go to _work/ps3/bench/<tag>/.

Explicit and reversible:
  --clock is required in the result: `fixed` creates USER/fixclock for the run (every run then renders
  similar frames: the race is not the same from run to run on the console, only its time steps are),
  `free` runs with the real clock (what a player gets; only this kind counts for frame-rate
  acceptance), `det` creates USER/det (deterministic mode, core.c: a virtual clock, thread switches
  at fixed points, the pad ignored, silent; every run renders the same frames, so --shot-frame
  captures of two builds or settings must be identical; its frame times are virtual and the manifest
  marks such runs unusable as measurements).
  Every file the run creates, changes or removes on the console (flag files, keys.txt, EBOOT.BIN with
  --other-eboot, the log, frames.csv) is saved first and put back afterwards, also when the run fails
  or is interrupted. Saves and config.dat are read, never written. port.txt is written only with
  --port (an option of the port for these runs, such as antialias=4: the line is replaced or added),
  and put back like the rest; the log's quality line shows what took effect.
  The console is left on the XMB. A session this tool did not start is never touched (console.guard).

Paired comparison (--other-eboot): runs alternate A B B A A B ... between the installed EBOOT.BIN (A)
and FILE (B), --runs of each, so drift over time (temperature, background activity) does not favour
one side. The summary gives each side's runs separately and the paired differences; nothing is
averaged away. --shots takes one full-size frame capture in an extra run that is not timed.

Before running: ask the NFSSE and NFSHP2 sessions for the console (the consoles are shared).
"""
import argparse
import json
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(__file__))
import console  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
FLAGS = ('fixclock', 'det', 'worker', 'vjob', 'ab', 'prof', 'time', 'trace', 'smt_burn')   # main_ps3.c
CONFIG = console.USER + '/fedata/config/config.dat'
PORT = console.USER + '/port.txt'
ABSENT = object()                                       # one_run: remove port.txt


class Restore:
    """What the console's files were before the run; put() them back in any case."""

    def __init__(self):
        self.saved = {}

    def note(self, path):
        if path not in self.saved:
            self.saved[path] = console.get(path)          # None: was absent

    def restore(self):
        bad = []
        for path, data in self.saved.items():
            try:
                if data is None:
                    console.delete(path)
                else:
                    console.put(path, data)
            except Exception as e:                        # keep going: restore as much as possible
                bad.append('%s (%s)' % (path, type(e).__name__))
        return bad


def with_port(text, kvs):
    """port.txt with each KEY=VALUE line replaced (or added)."""
    lines = text.decode('utf-8', 'replace').split(chr(10))
    for kv in kvs:
        k, eq, v = kv.partition('=')
        k, v = k.strip(), v.strip()
        if not k or not eq:
            raise SystemExit('port options are KEY=VALUE, got ' + kv)
        hit = [i for i, l in enumerate(lines) if l.split('=')[0].strip() == k and not l.lstrip().startswith('#')]
        if hit:
            lines[hit[0]] = '%s = %s' % (k, v)
        else:
            lines.append('%s = %s' % (k, v))
    return chr(10).join(lines).encode()


def one_run(out, name, secs, clock, flags, eboot, shot, nframes=0, manifest=None, port=None, shot_frame=0):
    """Run once; returns the manifest path. The caller's Restore puts flags, port.txt and EBOOT back."""
    console.guard()
    if port is ABSENT:
        console.delete(PORT)
    elif port is not None:
        console.put(PORT, port)
    console.delete(console.USER + '/shot.bmp')
    if shot_frame:
        console.put(console.USER + '/shot', ('full@%d' % shot_frame).encode())
    for f in FLAGS:
        if f == 'ab' and 'ab' in flags:
            continue
        want = f in flags or (f == 'fixclock' and clock == 'fixed') or (f == 'det' and clock == 'det')
        have = console.get(console.USER + '/' + f) is not None
        if want and not have:
            console.put(console.USER + '/' + f, b'60' if f == 'det' else b'1')   # det: hash guest memory every 60 frames
        elif have and not want:
            console.delete(console.USER + '/' + f)
    if eboot is not None:
        console.put(console.APP + '/USRDIR/EBOOT.BIN', eboot)
    if nframes:
        console.put(console.USER + '/benchframes', str(nframes).encode())
    else:
        console.delete(console.USER + '/benchframes')
    console.delete(console.USER + '/frames.csv')
    console.delete(console.USER + '/nfs3.log')
    keys = console.SCRIPTS['race'] + ',70:206+%d' % secs
    console.put(console.USER + '/keys.txt', keys.encode())
    started = False
    for _ in range(2):
        console.http('/play.ps3' + console.APP)
        time.sleep(6)
        print('  launching NFS3 (pad: cross)')
        console.http('/pad.ps3?cross')
        t0 = time.time()
        for _ in range(20):
            time.sleep(1)
            if console.in_game():
                started = True
                break
        if started:
            break
    if not started:
        raise RuntimeError('the title did not start')
    try:
        deadline = t0 + 70 + secs + 45
        if shot:
            time.sleep(max(0.0, 70 + secs / 2 - (time.time() - t0)))
            os.environ['NFS3_FULLSHOT'] = '1'
            try:
                console.gameshot(os.path.join(out, name + '_full.bmp'))
            except SystemExit as e:
                print('  ' + str(e))
        while time.time() < deadline:                      # until the records are written (the autopilot's end)
            time.sleep(5)
            if console.get(console.USER + '/frames.csv') and (nframes or time.time() - t0 > 70 + secs + 3):
                break
            if not console.in_game():
                break
    finally:
        console.quit_own()
    if shot_frame:                                       # the frame-exact capture, taken during the run
        bmp = console.get(console.USER + '/shot.bmp')
        if bmp:
            open(os.path.join(out, '%s_frame%d.bmp' % (name, shot_frame)), 'wb').write(bmp)
        else:
            print('  no capture of race frame %d' % shot_frame)
        console.delete(console.USER + '/shot.bmp')
        console.delete(console.USER + '/shot')
    log = console.get(console.USER + '/nfs3.log') or b''
    frames = console.get(console.USER + '/frames.csv')
    logp = os.path.join(out, name + '.log')
    open(logp, 'wb').write(log)
    cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'bench_manifest.py'), '--platform', 'ps3', '--log', logp,
           '--label', name, '--scenario', 'single race, autopilot %d s, frames %s, clock %s, flags %s%s' % (secs, nframes or 'by time', clock, ','.join(sorted(flags)) or 'none', ', capture run (not timed)' if shot else ''),
           '--out', os.path.join(out, name + '.json')]
    if manifest:
        cmd += ['--build-manifest', manifest]
    if frames:
        fp = os.path.join(out, name + '_frames.csv')
        open(fp, 'wb').write(frames)
        cmd += ['--frames', fp]
    for tag, path in (('--config', CONFIG), ('--options', PORT)):
        d = console.get(path)
        if d is not None:
            p = os.path.join(out, name + ('_config.dat' if tag == '--config' else '_port.txt'))
            open(p, 'wb').write(d)
            cmd += [tag, p]
    r = subprocess.run(cmd, capture_output=True, text=True)
    print('  ' + r.stdout.strip().replace('\n', '\n  '))
    return os.path.join(out, name + '.json')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tag', required=True)
    ap.add_argument('--secs', type=int, default=60)
    ap.add_argument('--clock', choices=('fixed', 'free', 'det'), required=True)
    ap.add_argument('--runs', type=int, default=1, help='runs per side')
    ap.add_argument('--frames', type=int, default=0, help='measure exactly this many race frames (USER/benchframes; at most 16384)')
    ap.add_argument('--flags', default='', help='USER flag files for the runs (%s)' % ', '.join(FLAGS))
    ap.add_argument('--other-eboot', help='a second EBOOT.BIN to compare with the installed one (paired, alternating)')
    ap.add_argument('--other-label', default='B')
    ap.add_argument('--other-manifest', help="the second EBOOT's build_manifest.json")
    ap.add_argument('--label', default='A')
    ap.add_argument('--shots', action='store_true', help='one extra, untimed run per side with a full-size frame capture')
    ap.add_argument('--port', action='append', default=[], help='KEY=VALUE in USER/port.txt for these runs (restored after)')
    ap.add_argument('--other-port', action='append', default=[], help='KEY=VALUE for side B only (paired; with no --other-eboot, B is the same EBOOT)')
    ap.add_argument('--shot-frame', type=int, default=0, help='save race frame N, full size, in every timed run (needs --clock det)')
    a = ap.parse_args()
    flags = set(x for x in a.flags.split(',') if x)
    if flags - set(FLAGS):
        ap.error('unknown flags: %s' % ', '.join(sorted(flags - set(FLAGS))))
    out = os.path.join(ROOT, '_work', 'ps3', 'bench', a.tag)
    os.makedirs(out, exist_ok=True)
    console.guard()
    keep = Restore()
    for f in FLAGS:
        keep.note(console.USER + '/' + f)
    for p in (console.USER + '/benchframes', console.USER + '/keys.txt', console.USER + '/nfs3.log', console.USER + '/frames.csv', console.USER + '/shot', console.USER + '/shot.bmp'):
        keep.note(p)
    keep.note(PORT)
    base_port = keep.saved[PORT] or b''
    # what each side's runs set port.txt to: None leaves it alone; ABSENT removes it (side A of a pair
    # whose console had none, so an A run after a B run is as the console was)
    port_a = with_port(base_port, a.port) if a.port else (keep.saved[PORT] or ABSENT) if a.other_port else None
    port_b = with_port(with_port(base_port, a.port), a.other_port) if a.other_port else port_a
    if a.port or a.other_port:
        print('port.txt: %s: %s; %s: %s' % (a.label, ', '.join(a.port) or 'as on the console', a.other_label, ', '.join(a.port + a.other_port) or 'as on the console'))
    if a.shot_frame and a.clock != 'det':
        ap.error('--shot-frame needs --clock det (the same frames in every run)')
    other = None
    if a.other_eboot:
        keep.note(console.APP + '/USRDIR/EBOOT.BIN')
        other = open(a.other_eboot, 'rb').read()
        if keep.saved[console.APP + '/USRDIR/EBOOT.BIN'] is None:
            raise SystemExit('no EBOOT.BIN installed on the console')
    mine = keep.saved.get(console.APP + '/USRDIR/EBOOT.BIN')
    order = []
    for i in range(a.runs):                                 # A B B A A B B A ...
        paired = other is not None or bool(a.other_port)
        pair = [(a.label, mine if other else None), (a.other_label, other)] if paired else [(a.label, None)]
        order += pair if i % 2 == 0 else pair[::-1]
    results, failed = [], None
    try:
        for n, (label, eb) in enumerate(order):
            name = '%s_%02d' % (label, n + 1)
            print('run %d of %d: %s' % (n + 1, len(order), name))
            side_b = label == a.other_label and (other is not None or bool(a.other_port))
            results.append((label, one_run(out, name, a.secs, a.clock, flags, eb, False, a.frames,
                                           a.other_manifest if side_b and other else None,
                                           port_b if side_b else port_a, a.shot_frame)))
        if a.shots:
            for label, eb in ([(a.label, mine if other else None), (a.other_label, other)] if other else [(a.label, None)]):
                one_run(out, label + '_capture', min(a.secs, 30), a.clock, flags, eb, True)
    except (Exception, KeyboardInterrupt, SystemExit) as e:
        failed = '%s: %s' % (type(e).__name__, e)
    finally:
        try:
            if console.in_game():
                console.quit_own()
        except Exception:
            pass
        bad = keep.restore()
        print('console files restored' + (' EXCEPT ' + ', '.join(bad) if bad else ''))
    summary = {'tag': a.tag, 'clock': a.clock, 'secs': a.secs, 'flags': sorted(flags), 'port': a.port, 'other_port': a.other_port,
               'shot_frame': a.shot_frame, 'failed': failed, 'restore_problems': bad, 'runs': []}
    for label, path in results:
        if not os.path.exists(path):
            summary['runs'].append({'label': label, 'manifest': path, 'usable': False, 'problems': ['no manifest']})
            continue
        m = json.load(open(path))
        fr = m.get('frames', {})
        summary['runs'].append({'label': label, 'manifest': path, 'usable': m['usable'], 'problems': m['problems'], 'build': m['run']['build'],
                                'records': fr.get('records'), 'work_ms': fr.get('work_ms'), 'interval_ms': fr.get('interval_ms'),
                                'gpu_ms': fr.get('gpu_ms'), 'displayed_vblanks': fr.get('displayed_vblanks')})
    with open(os.path.join(out, 'summary.json'), 'w', newline='\n') as f:
        json.dump(summary, f, indent=1, sort_keys=True)
        f.write('\n')
    for r in summary['runs']:
        w, iv = r.get('work_ms') or {}, r.get('interval_ms') or {}
        print('%-10s %s work avg %s p95 %s p99 %s max %s | interval avg %s p99 %s | %s' % (
            r['label'], 'ok ' if r['usable'] else 'NOT USABLE', w.get('avg'), w.get('p95'), w.get('p99'), w.get('max'), iv.get('avg'), iv.get('p99'),
            '; '.join(r['problems'])))
    print('summary: ' + os.path.join(out, 'summary.json'))
    if failed:
        raise SystemExit('FAILED: ' + failed)


if __name__ == '__main__':
    main()
