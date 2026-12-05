"""The PS Vita test console over FTP (NFS3_VITA_IP / NFS3_VITA_PORT, default 192.168.1.17:1338:
the vwagent FTP server, always on).

usage: python -I tools/vita/console.py <command> [args]
  status            what is installed: the app, the game files, the log, cached shaders
  install           first install: uploads the VPK's contents to ux0:data/nfs3_inst and has VitaShell promote
                    the folder into a LiveArea bubble (its FTP command PROM)
  vpk [full]        uploads _work/vita/nfs3_update.vpk (or nfs3_full.vpk) to ux0:Downloads, the only place
                    VPKs go, and reads its size back; the owner installs it in VitaShell. After the first
                    full install every build ships as the update VPK (binary only, game files untouched)
  eboot [FILE]      replaces ux0:app/NFS300001/eboot.bin with _work/vita/eboot.bin or FILE (a variant build;
                    read back and compared)
  data [DIR] [--all]  uploads the game files (as the PS3 package selects them) from DIR (default _work/game;
                    an edition: _work/editions/<name>/game) to ux0:data/NFS3/GAME; files already there with
                    the same size are skipped unless --all (use it when switching to another edition)
  log               prints ux0:data/NFS3/USER/nfs3.log
  shaders           fetches the compiled shaders (ux0:data/NFS3/shaders/*.gxp) into _work/vita/shaders, from
                    where the next build embeds them
  shot <out.bmp>    asks the running game for its next frame (USER/shot -> USER/shot.bmp) and fetches it
  keys "<script>"   writes USER/keys.txt (the key script, read at the game's start and removed)
  clean             removes test trigger files from USER
Launching, pad presses and screenshots go through vwagent (C:/Projects/VitaWorks/vwagent); see
tools/vita/bench.py for the unattended race benchmark.
"""
import ftplib
import io
import os
import sys
import time
import zipfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
WORK = os.path.join(ROOT, '_work')
OUT = os.path.join(WORK, 'vita')
HOST, PORT = os.environ.get('NFS3_VITA_IP', '192.168.1.17'), int(os.environ.get('NFS3_VITA_PORT', '1338'))
TITLE_ID = 'NFS300001'
APP = '/ux0:/app/' + TITLE_ID
DATA = '/ux0:/data/NFS3'
KEEP_TOP = {'NFS3.EXE', 'NFS3.INI', 'FEDATA', 'GAMEDATA'}
KEEP_DRIVERS = 'DRIVERS/NATIVE/'
TRIGGERS = ('shot', 'keys.txt', 'trace', 'prof', 'time', 'schedtest', 'gputest', 'ab', 'worker')


def ftp():
    f = ftplib.FTP()
    f.connect(HOST, PORT, timeout=15)
    f.login()
    return f


def listing(f, d):
    """{name: (is_dir, size)} of a folder, or None when it does not exist (VitaShell has no NLST)."""
    try:
        f.cwd(d)
    except ftplib.error_perm:
        return None
    lines = []
    f.retrlines('LIST', lines.append)
    out = {}
    for ln in lines:
        parts = ln.split(None, 8)
        if len(parts) >= 9:
            out[parts[8]] = (ln.startswith('d'), int(parts[4]))
    return out


def mkdirs(f, path):
    cur = ''
    for p in path.strip('/').split('/'):
        cur += '/' + p
        try:
            f.mkd(cur)
        except ftplib.error_perm:
            pass


def put(f, path, data):
    f.storbinary('STOR ' + path, io.BytesIO(data))


def get(f, path):
    b = io.BytesIO()
    f.retrbinary('RETR ' + path, b.write)
    return b.getvalue()


def status():
    f = ftp()
    for d in (APP, DATA, DATA + '/GAME', DATA + '/USER', DATA + '/shaders'):
        ls = listing(f, d)
        print(d, 'missing' if ls is None else '%d entries' % len(ls))
        if ls and d != DATA + '/GAME':
            for k, (isdir, size) in sorted(ls.items()):
                print('   %s%s %d' % (k, '/' if isdir else '', size))
    f.quit()


def install():
    vpk = os.path.join(OUT, 'nfs3_update.vpk')
    f = ftp()
    tmp = '/ux0:/data/nfs3_inst'
    with zipfile.ZipFile(vpk) as z:
        for n in z.namelist():
            if n.endswith('/'):
                continue
            mkdirs(f, tmp + '/' + os.path.dirname(n))
            put(f, tmp + '/' + n, z.read(n))
            print('uploaded', n)
    print(f.sendcmd('PROM ' + tmp))
    f.quit()


def vpk_upload(full):
    name = 'nfs3_full.vpk' if full else 'nfs3_update.vpk'
    path = os.path.join(OUT, name)
    f = ftp()
    mkdirs(f, '/ux0:/Downloads')
    t = time.time()
    with open(path, 'rb') as fh:
        f.storbinary('STOR /ux0:/Downloads/' + name, fh, blocksize=1 << 20)
    remote = f.size('/ux0:/Downloads/' + name)
    f.quit()
    local = os.path.getsize(path)
    print('ux0:Downloads/%s: %d bytes, local %d, %s, %.0f s' % (name, remote, local,
          'identical size' if remote == local else 'SIZE DIFFERS', time.time() - t))
    if remote != local:
        sys.exit(1)


def eboot(path=None):
    data = open(path or os.path.join(OUT, 'eboot.bin'), 'rb').read()
    f = ftp()
    put(f, APP + '/eboot.bin', data)
    back = get(f, APP + '/eboot.bin')
    f.quit()
    print('eboot.bin %d bytes, read back %s' % (len(data), 'identical' if back == data else 'DIFFERENT'))
    if back != data:
        sys.exit(1)


def data_upload(src=os.path.join(WORK, 'game'), send_all=False):
    if not os.path.isfile(os.path.join(src, 'nfs3.exe')):
        raise SystemExit('nfs3.exe not found in ' + src)
    files = {}
    for dp, dn, fn in os.walk(src):
        rel_d = os.path.relpath(dp, src).replace('\\', '/')
        rel_d = '' if rel_d == '.' else rel_d
        for name in fn:
            rel = (rel_d + '/' + name) if rel_d else name
            if rel.upper().startswith('FEDATA/CONFIG/') and rel.upper() != 'FEDATA/CONFIG/PLATCFG.DAT':
                continue                # settings written by PC test runs (the disc has none): never shipped
            if rel.upper().split('/')[0] in KEEP_TOP or rel.upper().startswith(KEEP_DRIVERS):
                files[rel] = os.path.join(dp, name)
    f = ftp()
    have, sent, skipped, t0, nbytes = {}, 0, 0, time.time(), 0
    for rel in sorted(files):
        d = (DATA + '/GAME/' + os.path.dirname(rel)).rstrip('/')
        if d not in have:
            mkdirs(f, d)
            have[d] = listing(f, d) or {}
        size = os.path.getsize(files[rel])
        if not send_all and have[d].get(os.path.basename(rel), (False, -1))[1] == size:
            skipped += 1
            continue
        with open(files[rel], 'rb') as fh:
            f.storbinary('STOR ' + DATA + '/GAME/' + rel, fh)
        sent += 1
        nbytes += size
        if sent % 50 == 0:
            print('%d files, %.0f MB, %.0f s' % (sent, nbytes / 1048576, time.time() - t0))
    f.quit()
    print('game files: %d sent (%.0f MB), %d already there, %.0f s' % (sent, nbytes / 1048576, skipped, time.time() - t0))


def log():
    f = ftp()
    sys.stdout.write(get(f, DATA + '/USER/nfs3.log').decode('latin-1'))
    f.quit()


def shaders():
    f = ftp()
    ls = listing(f, DATA + '/shaders') or {}
    os.makedirs(os.path.join(OUT, 'shaders'), exist_ok=True)
    for name in ls:
        if name.endswith('.gxp'):
            open(os.path.join(OUT, 'shaders', name), 'wb').write(get(f, DATA + '/shaders/' + name))
            print('fetched', name)
    f.quit()


def shot(out):
    f = ftp()
    try:
        f.voidcmd('DELE ' + DATA + '/USER/shot.bmp')
    except ftplib.error_perm:
        pass
    put(f, DATA + '/USER/shot', b'')
    for _ in range(40):
        time.sleep(0.5)
        ls = listing(f, DATA + '/USER') or {}
        if 'shot.bmp' in ls and 'shot' not in ls and ls['shot.bmp'][1] > 54:
            time.sleep(1.0)
            open(out, 'wb').write(get(f, DATA + '/USER/shot.bmp'))
            f.voidcmd('DELE ' + DATA + '/USER/shot.bmp')
            print('saved', out)
            break
    else:
        print('no frame came (is the game running?)')
        try:
            f.voidcmd('DELE ' + DATA + '/USER/shot')
        except ftplib.error_perm:
            pass
    f.quit()


def keys(script):
    f = ftp()
    put(f, DATA + '/USER/keys.txt', script.encode())
    f.quit()


def clean():
    f = ftp()
    ls = listing(f, DATA + '/USER') or {}
    for name in TRIGGERS + ('shot.bmp',):
        if name in ls:
            f.voidcmd('DELE ' + DATA + '/USER/' + name)
            print('removed', name)
    f.quit()


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'status'
    if cmd == 'status':
        status()
    elif cmd == 'install':
        install()
    elif cmd == 'vpk':
        vpk_upload(len(sys.argv) > 2 and sys.argv[2] == 'full')
    elif cmd == 'eboot':
        eboot(sys.argv[2] if len(sys.argv) > 2 else None)
    elif cmd == 'data':
        args = sys.argv[2:]
        dirs = [x for x in args if x != '--all']
        data_upload(dirs[0] if dirs else os.path.join(WORK, 'game'), '--all' in args)
    elif cmd == 'log':
        log()
    elif cmd == 'shaders':
        shaders()
    elif cmd == 'shot':
        shot(sys.argv[2])
    elif cmd == 'keys':
        keys(sys.argv[2])
    elif cmd == 'clean':
        clean()
    else:
        print(__doc__)


if __name__ == '__main__':
    main()
