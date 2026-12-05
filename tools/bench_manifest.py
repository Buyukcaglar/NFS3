"""Benchmark manifest: what was run, on which build, with which settings, and what it measured.

  python -I tools/bench_manifest.py --platform ps3|vita|pc --log LOG [--frames FRAMES.CSV]
         [--config CONFIG.DAT] [--label TEXT] [--scenario TEXT] [--out FILE.json]

Joins the build manifest (tools/buildid.py, written by every build) with one run's log and, when
given, the raw per-frame records (USER/frames.csv, src/runtime/core.c). A run is usable as a
measurement only when `usable` is true; `problems` says why not:
  the log names a build (`build:` line) and it is the build the manifest describes;
  the x87 self-test passed and the log has no FATAL line;
  the quality line shows the requested settings in effect (no FALLBACK);
  the measured stretch started at the autopilot's first race frame (`windows restart`);
  no per-frame records were lost and the log has no `resource:` line (a dropped draw, a missing
  texture, a failed allocation).
Nothing is estimated: a figure that the log or the records do not contain is absent from the result.
Times in the result are milliseconds; `written_utc` and the records keep UTC.
"""
import argparse
import csv
import hashlib
import json
import os
import re
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
BUILD_MANIFEST = {'ps3': os.path.join(WORK, 'ps3', 'build_manifest.json'),
                  'vita': os.path.join(WORK, 'vita', 'build_manifest.json'),
                  'pc': os.path.join(WORK, 'build-pc', 'build_manifest.json')}


def sha(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for blk in iter(lambda: f.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()


def pct(sorted_vals, p):
    """Nearest-rank percentile of an ascending list."""
    if not sorted_vals:
        return None
    k = max(0, min(len(sorted_vals) - 1, (len(sorted_vals) * p + 99) // 100 - 1))
    return sorted_vals[k]


def stats(us):
    v = sorted(us)
    if not v:
        return None
    return {'n': len(v), 'avg': round(sum(v) / len(v) / 1000.0, 3), 'p50': pct(v, 50) / 1000.0, 'p95': pct(v, 95) / 1000.0,
            'p99': pct(v, 99) / 1000.0, 'max': v[-1] / 1000.0}


def read_log(path):
    out = {'build': None, 'guest': None, 'quality': [], 'switches': None, 'selftest': None, 'fatal': None, 'resource': [],
           'race_restart': None, 'windows': [], 'frame_times': [], 'gfx': [], 'records_line': None}
    race = False
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.rstrip('\n')
            if line.startswith('build: '):
                out['build'] = line[7:].strip()
            elif line.startswith('guest: '):
                out['guest'] = line[7:].strip()
            elif line.startswith('quality: '):
                out['quality'].append(line[9:].strip())
            elif line.startswith('switches: '):
                out['switches'] = line[10:].strip()
            elif line.startswith('x87 rounding self-test'):
                out['selftest'] = line.strip()
            elif line.startswith('resource: '):
                out['resource'].append(line.strip())
            elif line.startswith('FATAL') and not out['fatal']:
                out['fatal'] = line.strip()
            elif line.startswith('frames: windows restart'):
                race = 'autopilot: race' in line
                if race:
                    out['race_restart'] = line.strip()
                    out['windows'], out['frame_times'], out['gfx'] = [], [], []
            elif line.startswith('frames: ') and 'records written' in line:
                out['records_line'] = line.strip()
            elif race and line.startswith('frames: '):
                out['windows'].append(line.strip())
            elif race and line.startswith('frame times: '):
                out['frame_times'].append(line.strip())
            elif race and line.startswith('gfx: ') and ('frames presented' in line or 'RSX a frame' in line):
                out['gfx'].append(line.strip())
    return out


def read_frames(path):
    head, rows = None, []
    with open(path, newline='') as f:
        first = f.readline()
        if first.startswith('#'):
            head = first[1:].strip()
        else:
            f.seek(0)
        for r in csv.DictReader(f):
            rows.append({k: int(v) for k, v in r.items()})
    out = {'header': head, 'records': len(rows)}
    m = re.search(r'lost to the ring (\d+), display events lost (\d+)', head or '')
    if m:
        out['records_lost'], out['display_events_lost'] = int(m.group(1)), int(m.group(2))
    if not rows:
        return out
    ids = [r['id'] for r in rows]
    out['first_id'], out['last_id'] = ids[0], ids[-1]
    out['ids_consecutive'] = ids == list(range(ids[0], ids[0] + len(ids)))
    out['work_ms'] = stats([r['work_us'] for r in rows])
    out['present_ms'] = stats([r['present_us'] for r in rows])
    out['interval_ms'] = stats([r['work_us'] + r['present_us'] for r in rows])     # end of present to end of present
    out['blocked_ms'] = stats([r['wait_us'] for r in rows])
    out['submission_ms'] = stats([r['draw_us'] for r in rows])
    gpu = [r['gpu_us'] for r in rows if r['gpu_us']]
    if gpu:
        out['gpu_ms'] = stats(gpu)
    vb = [r['vblanks'] for r in rows if r['vblanks']]
    if vb:
        hist = {}
        for v in vb:
            hist[str(v if v < 5 else 5)] = hist.get(str(v if v < 5 else 5), 0) + 1
        out['displayed_vblanks'] = {'observed_frames': len(vb), 'histogram_1_2_3_4_5plus': hist,
                                    'average': round(sum(vb) / len(vb), 4)}
    over = lambda lim: sum(1 for r in rows if r['work_us'] + r['present_us'] > lim)
    out['intervals_over_16_7_ms'], out['intervals_over_33_4_ms'] = over(16683), over(33366)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--platform', required=True, choices=sorted(BUILD_MANIFEST))
    ap.add_argument('--log', required=True)
    ap.add_argument('--frames')
    ap.add_argument('--config', help="the console's config.dat as it was during the run")
    ap.add_argument('--options', help="the port's options file as it was during the run")
    ap.add_argument('--label', default='')
    ap.add_argument('--scenario', default='')
    ap.add_argument('--build-manifest', help='the build manifest of the build that ran (default: the platform build folder)')
    ap.add_argument('--out')
    a = ap.parse_args()
    res = {'platform': a.platform, 'label': a.label, 'scenario': a.scenario,
           'written_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
           'log': {'path': os.path.abspath(a.log), 'sha256': sha(a.log)}}
    problems = []
    log = read_log(a.log)
    res['run'] = log
    bm = a.build_manifest or BUILD_MANIFEST[a.platform]
    if os.path.exists(bm):
        build = json.load(open(bm))
        res['build'] = build
        if log['build'] and build.get('build_id') != log['build']:
            problems.append('the log is from build "%s", the build manifest describes "%s"' % (log['build'], build.get('build_id')))
        if build.get('git', {}).get('dirty'):
            res['note_dirty_build'] = 'built from uncommitted changes: reproducible only with the recorded diff hash'
    else:
        problems.append('no build manifest at ' + bm)
    if not log['build']:
        problems.append('the log has no build: line')
    if log['selftest'] is None or 'FAILED' in log['selftest']:
        problems.append('x87 self-test: %s' % log['selftest'])
    if log['fatal']:
        problems.append(log['fatal'])
    if log['resource']:
        problems.append('work was dropped or memory ran out: ' + log['resource'][-1])
    if not log['quality']:
        problems.append('the log has no quality: line')
    if any('FALLBACK' in q for q in log['quality']):
        problems.append('a requested quality setting was not in effect')
    if log['switches'] and 'det 1' in log['switches']:
        problems.append('deterministic mode: the times are virtual (a capture run, not a measurement)')
    if not log['race_restart']:
        problems.append('no race-aligned measurement window (autopilot restart line missing)')
    for name, path in (('config_dat', a.config), ('options', a.options)):
        if path:
            res[name] = {'sha256': sha(path), 'bytes': os.path.getsize(path)}
    if a.frames:
        fr = read_frames(a.frames)
        res['frames'] = fr
        res['frames_file'] = {'path': os.path.abspath(a.frames), 'sha256': sha(a.frames)}
        if fr.get('records_lost'):
            problems.append('%d frame records were lost to the ring' % fr['records_lost'])
        if fr.get('records') and not fr.get('ids_consecutive'):
            problems.append('frame ids are not consecutive')
    res['problems'] = problems
    res['usable'] = not problems
    text = json.dumps(res, indent=1, sort_keys=True) + '\n'
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, 'w', newline='\n') as f:
            f.write(text)
    summary = {k: res['frames'].get(k) for k in ('records', 'work_ms', 'interval_ms', 'gpu_ms', 'displayed_vblanks')} if a.frames else {}
    print(json.dumps({'usable': res['usable'], 'problems': problems, 'build': log['build'], 'summary': summary}, indent=1))
    sys.exit(0 if res['usable'] else 1)


if __name__ == '__main__':
    main()
