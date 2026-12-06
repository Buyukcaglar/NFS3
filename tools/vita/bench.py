"""Unattended Vita race benchmark through vwagent (C:/Projects/VitaWorks/vwagent, host/vwa.py).

  python -I tools/vita/bench.py --clock fixed|free [--secs 120] [--frames N] [--ab | --nat-ab ADDR,...]
         [--worker | --no-worker] [--split] [--parsound] [--gpuprobe] [--no-shots] [--no-close] [--tag NAME]

Wakes and unlocks the console, (re)starts NFS300001, skips the intro and picks One Player > Single
Race > RACE (the saved single race: car, track, laps), waits until the game log shows the race mode,
lets the test autopilot (USER/keys.txt, code 0x206; it acts only in a race) drive for --secs, closes the game, fetches USER/nfs3.log to _work/vita/bench_<tag>.log and
prints a summary: frame time and GPU time per 100 race frames, split into the A/B halves with --ab
(USER/ab is created for the run and removed afterwards). Screenshots of each step go to
_work/vita/auto/. Console address: NFS3_VITA_IP (default as tools/vita/console.py).

Explicit and reversible: --clock says whether the frame-locked clock is used (`fixed`: USER/fixclock,
identical frames in every run, for comparing builds; `free`: the real clock, the only kind that counts
for frame-rate acceptance). --frames N ends the measurement after exactly N race frames (USER/benchframes).
Every flag file the run touches (ab, worker, fixclock, gpuprobe, benchframes, prof, keys.txt) is saved
first and put back afterwards, also when the run fails. The raw per-frame records (USER/frames.csv) and
the game's config.dat and port.txt as they were are fetched, frames.csv is removed from the console, and
tools/bench_manifest.py writes _work/vita/bench_<tag>.json. Screenshots cost frame time on the console:
--no-shots leaves them out of a timed run.
Before running: ask the NFSSE and NFSHP2 sessions for the console (it is shared).
"""
import argparse
import os
import re
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.join(ROOT, 'tools', 'vita'))
sys.path.insert(0, os.environ.get('VWAGENT_HOST_DIR', 'C:/Projects/VitaWorks/vwagent/host'))
import console  # noqa: E402
from vwa import Agent  # noqa: E402

TITLE = 'NFS300001'
LOG = console.DATA + '/USER/nfs3.log'
AUTO = os.path.join(ROOT, '_work', 'vita', 'auto')


def log_text(a):
    try:
        return a.get(LOG).decode('utf-8', 'replace')
    except Exception:
        return ''


SHOTS = True


def shot(a, name):
    if not SHOTS:
        return
    try:
        a.screenshot_png(os.path.join(AUTO, name + '.png'))
    except Exception as e:
        print('  (no screenshot: %s)' % e)


HANG_SECS = 90     # the game logs every 100 frames: a log that has not grown for this long is a hung game


def wait_log(a, pattern, timeout, poll=3.0):
    t0 = time.time()
    size, grown = -1, time.time()
    while time.time() - t0 < timeout:
        text = log_text(a)
        if re.search(pattern, text):
            return time.time() - t0
        if len(text) != size:
            size, grown = len(text), time.time()
        elif time.time() - grown > HANG_SECS:
            tail = text.splitlines()[-3:]
            raise SystemExit('HUNG: the game log has not grown for %d s (waiting for %r); last lines:\n  %s'
                             % (HANG_SECS, pattern, '\n  '.join(tail)))
        time.sleep(poll)
    raise SystemExit('timed out waiting for %r in the game log' % pattern)


def summary(text):
    """per 100-frame line in the race: (ab, frame ms, gpu ms, cpu-busy main ms)"""
    rows, ab, race = [], None, False
    busy = None
    for line in text.splitlines():
        if 'setvideomode(2' in line:
            race = True
        elif 'setvideomode(1' in line:
            race = False
        m = re.search(r'A/B: (OLD|NEW)', line)
        if m:
            ab = m.group(1)
        m = re.search(r'sched: busy 0:(\d+)ms', line)
        if m and rows:
            rows[-1][3] = int(m.group(1)) / 100.0
        m = re.search(r'last 100 in (\d+) ms.*GPU ([\d.]+) ms', line)
        if m and race:
            rows.append([ab, int(m.group(1)) / 100.0, float(m.group(2)), busy])
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--secs', type=int, default=120, help='seconds of driving')
    ap.add_argument('--ab', action='store_true', help='A/B run: USER/ab during the run')
    ap.add_argument('--nat-ab', help='native A/B: these native addresses (hex, comma-separated) step aside every other 30 frames')
    ap.add_argument('--no-close', action='store_true')
    ap.add_argument('--tag', default=time.strftime('%Y%m%d_%H%M%S'))
    ap.add_argument('--prof', action='store_true', help='run with the sampling profiler (USER/prof; slows the game)')
    ap.add_argument('--worker', action='store_true', help='draw on the driver worker thread (USER/worker 1 for the run; the Vita default since 2026-12-04)')
    ap.add_argument('--wake', type=int, help="the worker's wake threshold in queue words (USER/wake for the run; default 8192)")
    ap.add_argument('--split', action='store_true', help='split native loops over two cores (USER/split for the run; native.c; off by default)')
    ap.add_argument('--parsound', action='store_true', help="the game's sound mixer beside the game thread (USER/parsound for the run; sched.c; off by default)")
    ap.add_argument('--no-worker', action='store_true', help='draw on the game thread (USER/worker 0 for the run), to compare with the worker')
    ap.add_argument('--clock', choices=('fixed', 'free', 'det'), required=True)
    ap.add_argument('--shot-frame', type=int, default=0, help='save race frame N (USER/shot race@N); with --clock det the same frame in every run')
    ap.add_argument('--ab-new', action='store_true', help="the graphics A/B's NEW half for the whole run (USER/ab: new), for captures")
    ap.add_argument('--frames', type=int, default=0, help='measure exactly this many race frames (at most 16384)')
    ap.add_argument('--gpuprobe', action='store_true', help='the polling GPU probe (USER/gpuprobe) for the run')
    ap.add_argument('--fpsys', action='store_true', help="keep the system's VFP mode (flush-to-zero, default NaN; USER/fpsys), to measure the exact mode's cost")
    ap.add_argument('--no-draw-time', action='store_true', help='leave out the per-draw clock reads (USER/nodrawtime), to measure their cost')
    ap.add_argument('--no-shots', action='store_true', help='no screenshots during the run')
    a_ = ap.parse_args()
    if a_.clock == 'det' and not a_.shot_frame:
        ap.error('--clock det is for captures: give --shot-frame')
    global SHOTS
    SHOTS = not a_.no_shots
    os.makedirs(AUTO, exist_ok=True)
    a = Agent(console.HOST)
    print(a.ping())
    lease = a.screen_on_lease()          # the screen stays on (renewed lease, shared console): screenshots show the game
    lease.__enter__()
    U = console.DATA + '/USER/'
    saved = {}
    for name in ('ab', 'worker', 'split', 'parsound', 'nosplit', 'wake', 'fixclock', 'det', 'shot', 'gpuprobe', 'nodrawtime', 'fpsys', 'benchframes', 'prof', 'keys.txt', 'frames.csv'):
        saved[name] = a.get(U + name) if a.exists(U + name) else None
    try:
        run(a, a_)
    finally:
        bad = []
        try:
            if not a_.no_close and TITLE in a.running():
                close_title(a)
        except Exception as e:
            bad.append('close (%s)' % type(e).__name__)
        for name, data in saved.items():
            try:
                if data is None:
                    if a.exists(U + name):
                        a.rm(U + name)
                else:
                    a.put(data, U + name)
            except Exception as e:
                bad.append('%s (%s)' % (name, type(e).__name__))
        print('console files restored' + (' EXCEPT ' + ', '.join(bad) if bad else ''))
        a.release()
        lease.__exit__(None, None, None)


def close_title(a):
    """a.close(TITLE), also with vwagent 0.4.0, whose close() raises CompletionTimeout when it cannot
    confirm the app ended (0.3.0 returned silently): then the title must be gone from running()."""
    try:
        a.close(TITLE)
    except Exception as e:
        if type(e).__name__ != 'CompletionTimeout':
            raise
        time.sleep(3)
        if TITLE in a.running():
            raise


def launch_title(a):
    """a.launch(TITLE); a CompletionTimeout (vwagent 0.4.0) is left to wait_foreground to settle."""
    try:
        return a.launch(TITLE)
    except Exception as e:
        if type(e).__name__ != 'CompletionTimeout':
            raise
        return 'launch not confirmed by the agent (CompletionTimeout); waiting for the title'


def run(a, a_):
    a.raw('screen on')
    time.sleep(1.5)
    if a.lock_screen_showing():
        a.unlock()
    if TITLE in a.running():
        close_title(a)
    if a_.nat_ab:
        a.put(a_.nat_ab.encode(), console.DATA + '/USER/ab')
    elif a_.ab or a_.ab_new:
        a.put(b'new' if a_.ab_new else b'1', console.DATA + '/USER/ab')
    elif a.exists(console.DATA + '/USER/ab'):
        a.rm(console.DATA + '/USER/ab')
    if a_.wake:
        a.put(str(a_.wake).encode(), console.DATA + '/USER/wake')
    elif a.exists(console.DATA + '/USER/wake'):
        a.rm(console.DATA + '/USER/wake')
    if a.exists(console.DATA + '/USER/nosplit'):   # the old switch (on by default then)
        a.rm(console.DATA + '/USER/nosplit')
    if a_.split:
        a.put(b'1', console.DATA + '/USER/split')
    elif a.exists(console.DATA + '/USER/split'):
        a.rm(console.DATA + '/USER/split')
    if a_.parsound:
        a.put(b'1', console.DATA + '/USER/parsound')
    elif a.exists(console.DATA + '/USER/parsound'):
        a.rm(console.DATA + '/USER/parsound')
    if a_.worker or a_.no_worker:   # the build's default (worker on since 2026-12-04) when neither
        a.put(b'0' if a_.no_worker else b'1', console.DATA + '/USER/worker')
    elif a.exists(console.DATA + '/USER/worker'):
        a.rm(console.DATA + '/USER/worker')
    for name, want, data in (('fixclock', a_.clock == 'fixed', b'1'), ('gpuprobe', a_.gpuprobe, b'1'), ('nodrawtime', a_.no_draw_time, b'1'),
                             ('fpsys', a_.fpsys, b'1'), ('det', a_.clock == 'det', b'60'),
                             ('shot', a_.shot_frame > 0, ('race@%d' % a_.shot_frame).encode()),
                             ('benchframes', a_.frames > 0, str(a_.frames).encode())):
        if want:
            a.put(data, console.DATA + '/USER/' + name)
        elif a.exists(console.DATA + '/USER/' + name):
            a.rm(console.DATA + '/USER/' + name)
    if a.exists(console.DATA + '/USER/frames.csv'):
        a.rm(console.DATA + '/USER/frames.csv')
    if a.exists(LOG):
        a.rm(LOG)                        # the waits below read the new run's log
    if a_.clock == 'det':
        # det mode ignores the pad: the menus by key script, on the virtual clock (as tools/ps3/console.py's)
        race = ','.join(['10:01', '32:1c', '36:1c', '40:1c'] + ['%d:d0' % t for t in range(44, 54)] + ['56:1c'])
        a.put((race + ',70:206+36000').encode(), console.DATA + '/USER/keys.txt')
    else:
        a.put(b'0:206+36000', console.DATA + '/USER/keys.txt')   # the autopilot, from the start (read once)
    if a_.prof:
        a.put(b'', console.DATA + '/USER/prof')                  # read once at start
    print(launch_title(a))
    a.wait_foreground(TITLE, timeout=60)
    # the log is new once the game has started; the menus come in mode 1
    time.sleep(5)
    wait_log(a, r'setvideomode\(1', 90)
    if a_.clock == 'det':
        t = wait_log(a, r'race frame %d captured' % a_.shot_frame, 1500, poll=10.0)
        print('race frame %d captured after %.0f s' % (a_.shot_frame, t))
        close_title(a)
        rp = console.DATA + '/USER/shot_race%d.bmp' % a_.shot_frame
        lp = os.path.join(ROOT, '_work', 'vita', 'bench_%s_race%d.bmp' % (a_.tag, a_.shot_frame))
        open(lp, 'wb').write(a.get(rp))
        a.rm(rp)
        text = log_text(a)
        open(lp[:-4] + '.log', 'w', encoding='utf-8').write(text)
        print('saved', lp)
        return
    time.sleep(8)
    steps = [('circle', 6, 'skip intro'), ('cross', 4, 'One Player'), ('cross', 5, 'Single Race')]
    for b, w, what in steps:
        a.press(b, 150)
        time.sleep(w)
        shot(a, 'bench_' + what.replace(' ', '_'))
    for _ in range(10):
        a.press('down', 150)
        time.sleep(0.8)
    shot(a, 'bench_race_button')
    a.press('cross', 150)
    t = wait_log(a, r'setvideomode\(2', 120)
    print('race mode after %.0f s' % t)
    time.sleep(10)                       # the countdown
    shot(a, 'bench_start')
    left = a_.secs
    while left > 0:
        n = min(left, 30)
        time.sleep(n)
        left -= n
        if a_.frames and a.exists(console.DATA + '/USER/frames.csv'):
            break                        # the frame count is in
        if left > 0:
            shot(a, 'bench_drive_%d' % (a_.secs - left))
    shot(a, 'bench_end')
    if not a_.no_close:
        close_title(a)
    text = log_text(a)
    out = os.path.join(ROOT, '_work', 'vita', 'bench_%s.log' % a_.tag)
    open(out, 'w', encoding='utf-8').write(text)
    cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'bench_manifest.py'), '--platform', 'vita', '--log', out, '--label', a_.tag,
           '--scenario', 'single race, autopilot, clock %s, frames %s, secs %d, ab %s, worker %s, split %s, parsound %s, wake %s, gpuprobe %s, screenshots %s'
           % (a_.clock, a_.frames or 'by time', a_.secs, a_.nat_ab or a_.ab, 'off' if a_.no_worker else 'on' if a_.worker else 'default', 'on' if a_.split else 'off', 'on' if a_.parsound else 'off', a_.wake or 'default', a_.gpuprobe, SHOTS),
           '--out', out[:-4] + '.json']
    for name, flag in (('frames.csv', '--frames'), ('fedata/config/config.dat', '--config'), ('port.txt', '--options')):
        rp = console.DATA + '/USER/' + name
        if a.exists(rp):
            lp = out[:-4] + '_' + os.path.basename(name)
            open(lp, 'wb').write(a.get(rp))
            cmd += [flag, lp]
    import subprocess
    print(subprocess.run(cmd, capture_output=True, text=True).stdout)
    for line in text.splitlines():
        if line.startswith('native A/B'):
            print('  ' + line)
    rows = summary(text)
    print('log: %s; %d race lines (per 100 frames: frame ms, GPU ms, main thread busy ms)' % (out, len(rows)))
    groups = {}
    for ab, fr, gpu, busy in rows[1:]:  # the first race line holds the load
        print('  %-4s frame %5.1f  gpu %4.1f  busy %s' % (ab or '', fr, gpu, '%.1f' % busy if busy else '-'))
        groups.setdefault(ab or 'all', []).append((fr, gpu, busy or 0))
    for k, v in groups.items():
        n = len(v)
        print('%s: %d lines, frame avg %.1f ms, GPU avg %.1f ms, main busy avg %.1f ms'
              % (k, n, sum(x[0] for x in v) / n, sum(x[1] for x in v) / n, sum(x[2] for x in v) / n))
        if k == 'all' and n >= 10:   # with --clock fixed the first 10 lines are the same stretch of the race in every
            w = v[:10]                # run (a run by time has more lines when it is faster): compare builds on these
            print('%s first 10: frame avg %.2f ms, GPU avg %.2f ms, main busy avg %.2f ms (the same race windows in every run)'
                  % (k, sum(x[0] for x in w) / 10, sum(x[1] for x in w) / 10, sum(x[2] for x in w) / 10))


if __name__ == '__main__':
    main()
