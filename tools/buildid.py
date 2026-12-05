"""Build identity for every platform build (audit work package T0.1 / finding B1).

Three things, shared by tools/ps3/build_ps3.py, tools/vita/build_vita.py and the PC CMake build:

1. Object signatures. An object is reused only when the signature stored beside it (<obj>.sig) matches:
   the compiler's identity, every flag, the source's content and the content of every header it could
   include. File times are not consulted, so a flag, compiler or header change always rebuilds, and a
   touched but unchanged file does not.
2. A build id compiled into the program (build_id.c -> nfs3_build_id) and logged at start as "build: ...".
   A benchmark log therefore names the exact build that produced it.
3. A manifest (build_manifest.json beside the outputs): commit and dirty state, guest executable and
   generated-code hashes, lifter options, compiler and linker versions and flags, shader binaries,
   output hashes. tools/bench_manifest.py joins it with a run's log.

  python -I tools/buildid.py --c-file OUT --platform pc [--flags "..."]   (CMake calls this)
"""
import argparse
import hashlib
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
LIFT_ENV = ('NFS3_LIFT_X87FN', 'NFS3_LIFT_FQ', 'NFS3_LIFT_SLOTS', 'NFS3_LIFT_FWD')


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


_file_cache = {}


def sha_file(path):
    """sha256 of a file's content; cached per (path, size, mtime) within one run."""
    st = os.stat(path)
    key = (path, st.st_size, st.st_mtime_ns)
    if key not in _file_cache:
        h = hashlib.sha256()
        with open(path, 'rb') as f:
            for blk in iter(lambda: f.read(1 << 20), b''):
                h.update(blk)
        _file_cache[key] = h.hexdigest()
    return _file_cache[key]


def sha_files(paths, base=None):
    """One hash over a set of files: their names (relative to base when given) and contents, sorted."""
    h = hashlib.sha256()
    for p in sorted(paths):
        name = os.path.relpath(p, base) if base else os.path.basename(p)
        h.update(name.replace(os.sep, '/').encode() + b'\0' + sha_file(p).encode() + b'\n')
    return h.hexdigest()


def git_state(root=ROOT):
    """(commit, dirty, sha256 of the diff against HEAD plus untracked source files)"""
    def git(*a):
        try:
            r = subprocess.run(['git', '-C', root] + list(a), capture_output=True)
            return r.stdout if r.returncode == 0 else None
        except OSError:
            return None
    commit = git('rev-parse', 'HEAD')
    if commit is None:
        return 'unknown', True, ''
    commit = commit.decode().strip()
    diff = git('diff', 'HEAD', '--', 'src', 'tools', 'CMakeLists.txt') or b''
    untracked = git('ls-files', '--others', '--exclude-standard', '--', 'src', 'tools') or b''
    h = hashlib.sha256(diff)
    for name in sorted(untracked.decode().split('\n')):
        if name and os.path.isfile(os.path.join(root, name)):
            h.update(name.encode() + b'\0' + sha_file(os.path.join(root, name)).encode())
    dirty = bool(diff.strip() or untracked.strip())
    return commit, dirty, h.hexdigest() if dirty else ''


def tool_version(cmd, env=None):
    """First line of `<tool> --version` (empty when it does not answer)."""
    try:
        r = subprocess.run([str(c) for c in cmd] + ['--version'], capture_output=True, text=True, env=env)
        return (r.stdout or r.stderr).strip().split('\n')[0].strip()
    except OSError:
        return ''


def compiler_id(path, env=None):
    """A compiler's identity: version line, target and the driver's own content."""
    ver = tool_version([path], env)
    try:
        machine = subprocess.run([str(path), '-dumpmachine'], capture_output=True, text=True, env=env).stdout.strip()
    except OSError:
        machine = ''
    return {'path': str(path), 'version': ver, 'machine': machine,
            'sha256': sha_file(path) if os.path.isfile(path) else ''}


class Objects:
    """Decides which objects must be compiled and records what the others were built from."""

    def __init__(self, comp, headers_sha):
        self.base = (comp['version'] + '\0' + comp['machine'] + '\0' + comp['sha256'] + '\0' + headers_sha).encode()

    def signature(self, src, flags):
        h = hashlib.sha256(self.base)
        h.update('\0'.join(str(f) for f in flags).encode() + b'\0' + sha_file(src).encode())
        return h.hexdigest()

    @staticmethod
    def current(obj, sig):
        try:
            return os.path.exists(obj) and open(obj + '.sig').read().strip() == sig
        except OSError:
            return False

    @staticmethod
    def stale(obj):
        """Before compiling: drop the old signature, so an interrupted build cannot leave a new object
        with an old signature or the reverse."""
        try:
            os.remove(obj + '.sig')
        except OSError:
            pass

    @staticmethod
    def done(obj, sig):
        with open(obj + '.sig', 'w') as f:
            f.write(sig + '\n')


def lifter_identity():
    """What made _work/gen: the manifest lift.py writes there, else what can still be told."""
    gen = os.path.join(WORK, 'gen')
    out = {}
    man = os.path.join(gen, 'nfs3_lift_manifest.json')
    if os.path.exists(man):
        out = json.load(open(man))
    srcs = [os.path.join(gen, f) for f in os.listdir(gen) if f.startswith('nfs3_') and f.endswith(('.c', '.h'))] if os.path.isdir(gen) else []
    out['generated_sha256'] = sha_files(srcs)
    out['generated_files'] = len(srcs)
    lifter = [os.path.join(ROOT, 'tools', 'lifter', f) for f in os.listdir(os.path.join(ROOT, 'tools', 'lifter')) if f.endswith('.py')]
    out['lifter_sha256_now'] = sha_files(lifter)
    return out


def guest_identity(game=None):
    game = game or os.path.join(WORK, 'game')
    exe = os.path.join(game, 'nfs3.exe')
    out = {'folder': game}
    if os.path.isfile(exe):
        out['nfs3_exe_sha256'] = sha_file(exe)
        out['nfs3_exe_bytes'] = os.path.getsize(exe)
    n = total = 0
    h = hashlib.sha256()
    for dp, dn, fn in os.walk(game):
        dn.sort()
        for name in sorted(fn):
            p = os.path.join(dp, name)
            rel = os.path.relpath(p, game).replace(os.sep, '/').upper()
            if rel.startswith('FEDATA/CONFIG/') or rel.startswith('USER/'):
                continue                # settings and saves are not game data
            size = os.path.getsize(p)
            h.update(('%s\0%d\n' % (rel, size)).encode())
            n += 1
            total += size
    out['data_files'] = n
    out['data_bytes'] = total
    out['data_names_sizes_sha256'] = h.hexdigest()     # names and sizes (contents: 460 MB, not hashed per build)
    return out


def build_id(platform, flags_sha, gen_sha):
    commit, dirty, diff = git_state()
    s = '%s%s %s flags:%s gen:%s' % (commit[:12], '+dirty.' + diff[:8] if dirty else '', platform, flags_sha[:8], gen_sha[:8])
    return s, {'commit': commit, 'dirty': dirty, 'dirty_diff_sha256': diff}


def write_if_changed(path, text):
    try:
        if open(path, encoding='utf-8').read() == text:
            return False
    except OSError:
        pass
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    return True


def build_id_c(path, ident):
    """The C file that carries the build id into the program (core.c logs it at start)."""
    return write_if_changed(path, '/* made by tools/buildid.py */\nconst char nfs3_build_id[] = "%s";\n' % ident.replace('\\', '/').replace('"', "'"))


def write_manifest(path, data):
    data = dict(data)
    data['written_utc'] = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(data, f, indent=1, sort_keys=True)
        f.write('\n')


def outputs(paths):
    return {os.path.basename(p): {'sha256': sha_file(p), 'bytes': os.path.getsize(p)} for p in paths if os.path.isfile(p)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--c-file', required=True)
    ap.add_argument('--platform', default='pc')
    ap.add_argument('--flags', default='')
    ap.add_argument('--compiler', default='')
    ap.add_argument('--manifest')
    a = ap.parse_args()
    lift = lifter_identity()
    comp = compiler_id(a.compiler) if a.compiler else {}
    flags_sha = sha_bytes((comp.get('version', '') + '\0' + a.flags).encode())
    ident, git = build_id(a.platform, flags_sha, lift['generated_sha256'])
    build_id_c(a.c_file, ident)
    if a.manifest:
        write_manifest(a.manifest, {'build_id': ident, 'platform': a.platform, 'git': git, 'compiler': comp, 'flags': a.flags.split(),
                                    'lifter': lift, 'guest': guest_identity()})
    print(ident)


if __name__ == '__main__':
    main()
