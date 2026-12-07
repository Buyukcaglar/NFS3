"""Build the PSL1GHT PPU libraries (sprx import stubs, librt, librsx) without make.

Mirrors the PSL1GHT makefiles. Output: _work/ps3/psl1ght/ppu/{lib,include}; point the PSL1GHT environment
variable at _work/ps3/psl1ght so ppu-gcc's lv2 specs find -lrt -llv2 there.

usage: python -I tools/ps3/build_psl1ght.py
"""
import concurrent.futures as cf
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
sys.path.insert(0, os.path.dirname(__file__))
from ps3env import PS3DEV, PSL1GHT_SRC, PSL1GHT_OUT, tool, env  # noqa: E402

SRC = os.path.join(PSL1GHT_SRC, 'ppu')
OUT = PSL1GHT_OUT
INC = os.path.join(OUT, 'ppu', 'include')
LIB = os.path.join(OUT, 'ppu', 'lib')
OBJ = os.path.join(os.path.dirname(PSL1GHT_OUT), 'psl1ght_obj')
MACHDEP = ['-mhard-float', '-fmodulo-sched', '-ffunction-sections', '-fdata-sections']
SPRX_LIBS = ['liblv2', 'libgcm_sys', 'libsysutil', 'libio', 'libaudio', 'libsysmodule', 'libsysfs', 'libresc', 'libvdec', 'libnet', 'libnetctl',
             'libusb']      # libusb: cellUsbd, the steering wheels' driver (src/platform/ps3/wheel_ps3.c)


def run(cmd, cwd=None):
    r = subprocess.run([str(c) for c in cmd], cwd=cwd, env=env(), capture_output=True, text=True)
    if r.returncode:
        print(' '.join(str(c) for c in cmd))
        print(r.stdout[-3000:], r.stderr[-3000:])
        raise SystemExit('command failed')
    return r


def build_sprx(name):
    d = os.path.join(SRC, 'sprx', name)
    o = os.path.join(OBJ, name)
    os.makedirs(o, exist_ok=True)
    inc = ['-iquote', d, '-I', INC]
    cflags = ['-O2', '-mregnames', '-Wall', '-mcpu=cell'] + MACHDEP + inc + ['-Wa,-mcell']
    asflags = MACHDEP + ['-mregnames', '-mcpu=cell', '-D__ASSEMBLY__', '-Wa,-mcell'] + inc
    common = os.path.join(SRC, 'sprx', 'common')
    run([tool('gcc'), '-x', 'assembler-with-cpp'] + asflags + ['-c', os.path.join(common, 'exports.S'),
                                                               '-o', os.path.join(o, 'exports.o')])
    run([tool('gcc'), '-S', '-m32'] + inc + [os.path.join(common, 'libexport.c'), '-o', os.path.join(o, 'libexport.S')])
    run([tool('gcc'), '-c', os.path.join(o, 'libexport.S'), '-o', os.path.join(o, 'libexport.o')])
    run([tool('ld'), '-r', os.path.join(o, 'exports.o'), os.path.join(o, 'libexport.o'), '-o', os.path.join(o, 'sprx.o')])
    objs = [os.path.join(o, 'sprx.o')]
    for c in sorted(glob.glob(os.path.join(d, '*.c'))):
        ob = os.path.join(o, os.path.basename(c)[:-2] + '.o')
        run([tool('gcc')] + cflags + ['-c', c, '-o', ob])
        objs.append(ob)
    a = os.path.join(LIB, name + '.a')
    if os.path.exists(a):
        os.remove(a)
    run([tool('ar'), '-rc', a] + objs)
    return name


def build_plain(name, objs, defines, extra_inc):
    d = os.path.join(SRC, name)
    o = os.path.join(OBJ, name)
    os.makedirs(o, exist_ok=True)
    inc = ['-I' + d, '-I' + INC] + ['-I' + os.path.join(INC, x) for x in extra_inc]
    cflags = ['-O2', '-mregnames', '-Wall', '-mcpu=cell'] + MACHDEP + defines + inc + ['-Wa,-mcell']
    out = []
    for n in objs:
        ob = os.path.join(o, n + '.o')
        try:
            run([tool('gcc')] + cflags + ['-c', os.path.join(d, n + '.c'), '-o', ob])
        except SystemExit:      # gcc 4.5.2 has an internal error on some newer sources at -O2
            print('retrying %s at -O0' % n)
            run([tool('gcc')] + [f for f in cflags if f != '-O2'] + ['-O0', '-c', os.path.join(d, n + '.c'), '-o', ob])
        out.append(ob)
    a = os.path.join(LIB, name + '.a')
    if os.path.exists(a):
        os.remove(a)
    run([tool('ar'), '-rc', a] + out)
    return name


def main():
    if os.path.isdir(INC):
        shutil.rmtree(INC)
    shutil.copytree(os.path.join(SRC, 'include'), INC)
    os.makedirs(LIB, exist_ok=True)
    jobs = [(build_sprx, (n,)) for n in SPRX_LIBS]
    jobs.append((build_plain, ('librt', ['sbrk', 'exit', 'close', 'lseek', 'read', 'open', 'sleep', 'write', 'fstat',
                                         'socket', 'lock', 'dirent', 'mkdir', 'times', 'umask', 'lv2errno', 'heap',
                                         'chmod', 'rename', 'rmdir', 'isatty', 'gettod', 'settod', 'unlink', 'link',
                                         'truncate', 'fsync', 'utime', 'globfile'],
                                ['-DLIBRT_INTERNAL'], ['lv2', 'sys'])))
    jobs.append((build_plain, ('librsx', ['init', 'buffer', 'commands', 'mm', 'vertex_program', 'fragment_program',
                                          'rsx_internal'], ['-DLIBRSX_INTERNAL'], ['rsx'])))
    with cf.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for r in ex.map(lambda j: j[0](*j[1]), jobs):
            print('built', r)
    print('PSL1GHT libraries in', LIB)


if __name__ == '__main__':
    main()
