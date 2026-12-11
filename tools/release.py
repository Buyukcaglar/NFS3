"""Makes the release files of a version: no game data in any of them.

usage: python -I tools/release.py [--version 1.0] [--no-build]

  NFS3-v<ver>-Windows-x64.zip          NFS3/ nfs3.exe + its DLLs, README.txt, LICENSE.txt, THIRD_PARTY_NOTICES.md,
                                       LICENSES/, recomplauncher.json, import_disc.py
  NFS3-v<ver>-PS3-NFS300001-nodata.pkg the PS3 package without the game files, README-PS3.txt beside it
  NFS3-v<ver>-PSVita-nodata.vpk        the Vita package without the game files, README-PSVita.txt beside it
  SHA256SUMS.txt                       every file above

Written to _work/release/v<ver>/. The Windows program is built windowed (CMake option NFS3_GUI) in
_work/build-rel; the consoles' builds are the usual ones (tools/ps3/build_ps3.py; tools/vita/build_vita.py --release, PGO + LTO).
The texts come from public/release/ and public/LICENSE, recomplauncher.json from public/ (in the public
repository: docs/release/, LICENSE and recomplauncher.json at the root).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
# texts: public/ and public/release/ in the private repository, the root and docs/release/ in the public one
PUBLIC = os.path.join(ROOT, 'public') if os.path.isdir(os.path.join(ROOT, 'public')) else ROOT
TEXTS = os.path.join(PUBLIC, 'release') if PUBLIC != ROOT else os.path.join(ROOT, 'docs', 'release')
UCRT = r'C:\msys64\ucrt64'
DLLS = ['SDL2.dll', 'SDL3.dll', 'libiconv-2.dll', 'libepoxy-0.dll', 'libwinpthread-1.dll']
LICENSES = {                    # what the Windows zip's LICENSES/ holds: name -> file
    'SDL2-compat.txt': os.path.join(UCRT, 'share', 'licenses', 'sdl2-compat', 'LICENSE.txt'),
    'SDL3.txt': os.path.join(UCRT, 'share', 'licenses', 'SDL3', 'LICENSE.txt'),
    'libepoxy.txt': os.path.join(UCRT, 'share', 'licenses', 'libepoxy', 'COPYING'),
    'winpthreads.txt': os.path.join(UCRT, 'share', 'licenses', 'winpthreads', 'COPYING'),
    'libiconv-LGPL-2.1.txt': os.path.join(UCRT, 'share', 'licenses', 'libiconv', 'COPYING.LIB'),
    'mbedTLS.txt': os.path.join(WORK, 'ext', 'mbedtls-3.6.8', 'LICENSE'),
}


def run(cmd, **kw):
    print('>', ' '.join(cmd))
    subprocess.run(cmd, check=True, **kw)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def text_crlf(src, dst):
    """A text file for Windows players: CRLF line ends."""
    data = open(src, 'rb').read().replace(b'\r\n', b'\n').replace(b'\n', b'\r\n')
    open(dst, 'wb').write(data)


def windows(ver, out, build):
    bdir = os.path.join(WORK, 'build-rel')
    env = dict(os.environ, PATH=os.path.join(UCRT, 'bin') + os.pathsep + os.environ.get('PATH', ''))
    if build:
        run(['cmake', '-S', ROOT, '-B', bdir, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DNFS3_GUI=ON',
             '-DCMAKE_MAKE_PROGRAM=' + os.path.join(UCRT, 'bin', 'ninja.exe').replace('\\', '/'),
             '-DCMAKE_C_COMPILER=' + os.path.join(UCRT, 'bin', 'gcc.exe').replace('\\', '/')], env=env)
        run(['cmake', '--build', bdir], env=env)
    stage = os.path.join(out, 'stage', 'NFS3')
    if os.path.isdir(os.path.dirname(stage)):
        shutil.rmtree(os.path.dirname(stage))
    os.makedirs(os.path.join(stage, 'LICENSES'))
    shutil.copy2(os.path.join(bdir, 'nfs3.exe'), stage)
    run([os.path.join(UCRT, 'bin', 'strip.exe'), os.path.join(stage, 'nfs3.exe')])
    for d in DLLS:
        shutil.copy2(os.path.join(UCRT, 'bin', d), stage)
    for name, src in LICENSES.items():
        text_crlf(src, os.path.join(stage, 'LICENSES', name))
    text_crlf(os.path.join(TEXTS, 'README-Windows.txt'), os.path.join(stage, 'README.txt'))
    text_crlf(os.path.join(PUBLIC, 'LICENSE'), os.path.join(stage, 'LICENSE.txt'))
    text_crlf(os.path.join(ROOT, 'THIRD_PARTY_NOTICES.md'), os.path.join(stage, 'THIRD_PARTY_NOTICES.md'))
    shutil.copy2(os.path.join(PUBLIC, 'recomplauncher.json'), stage)            # bytes as they are (LF)
    shutil.copy2(os.path.join(ROOT, 'tools', 'import_disc.py'), stage)
    z = os.path.join(out, 'NFS3-v%s-Windows-x64.zip' % ver)
    with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for dp, dn, fn in os.walk(stage):
            dn.sort()
            for f in sorted(fn):
                p = os.path.join(dp, f)
                zf.write(p, os.path.relpath(p, os.path.dirname(stage)).replace(os.sep, '/'))
    shutil.rmtree(os.path.dirname(stage))
    return [z]


def ps3(ver, out, build):
    if build:
        run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'ps3', 'build_ps3.py')])
    sys.path.insert(0, os.path.join(ROOT, 'tools', 'ps3'))
    import package
    pkg = package.make(os.path.join(WORK, 'ps3', 'nfs3.elf'), with_data=False)
    dst = os.path.join(out, 'NFS3-v%s-PS3-%s-nodata.pkg' % (ver, package.TITLE_ID))
    shutil.move(pkg, dst)
    rd = os.path.join(out, 'README-PS3.txt')
    text_crlf(os.path.join(TEXTS, 'README-PS3.txt'), rd)
    return [dst, rd]


def vita(ver, out, build):
    if build:
        run([sys.executable, '-I', os.path.join(ROOT, 'tools', 'vita', 'build_vita.py'), '--release'])   # PGO + LTO
    dst = os.path.join(out, 'NFS3-v%s-PSVita-nodata.vpk' % ver)
    shutil.copy2(os.path.join(WORK, 'vita', 'nfs3_update.vpk'), dst)
    rd = os.path.join(out, 'README-PSVita.txt')
    text_crlf(os.path.join(TEXTS, 'README-PSVita.txt'), rd)
    return [dst, rd]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--version', default='1.3.2')
    ap.add_argument('--no-build', action='store_true', help='package the builds that are there')
    a = ap.parse_args()
    out = os.path.join(WORK, 'release', 'v' + a.version)
    if os.path.isdir(out):
        shutil.rmtree(out)
    os.makedirs(out)
    files = windows(a.version, out, not a.no_build) + ps3(a.version, out, not a.no_build) + vita(a.version, out, not a.no_build)
    for f in files:                                   # nothing of the game may ride along
        if f.endswith('.zip'):
            names = zipfile.ZipFile(f).namelist()
            bad = [n for n in names if n.lower().split('/')[-1] in ('nfs3.ini',) or '/fedata/' in n.lower() or '/gamedata/' in n.lower()]
            if bad:
                raise SystemExit('game files in %s: %s' % (f, bad))
    with open(os.path.join(out, 'SHA256SUMS.txt'), 'w', newline='\n') as s:
        for f in sorted(files):
            s.write('%s  %s\n' % (sha256(f), os.path.basename(f)))
    for f in sorted(files) + [os.path.join(out, 'SHA256SUMS.txt')]:
        print('%10d  %s' % (os.path.getsize(f), os.path.basename(f)))


if __name__ == '__main__':
    main()
