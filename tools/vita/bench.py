"""Unattended Vita race benchmark through vwagent (C:/Projects/VitaWorks/vwagent, host/vwa.py).

  python tools/vita/bench.py [--secs 120] [--ab | --nat-ab ADDR,...] [--worker] [--no-close] [--tag NAME]

Wakes and unlocks the console, (re)starts NFS300001, skips the intro and picks One Player > Single
Race > RACE (the saved single race: car, track, laps), waits until the game log shows the race mode,
lets the test autopilot (USER/keys.txt, code 0x206; it acts only in a race) drive for --secs, closes the game, fetches USER/nfs3.log to _work/vita/bench_<tag>.log and
prints a summary: frame time and GPU time per 100 race frames, split into the A/B halves with --ab
(USER/ab is created for the run and removed afterwards). Screenshots of each step go to
_work/vita/auto/. Console address: NFS3_VITA_IP (default as tools/vita/console.py).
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


def shot(a, name):
    try:
        a.screenshot_png(os.path.join(AUTO, name + '.png'))
    except Exception as e:
        print('  (no screenshot: %s)' % e)


def wait_log(a, pattern, timeout, poll=3.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if re.search(pattern, log_text(a)):
            return time.time() - t0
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
    ap.add_argument('--worker', action='store_true', help='draw on the driver worker thread (USER/worker for the run)')
    a_ = ap.parse_args()
    os.makedirs(AUTO, exist_ok=True)
    a = Agent(console.HOST)
    print(a.ping())
    keep = a.keepawake()
    a.keepawake(2)                       # the screen stays on: screenshots show the game
    try:
        run(a, a_)
    finally:
        a.release()
        a.keepawake(keep)


def run(a, a_):
    a.raw('screen on')
    time.sleep(1.5)
    if a.lock_screen_showing():
        a.unlock()
    if TITLE in a.running():
        a.close(TITLE)
    if a_.nat_ab:
        a.put(a_.nat_ab.encode(), console.DATA + '/USER/ab')
    elif a_.ab:
        a.put(b'1', console.DATA + '/USER/ab')
    elif a.exists(console.DATA + '/USER/ab'):
        a.rm(console.DATA + '/USER/ab')
    if a_.worker:
        a.put(b'1', console.DATA + '/USER/worker')
    elif a.exists(console.DATA + '/USER/worker'):
        a.rm(console.DATA + '/USER/worker')
    if a.exists(LOG):
        a.rm(LOG)                        # the waits below read the new run's log
    a.put(b'0:206+36000', console.DATA + '/USER/keys.txt')   # the autopilot, from the start (read once)
    if a_.prof:
        a.put(b'', console.DATA + '/USER/prof')                  # read once at start
    print(a.launch(TITLE))
    a.wait_foreground(TITLE, timeout=60)
    # the log is new once the game has started; the menus come in mode 1
    time.sleep(5)
    wait_log(a, r'setvideomode\(1', 90)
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
        if left > 0:
            shot(a, 'bench_drive_%d' % (a_.secs - left))
    shot(a, 'bench_end')
    if not a_.no_close:
        a.close(TITLE)
    if a_.ab or a_.nat_ab:
        a.rm(console.DATA + '/USER/ab')
    if a_.worker:
        a.rm(console.DATA + '/USER/worker')
    text = log_text(a)
    out = os.path.join(ROOT, '_work', 'vita', 'bench_%s.log' % a_.tag)
    open(out, 'w', encoding='utf-8').write(text)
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


if __name__ == '__main__':
    main()
