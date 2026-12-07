"""Build the PS3 port: compile the lifted code and runtime with ppu-gcc, link against PSL1GHT.

usage: python -I tools/ps3/build_ps3.py [--opt -O2] [--cflags "FLAGS"] [--package [--data DIR]]
  --cflags     extra compiler flags; their objects go to a folder of their own
  --data DIR   game folder to package (default _work/game; e.g. an edition from tools/import_disc.py)
Needs _work/gen (tools/lifter/lift.py) and the PSL1GHT libraries (tools/ps3/build_psl1ght.py).
"""
import argparse
import concurrent.futures as cf
import glob
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from ps3env import ROOT, WORK, PSL1GHT_OUT, tool, env  # noqa: E402
import buildid  # noqa: E402

SRCS = ['src/x86/x86.c', 'src/runtime/core.c', 'src/runtime/galloc.c', 'src/runtime/sched.c', 'src/runtime/win_kernel.c',
        'src/runtime/win_misc.c', 'src/runtime/win_sock.c', 'src/platform/net_bsd.c', 'src/online/online.c', 'src/online/tls.c', 'src/runtime/win_user.c', 'src/runtime/win_module.c', 'src/runtime/dinput.c', 'src/runtime/native.c',
        'src/thrash/thrash.c', 'src/sound/eacsnd.c', 'src/platform/ps3/audio_ps3.c',
        'src/platform/keyq.c', 'src/runtime/autopilot.c', 'src/platform/ps3/plat_ps3.c', 'src/platform/ps3/gfx_ps3.c', 'src/platform/ps3/spu_vjob.c', 'src/platform/ps3/input_ps3.c', 'src/platform/ps3/wheel_ps3.c', 'src/platform/ps3/main_ps3.c']
LIBS = ['-lrsx', '-lgcm_sys', '-lio', '-lusb', '-laudio', '-lsysutil', '-lnet', '-lnetctl', '-lsysmodule', '-lrt', '-llv2', '-lm']   # -lusb: wheels (cellUsbd)
OUT = os.path.join(WORK, 'ps3')
MBEDTLS = os.path.join(WORK, 'ext', 'mbedtls-3.6.8')   # tools/fetch_deps.py


def run(cmd):
    r = subprocess.run([str(c) for c in cmd], env=env(), capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(' '.join(str(c) for c in cmd)[:600] + '\n' + r.stdout[-4000:] + r.stderr[-4000:] + '\n')
    return r.returncode


def shaders():
    """src/platform/ps3/shaders/*.cg -> _work/ps3/shaders/<name>_{vpo,fpo}.h. cgcomp is NFSSE's build of
    PSL1GHT's compiler (NULL-terminated argument list, no -fastprecision), copied to _work/tools/cgcomp."""
    cg = os.path.join(WORK, 'tools', 'cgcomp', 'cgcomp.exe')
    out = os.path.join(OUT, 'shaders')
    os.makedirs(out, exist_ok=True)
    for src in glob.glob(os.path.join(ROOT, 'src', 'platform', 'ps3', 'shaders', '*.cg')):
        name = os.path.basename(src)[:-3]
        kind = 'fpo' if name.endswith('_fp') else 'vpo'
        hdr = os.path.join(out, '%s_%s.h' % (name, kind))
        # rebuilt when the source or the compiler (cgcomp.exe, cg.dll) changes: content, not file times
        sig = buildid.sha_bytes('\0'.join([buildid.sha_file(src)] + [buildid.sha_file(os.path.join(os.path.dirname(cg), f)) if os.path.exists(os.path.join(os.path.dirname(cg), f)) else 'missing'
                                                                      for f in ('cgcomp.exe', 'cg.dll')]).encode())
        if buildid.Objects.current(hdr, sig):
            continue
        buildid.Objects.stale(hdr)
        if not os.path.exists(cg):
            raise SystemExit('cgcomp missing: copy cgcomp.exe and cg.dll from NFSSE-Dev/build/cgcomp to _work/tools/cgcomp')
        bin_ = os.path.join(out, '%s.%s' % (name, kind))
        r = subprocess.run([cg, '-f' if kind == 'fpo' else '-v', src, bin_], capture_output=True, text=True, cwd=os.path.dirname(cg))
        if r.returncode or not os.path.exists(bin_):
            raise SystemExit('shader %s: %s%s' % (name, r.stdout[-2000:], r.stderr[-2000:]))
        data = open(bin_, 'rb').read()
        with open(hdr, 'w') as f:
            f.write('/* generated from %s.cg */\nstatic const unsigned char %s_%s[] __attribute__((aligned(128))) = {\n' % (name, name, kind))
            for i in range(0, len(data), 16):
                f.write(''.join('0x%02x,' % b for b in data[i:i + 16]) + '\n')
            f.write('};\n')
        buildid.Objects.done(hdr, sig)
    return out


SPU_GCC = os.environ.get('NFS3_SPU_GCC', '/usr/local/ps3dev/spu/bin/spu-gcc')   # in WSL (ps3toolchain)


def wsl_path(p):
    p = os.path.abspath(p).replace(os.sep, '/')
    return '/mnt/%s%s' % (p[0].lower(), p[2:])


def spu_programs(out):
    """src/platform/ps3/spu/vjob_spu.c -> <out>/vjob_spu_program.h (the SPU ELF as a C array), built with the
    ps3toolchain's spu-gcc in WSL (NFS3_SPU_GCC: its path there)."""
    src = os.path.join(ROOT, 'src', 'platform', 'ps3', 'spu', 'vjob_spu.c')
    deps = [src, os.path.join(ROOT, 'src', 'platform', 'ps3', 'spu', 'vjob_ps3.h'), os.path.join(ROOT, 'src', 'thrash', 'vjob.h')]
    hdr = os.path.join(out, 'vjob_spu_program.h')
    elf = os.path.join(out, 'vjob_spu.elf')
    cmd = '%s -O2 -Wall -ffp-contract=off -I/usr/local/ps3dev/spu/include -I%s -o %s %s -L/usr/local/ps3dev/spu/lib -lsputhread' % (
        SPU_GCC, wsl_path(os.path.join(ROOT, 'src', 'thrash')), wsl_path(elf), wsl_path(src))
    # rebuilt when a source, the command line or the compiler's version changes (a failed build is tried again)
    try:
        ver = subprocess.run(['wsl', '-e', 'bash', '-lc', SPU_GCC + ' --version | head -1'], capture_output=True, text=True).stdout.strip()
    except OSError:
        ver = ''
    sig = buildid.sha_bytes('\0'.join([cmd, ver] + [buildid.sha_file(d) for d in deps]).encode())
    if ver and buildid.Objects.current(hdr, sig):
        return
    buildid.Objects.stale(hdr)
    try:
        r = subprocess.run(['wsl', '-e', 'bash', '-lc', cmd], capture_output=True, text=True)
        ok = not r.returncode and os.path.exists(elf)
        why = r.stdout[-2000:] + r.stderr[-2000:]
    except OSError as e:
        ok, why = False, str(e)
    if not ok:                          # the SPU vertex jobs are optional (USER/vjob): build without them
        print('SPU program not built (spu-gcc in WSL: %s); this PS3 build has no SPU vertex jobs\n%s' % (SPU_GCC, why))
        with open(hdr, 'w') as f:
            f.write('#define VJOB_SPU_MISSING 1\n'
                    'static const unsigned char vjob_spu_program[16] __attribute__((aligned(128)));\n')
        return
    data = open(elf, 'rb').read()
    with open(hdr, 'w') as f:
        f.write('/* generated from src/platform/ps3/spu/vjob_spu.c */\n'
                'static const unsigned char vjob_spu_program[] __attribute__((aligned(128))) = {\n')
        for i in range(0, len(data), 16):
            f.write(''.join('0x%02x,' % b for b in data[i:i + 16]) + '\n')
        f.write('};\n')
    buildid.Objects.done(hdr, sig)
    print('SPU program: %d bytes (%s)' % (len(data), ver))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--opt', default='-O2')
    ap.add_argument('--package', action='store_true')
    ap.add_argument('--data', help='game folder to package (default: _work/game)')
    ap.add_argument('--cflags', default='', help='extra compiler flags (space-separated); their objects get their own folder')
    a = ap.parse_args()
    inc = os.path.join(PSL1GHT_OUT, 'ppu', 'include')
    flags = [a.opt, '-std=gnu99', '-mcpu=cell', '-mhard-float', '-fno-strict-aliasing', '-fwrapv', '-w',
             '-I' + os.path.join(ROOT, 'src', 'x86'), '-I' + os.path.join(ROOT, 'src', 'runtime'),
             '-I' + os.path.join(ROOT, 'src', 'thrash'), '-I' + os.path.join(ROOT, 'src', 'platform'), '-I' + os.path.join(ROOT, 'src', 'online'),
             '-I' + os.path.join(MBEDTLS, 'include'), '-DMBEDTLS_USER_CONFIG_FILE="tls_config.h"', '-I' + inc, '-I' + shaders()]
    spu_programs(os.path.join(OUT, 'shaders'))
    flags += a.cflags.split()
    gen_flags = ['-include', os.path.join(ROOT, 'src', 'x86', 'x86_trace.h')]
    obj = os.path.join(OUT, 'obj' + a.opt.replace('-', '_'))
    if a.cflags:
        import hashlib
        obj += '_' + hashlib.sha1(a.cflags.encode()).hexdigest()[:8]
    os.makedirs(obj, exist_ok=True)
    gen = sorted(glob.glob(os.path.join(WORK, 'gen', 'nfs3_*.c')))
    if not gen:
        raise SystemExit('_work/gen is empty: run tools/lifter/lift.py first')
    tls = sorted(glob.glob(os.path.join(MBEDTLS, 'library', '*.c')))
    if not tls:
        raise SystemExit('mbedTLS missing: run tools/fetch_deps.py first')
    srcs = gen + [os.path.join(ROOT, s) for s in SRCS] + tls
    # Every object carries the signature of what it was built from (tools/buildid.py): compiler, flags,
    # its source and all headers, by content. A flag or compiler change rebuilds; file times do not count.
    gcc = tool('gcc')
    comp = buildid.compiler_id(gcc, env())
    headers = (glob.glob(os.path.join(ROOT, 'src', '**', '*.h'), recursive=True) + glob.glob(os.path.join(WORK, 'gen', '*.h')) +
               glob.glob(os.path.join(OUT, 'shaders', '*.h')) + glob.glob(os.path.join(MBEDTLS, 'include', '**', '*.h'), recursive=True) +
               glob.glob(os.path.join(inc, '**', '*.h'), recursive=True))
    cache = buildid.Objects(comp, buildid.sha_files(headers, ROOT))
    lift = buildid.lifter_identity()
    link_flags = ['-mcpu=cell', '-mhard-float', '-Wl,--gc-sections']
    ident, git = buildid.build_id('ps3', buildid.sha_bytes('\0'.join([comp['version']] + flags + gen_flags + link_flags + LIBS).encode()),
                                  lift['generated_sha256'])
    idc = os.path.join(OUT, 'build_id.c')
    buildid.build_id_c(idc, ident)
    srcs.append(idc)
    jobs, objs = [], []
    for s in srcs:
        o = os.path.join(obj, ('mbed_' if s in tls else '') + os.path.basename(s)[:-2] + '.o')
        objs.append(o)
        sig = cache.signature(s, flags + (gen_flags if s in gen else []))
        if not cache.current(o, sig):
            buildid.Objects.stale(o)
            jobs.append((s, o, sig))
    fails = 0

    def compile_one(j):
        extra = gen_flags if j[0] in gen else []
        rc = run([gcc] + flags + extra + ['-c', j[0], '-o', j[1]])
        if not rc:
            buildid.Objects.done(j[1], j[2])
        return rc
    with cf.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for (s, o, sig), rc in zip(jobs, ex.map(compile_one, jobs)):
            if rc:
                fails += 1
                print('compile failed:', s)
    if fails:
        raise SystemExit(1)
    elf = os.path.join(OUT, 'nfs3.elf')
    rsp = os.path.join(OUT, 'objs.rsp')
    with open(rsp, 'w') as f:
        f.write('\n'.join('"%s"' % o.replace('\\', '/') for o in objs))
    if run([gcc] + link_flags + ['-o', elf, '@' + rsp, '-L' + os.path.join(PSL1GHT_OUT, 'ppu', 'lib')] + LIBS):
        raise SystemExit('link failed')
    print('built %s (%d compiled, %.1f MB)' % (elf, len(jobs), os.path.getsize(elf) / 1048576))
    print('build id: ' + ident)
    sh = os.path.join(OUT, 'shaders')
    buildid.write_manifest(os.path.join(OUT, 'build_manifest.json'), {
        'build_id': ident, 'platform': 'ps3', 'git': git, 'compiler': comp, 'linker': buildid.tool_version([tool('ld')], env()),
        'flags': [f.replace(ROOT, '.') for f in flags], 'generated_code_flags': [f.replace(ROOT, '.') for f in gen_flags],
        'link_flags': link_flags, 'libs': LIBS, 'object_folder': os.path.relpath(obj, ROOT), 'objects': len(objs), 'compiled_now': len(jobs),
        'lifter': lift, 'guest': buildid.guest_identity(a.data),
        'shaders': buildid.outputs(sorted(glob.glob(os.path.join(sh, '*.vpo')) + glob.glob(os.path.join(sh, '*.fpo')) + glob.glob(os.path.join(sh, '*.elf')))),
        'shader_compiler': buildid.outputs([os.path.join(WORK, 'tools', 'cgcomp', f) for f in ('cgcomp.exe', 'cg.dll')]),
        'spu_compiler': SPU_GCC, 'outputs': buildid.outputs([elf])})
    if a.package:
        import package
        package.make(elf, a.data or package.DEFAULT_DATA)


if __name__ == '__main__':
    main()
