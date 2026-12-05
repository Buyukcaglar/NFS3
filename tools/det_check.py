"""Deterministic-mode check of the PC build (NFS3_DET=1, see src/runtime/core.c).

Runs the benchmark key script in deterministic mode and compares each presented frame with a saved
reference. A change that translates and draws correctly leaves every value unchanged; the first
differing frame narrows down where it went wrong.

  python -I tools/det_check.py --save NAME        run and save the guest-memory hashes as reference NAME
  python -I tools/det_check.py --ref NAME         run and compare with reference NAME
  options: --frames N (default 6000), --exe PATH, --keys SCRIPT (default: the PS3 tool's 'bench'),
           --save-cmd NAME / --save-nat NAME      save the command / native-effect streams (below)
           --natlog                               NFS3_NATLOG=1 for the run

Four streams per frame, each with its own reference file in _work/bench:
  ref_NAME.txt       guest memory without the thread stacks, and the virtual time
  ref_NAME_cmd.txt   the renderer commands in order (src/thrash/gfxcap.c): state, vertices, texels
  ref_NAME_nat.txt   the native routines' register, x87 and stack-pointer effects (--natlog; native.c)
  ref_NAME_aud.txt   the mixed sound the game hands to the device, every sample in order (eacsnd.c)
--ref compares every stream whose reference exists and says which it compared (the native-effect
stream only with --natlog; --nat-ref NAME compares it with another reference, --cmd-ref NAME the
renderer commands: the driver worker sends texture creation before a pending draw that the direct path
sends after it, so worker runs compare their commands with a worker reference). The natives as they
are and the lifted bodies give the same native-effect stream (ref_liftq_nat.txt): it compares only
the registers each caller reads back (native.c, natlog_live), so one reference serves both. Saving a reference never
happens as a side effect of a comparison: a mismatch is investigated, not accepted by re-saving.

A run passes only when all of this holds:
  the program exited with status 0;
  the log has the completion marker for exactly the frames asked for;
  the frames are numbered 1..N in order, none missing or repeated;
  the x87 rounding self-test passed and the log has no FATAL line;
  the reference covers every one of those frames, and every frame matches.

Natives (src/runtime/native.c) are checked against the lifted code itself: --env NFS3_NATIVE_OFF=1
turns all of them off, a list of hex addresses only those. The reference for every change is the
lifted code plus the quad native 0x4c12e0, whose clip shortcut changes memory on purpose (PS3, PC):
  python -I tools/det_check.py --save liftq --env NFS3_NATIVE_OFF=<every native but 4c12e0>
Logs and references live in _work/bench (never shared: game data).
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
BENCH = os.path.join(WORK, 'bench')
sys.path.insert(0, os.path.join(ROOT, 'tools', 'ps3'))

FRAME = re.compile(r'^det: frame (\d+) t (\S+) s hash ([0-9a-f]{16})(?: cmd ([0-9a-f]{16}) n (\d+))?(?: nat ([0-9a-f]{16}) n (\d+))?(?: aud ([0-9a-f]{16}) n (\d+))?\s*$')


def parse(log):
    """(frames, facts): frames = [(number, time, memory hash, cmd or None, nat or None)]"""
    frames, facts = [], {'done': None, 'fatal': None, 'selftest': None, 'build': None, 'bad_lines': 0}
    with open(log, encoding='utf-8', errors='replace') as f:
        for line in f:
            if line.startswith('det: frame '):
                m = FRAME.match(line)
                if not m:
                    facts['bad_lines'] += 1
                    continue
                frames.append((int(m.group(1)), m.group(2), m.group(3),
                               '%s %s' % (m.group(4), m.group(5)) if m.group(4) else None,
                               '%s %s' % (m.group(6), m.group(7)) if m.group(6) else None,
                               '%s %s' % (m.group(8), m.group(9)) if m.group(8) else None))
            elif line.startswith('det: ') and line.rstrip().endswith('frames, done'):
                facts['done'] = int(line.split()[1])
            elif line.startswith('FATAL') and not facts['fatal']:
                facts['fatal'] = line.strip()
            elif line.startswith('x87 rounding self-test'):
                facts['selftest'] = line.strip()
            elif line.startswith('build: '):
                facts['build'] = line[7:].strip()
    return frames, facts


def read_ref(path):
    out = {}
    with open(path) as f:
        for line in f:
            p = line.split()
            if p:
                out[int(p[0])] = ' '.join(p[1:])
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--save')
    ap.add_argument('--save-cmd', help='save the renderer-command stream as reference NAME (ref_NAME_cmd.txt)')
    ap.add_argument('--save-nat', help='save the native-effect stream as reference NAME (ref_NAME_nat.txt); implies --natlog')
    ap.add_argument('--save-aud', help='save the sound stream as reference NAME (ref_NAME_aud.txt)')
    ap.add_argument('--ref')
    ap.add_argument('--nat-ref', help='compare the native-effect stream with reference NAME instead of the --ref name (implies --natlog)')
    ap.add_argument('--cmd-ref', help='compare the renderer-command stream with reference NAME instead of the --ref name')
    ap.add_argument('--natlog', action='store_true', help='run with NFS3_NATLOG=1 (native-effect stream)')
    ap.add_argument('--frames', type=int, default=6000)
    ap.add_argument('--exe', default=os.path.join(WORK, 'build-pc', 'nfs3.exe'))
    ap.add_argument('--keys')
    ap.add_argument('--game', default=os.path.join(WORK, 'game'), help='game folder (default _work/game)')
    ap.add_argument('--tag', default='run')
    ap.add_argument('--env', action='append', default=[], help='extra NAME=VALUE for the run')
    a = ap.parse_args()
    if not (a.save or a.ref or a.save_cmd or a.save_nat or a.save_aud):
        ap.error('give --save NAME, --save-cmd NAME, --save-nat NAME or --ref NAME')
    if a.keys is None:
        import console
        a.keys = console.SCRIPTS['bench']
    os.makedirs(BENCH, exist_ok=True)
    user = os.path.join(BENCH, 'user_' + a.tag)
    shutil.rmtree(user, ignore_errors=True)
    log = os.path.join(BENCH, 'det_%s.log' % a.tag)
    env = dict(os.environ, NFS3_KEYS=a.keys, NFS3_DET='1', NFS3_DET_FRAMES=str(a.frames))
    env['PATH'] = r'C:\msys64\ucrt64\bin;' + env.get('PATH', '')
    if a.natlog or a.save_nat or a.nat_ref:
        env['NFS3_NATLOG'] = '1'
    for kv in a.env:
        k, v = kv.split('=', 1)
        env[k] = v
    with open(log, 'w') as f:
        r = subprocess.run([a.exe, '--user', user, a.game], env=env, stdout=f, stderr=subprocess.STDOUT,
                           timeout=3600)
    got, facts = parse(log)
    print('%d frames hashed (exit %d), log %s' % (len(got), r.returncode, log))
    if facts['build']:
        print('build: ' + facts['build'])
    errors = []
    if r.returncode != 0:
        errors.append('the program exited with status %d' % r.returncode)
    if facts['fatal']:
        errors.append('the log has: ' + facts['fatal'])
    if facts['bad_lines']:
        errors.append('%d frame lines could not be read' % facts['bad_lines'])
    if facts['done'] != a.frames:
        errors.append('no completion marker for %d frames (marker: %s)' % (a.frames, facts['done']))
    if [g[0] for g in got] != list(range(1, a.frames + 1)):
        seq = [g[0] for g in got]
        bad = next((i for i, n in enumerate(seq) if n != i + 1), len(seq))
        errors.append('frames are not 1..%d in order: %d lines, first break at line %d' % (a.frames, len(seq), bad + 1))
    if facts['selftest'] is None:
        errors.append('no x87 rounding self-test line in the log')
    elif 'FAILED' in facts['selftest']:
        errors.append(facts['selftest'])
    streams = {'': 2, '_cmd': 3, '_nat': 4, '_aud': 5}
    names = {'': 'guest memory', '_cmd': 'renderer commands', '_nat': 'native effects', '_aud': 'sound'}
    for suffix, name in (('', a.save), ('_cmd', a.save_cmd), ('_nat', a.save_nat), ('_aud', a.save_aud)):
        if not name:
            continue
        col = streams[suffix]
        if errors or any(g[col] is None for g in got):
            errors.append('reference %s%s not saved: the run is incomplete or has no %s stream' % (name, suffix, names[suffix]))
            continue
        with open(os.path.join(BENCH, 'ref_%s%s.txt' % (name, suffix)), 'w', newline='\n') as f:
            for g in got:
                f.write('%d %s%s\n' % (g[0], (g[1] + ' ') if not suffix else '', g[col]))
        print('saved %s reference %s (%d frames)' % (names[suffix], name, len(got)))
    compared = []
    if a.ref:
        for suffix, col in streams.items():
            name = a.nat_ref if suffix == '_nat' and a.nat_ref else a.cmd_ref if suffix == '_cmd' and a.cmd_ref else a.ref
            path = os.path.join(BENCH, 'ref_%s%s.txt' % (name, suffix))
            if not os.path.exists(path):
                if not suffix:
                    errors.append('reference %s not found' % path)
                continue
            if suffix == '_nat' and not (a.natlog or a.save_nat or a.nat_ref):
                continue
            ref = read_ref(path)
            if len(ref) < a.frames or any(n not in ref for n in range(1, a.frames + 1)):
                errors.append('%s reference %s covers %d frames, the run asks for %d' % (names[suffix], a.ref, len(ref), a.frames))
                continue
            miss = None
            for g in got:
                have = g[col] if suffix else '%s %s' % (g[1], g[2])
                if have is None:
                    miss = 'frame %d has no %s stream (the program was built without it?)' % (g[0], names[suffix])
                    break
                if g[0] in ref and have != ref[g[0]]:
                    miss = 'MISMATCH in %s at frame %d (t %s s): got %s, reference %s' % (names[suffix], g[0], g[1], have, ref[g[0]])
                    break
            if miss:
                errors.append(miss)
            else:
                compared.append(names[suffix])
    result = {'tag': a.tag, 'frames_requested': a.frames, 'frames_hashed': len(got), 'exit_status': r.returncode,
              'build': facts['build'], 'selftest': facts['selftest'], 'reference': a.ref, 'streams_compared': compared,
              'errors': errors, 'log_sha256': hashlib.sha256(open(log, 'rb').read()).hexdigest(),
              'env': {k: v for k, v in env.items() if k.startswith('NFS3_')}}
    with open(os.path.join(BENCH, 'det_%s.json' % a.tag), 'w', newline='\n') as f:
        json.dump(result, f, indent=1, sort_keys=True)
        f.write('\n')
    if errors:
        for e in errors:
            print('FAIL: ' + e)
        sys.exit(1)
    if a.ref:
        print('identical to reference %s over %d frames: %s' % (a.ref, a.frames, ', '.join(compared)))


if __name__ == '__main__':
    main()
