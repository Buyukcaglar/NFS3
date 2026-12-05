"""Sum the sampling profiler's lines over a benchmark's race window.

  python -I tools/prof_summary.py LOG [--top 30]

The runtime's profiler (USER/prof on the consoles, --prof on PC) logs every 100 frames a `prof:` line
(self share of samples and calls per guest function) and a `prof incl:` line (inclusive share). This
adds them up from the autopilot's first race frame (`windows restart (autopilot: race)`) and turns
shares into milliseconds a frame with the `frames:` lines' work average of the same stretch. The
profiler slows the game, so the milliseconds describe the profiled run, not a normal one: use them to
rank, and measure any change without the profiler.
"""
import argparse
import collections
import re
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('log')
    ap.add_argument('--top', type=int, default=30)
    a = ap.parse_args()
    self_s, incl_s, calls = collections.Counter(), collections.Counter(), collections.Counter()
    samples = lines = 0
    work = []
    race = False
    for line in open(a.log, encoding='utf-8', errors='replace'):
        if 'windows restart (autopilot: race)' in line:
            race = True
            continue
        if not race:
            continue
        m = re.match(r'prof: (\d+) samples, \d+ guest calls;(.*)', line)
        if m:
            n = int(m.group(1))
            if not n:
                continue
            samples += n
            lines += 1
            for fn, pc, c in re.findall(r' ([0-9a-f]+):([\d.]+)%/(\d+)', m.group(2)):
                self_s[fn] += float(pc) / 100 * n
                calls[fn] += int(c)
            continue
        m = re.match(r'prof incl:(.*)', line)
        if m and lines:
            last_n = samples / lines
            for fn, pc in re.findall(r' ([0-9a-f]+):([\d.]+)%', m.group(1)):
                incl_s[fn] += float(pc) / 100 * last_n
            continue
        m = re.match(r'frames: \d+, work avg ([\d.]+)', line)
        if m:
            work.append(float(m.group(1)))
    if not samples:
        sys.exit('no profiler samples after the race start')
    ms = sum(work) / len(work) if work else 0.0
    frames = lines * 100
    print('%d profiler lines (%d frames), %d samples; work avg %.2f ms a frame (profiled run)' % (lines, frames, samples, ms))
    print('self:      share   ms/frame   calls/frame  function')
    for fn, s in self_s.most_common(a.top):
        print('  %8.1f%%  %8.2f  %11.0f  %s' % (100 * s / samples, ms * s / samples, calls[fn] / max(frames, 1), fn))
    print('inclusive (top lines only; shares of samples):')
    for fn, s in incl_s.most_common(a.top):
        print('  %8.1f%%  %8.2f  %s' % (100 * s / samples, ms * s / samples, fn))


if __name__ == '__main__':
    main()
