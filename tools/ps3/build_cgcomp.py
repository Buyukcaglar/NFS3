"""Build cgcomp (PSL1GHT's RSX shader compiler) for Windows from the PSL1GHT source, with two fixes:
the argument list handed to Cg is NULL-terminated (it read past the end and crashed), and Cg runs without
-fastmath/-fastprecision (half precision breaks texel addressing in 640-texel textures).
cg.dll (NVIDIA Cg, 32-bit) comes with the PSDK toolchain, so cgcomp is built as a 32-bit program.

usage: python -I tools/ps3/build_cgcomp.py      -> _work/cgcomp/cgcomp.exe
"""
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
from ps3env import ROOT, PSL1GHT_SRC, PS3DEV  # noqa: E402

VCVARS32 = r'C:\Program Files\Microsoft Visual Studio\18\Professional\VC\Auxiliary\Build\vcvars32.bat'
CLANG = r'C:\Program Files\LLVM\bin\clang++.exe'


def main():
    src = os.path.join(PSL1GHT_SRC, 'tools', 'cgcomp')
    out = os.path.join(ROOT, '_work', 'cgcomp')
    os.makedirs(os.path.join(out, 'src'), exist_ok=True)
    m = open(os.path.join(src, 'source', 'main.cpp'), encoding='latin-1').read()
    fixes = [('\tmemset(argv, 0, numArgs);', '\tmemset(argv, 0, numArgs * sizeof(char *));'),
             ('{ "-O3", "-fastmath", "-fastprecision", "-unroll"', '{ "-O3", "-unroll"')]
    for a, b in fixes:
        if a not in m:
            raise SystemExit('cgcomp source changed: ' + a)
        m = m.replace(a, b)
    open(os.path.join(out, 'src', 'main.cpp'), 'w', encoding='latin-1').write(m)
    files = [os.path.join(out, 'src', 'main.cpp')] + [os.path.join(src, 'source', f) for f in
                                                      ('compilerfp.cpp', 'compilervp.cpp', 'fpparser.cpp', 'parser.cpp', 'vpparser.cpp')]
    cmd = '"%s" >nul && "%s" --target=i686-pc-windows-msvc -O2 -w -DWIN32 -D_CRT_SECURE_NO_WARNINGS -I"%s" -o "%s" %s' % (
        VCVARS32, CLANG, os.path.join(src, 'include'), os.path.join(out, 'cgcomp.exe'), ' '.join('"%s"' % f for f in files))
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(r.stdout[-3000:] + r.stderr[-3000:])
    shutil.copy(os.path.join(PS3DEV, 'bin', 'cg.dll'), out)
    print('built', os.path.join(out, 'cgcomp.exe'))


if __name__ == '__main__':
    main()
