"""Reach the owner's PS3 through webMAN (FTP + HTTP). Adapted from the NFSSE port's script.

  python -I tools/ps3/console.py status     is the console up, is a game running
  python -I tools/ps3/console.py install    upload the PKG and install it with webMAN
  python -I tools/ps3/console.py eboot      replace only EBOOT.BIN (the old one is kept in _work/ps3/console_backup)
  python -I tools/ps3/console.py log        fetch USER/nfs3.log
  python -I tools/ps3/console.py shot FILE  save an XMB screenshot (does not capture a running game)
  python -I tools/ps3/console.py select     put the XMB cursor on the title (check with shot before pressing)
  python -I tools/ps3/console.py quit       quit a session this tool launched (PS menu, else webMAN exit)
  python -I tools/ps3/console.py press BTN  virtual pad press, e.g. cross
  python -I tools/ps3/console.py gameshot FILE            save the running game's next frame (half size)
  python -I tools/ps3/console.py run KEYS SECS PREFIX     launch with a key script (race, menu or "t:k,..."),
                                            save frames at SECS (e.g. 70,100) as PREFIX1.bmp.., quit, fetch the log

Rules carried over from NFSSE: say in chat before any remote launch or pad press, never touch a session the
owner started (install/eboot/select/press refuse while a game runs), leave no trigger files on the console.
"""
import ftplib
import io
import os
import re
import sys
import time
import urllib.request

sys.path.insert(0, os.path.dirname(__file__))
from ps3env import WORK  # noqa: E402
import package  # noqa: E402

HOST = os.environ.get('NFS3_PS3_IP', '192.168.1.200')        # the PS3 running webMAN
APP = '/dev_hdd0/game/' + package.TITLE_ID
USER = APP + '/USRDIR/USER'
OUT = os.path.join(WORK, 'ps3')


def ftp():
    for _ in range(5):
        try:
            f = ftplib.FTP()
            f.connect(HOST, 21, timeout=60)
            f.login('anonymous', 'anonymous@')
            return f
        except Exception:
            time.sleep(2)
    raise SystemExit('console FTP not reachable')


def http(path, timeout=30):
    with urllib.request.urlopen('http://%s%s' % (HOST, path), timeout=timeout) as r:
        return r.read()


def get(path):
    f = ftp()
    b = io.BytesIO()
    try:
        f.retrbinary('RETR ' + path, b.write)
    except ftplib.error_perm:
        return None
    finally:
        f.quit()
    return b.getvalue()


def put(path, data):
    f = ftp()
    f.storbinary('STOR ' + path, io.BytesIO(data), blocksize=1 << 20)
    f.quit()


def delete(path):
    f = ftp()
    try:
        f.delete(path)
    except ftplib.error_perm:
        pass
    f.quit()


def pad_off():
    """webMAN's virtual pad (pad.ps3) stays plugged in after a press, in the first free slot: a game
    started later then gives player 1 to it and the owner's DUALSHOCK 3 becomes player 2. Unplug it
    after every use."""
    try:
        http('/pad.ps3?off', 15)
    except Exception:
        pass


def in_game():
    return b'Not in-game' not in http('/klic.ps3')


def guard():
    if in_game():
        raise SystemExit('a game is running on the console; not touching it')


def status():
    try:
        h = http('/cpursx.ps3', 8).decode('utf-8', 'replace')
    except Exception as e:
        print('console not reachable at %s (%s)' % (HOST, type(e).__name__))
        return
    m = re.search(r'title="Startup">.*?</label>\s*(\d+:\d+:\d+)', h)
    print('console up%s; %s' % (', uptime ' + m.group(1) if m else '', 'a game is running' if in_game() else 'on the XMB'))
    f = ftp()
    try:
        names = f.nlst(APP + '/USRDIR')
        print('%s installed: %s' % (package.TITLE_ID, ', '.join(sorted(n.split('/')[-1] for n in names))))
    except ftplib.error_perm:
        print('%s is not installed' % package.TITLE_ID)
    f.quit()


def install():
    guard()
    pkg = os.path.join(OUT, package.CONTENT_ID + '.pkg')
    remote = '/dev_hdd0/packages/%s.pkg' % package.TITLE_ID
    f = ftp()
    try:
        f.mkd('/dev_hdd0/packages')
    except ftplib.error_perm:
        pass
    with open(pkg, 'rb') as i:
        f.storbinary('STOR ' + remote, i, blocksize=1 << 20)
    f.quit()
    print(http('/install.ps3' + remote, 600)[-200:])


def eboot():
    guard()
    src = os.path.join(OUT, 'pkgroot', 'USRDIR', 'EBOOT.BIN')
    os.makedirs(os.path.dirname(src), exist_ok=True)
    package.make_eboot(os.path.join(OUT, 'nfs3.elf'), src)
    old = get(APP + '/USRDIR/EBOOT.BIN')
    if old:
        os.makedirs(os.path.join(OUT, 'console_backup'), exist_ok=True)
        open(os.path.join(OUT, 'console_backup', 'EBOOT.BIN'), 'wb').write(old)
    put(APP + '/USRDIR/EBOOT.BIN', open(src, 'rb').read())
    print('EBOOT.BIN uploaded')


def log():
    d = get(USER + '/nfs3.log')
    if d is None:
        print('no log on the console')
        return
    open(os.path.join(OUT, 'console_log.txt'), 'wb').write(d)
    print(d.decode('utf-8', 'replace')[-6000:])


def shot(path):
    r = http('/xmb.ps3$screenshot_xmb').decode('utf-8', 'replace')
    m = re.search(r'(screenshot_[\d_]+\.bmp)', r)
    if not m:
        raise SystemExit('no screenshot (a game is running?)')
    time.sleep(3)
    p = '/dev_hdd0/' + m.group(1)
    d = get(p)
    delete(p)
    open(path, 'wb').write(d)
    print('saved', path)


def gameshot(path):
    """Save the running game's next frame (half size, full with NFS3_FULLSHOT=1): the port writes USER/shot.bmp when USER/shot
    exists (gfx_ps3.c). Both files are removed from the console afterwards."""
    full = bool(os.environ.get('NFS3_FULLSHOT'))      # full resolution (slower to read back)
    put(USER + '/shot', b'full' if full else b'1')
    for _ in range(60 if full else 20):
        time.sleep(1)
        try:
            d = get(USER + '/shot.bmp')
        except Exception:
            continue
        if d and len(d) > 54 and len(d) >= int.from_bytes(d[2:6], 'little'):
            delete(USER + '/shot.bmp')
            open(path, 'wb').write(d)
            print('saved', path)
            return
    for p in (USER + '/shot', USER + '/shot.bmp'):
        try:
            delete(p)
        except Exception:
            pass
    raise SystemExit('no frame saved')


def quit_own():
    """End a session this tool launched (it bypasses guard()). Tries the PS button menu first
    (Quit Game, then Yes; the port answers the system's exit request in main_ps3.c), then
    webMAN's exit, which always works but skips the game's own shutdown."""
    if not in_game():
        print('nothing running')
        return
    for key, wait in (('psbtn', 4), ('cross', 3), ('left', 3), ('cross', 3)):
        if not in_game():               # gone already: further presses would land on the XMB
            break                       # (left + cross there opens whatever sits in the next column)
        http('/pad.ps3?' + key)
        time.sleep(wait)
    for _ in range(10):
        time.sleep(1)
        if not in_game():
            pad_off()
            print('back on the XMB (PS menu)')
            return
    pad_off()
    try:
        http('/xmb.ps3$exit', 15)
    except Exception:
        pass                            # the connection drops while the title closes
    for _ in range(30):
        time.sleep(2)
        try:
            if not in_game():
                print('back on the XMB (webMAN exit)')
                return
        except Exception:
            pass
    print('still running')


# key scripts (keyq.h) for run: skip the intro, then One Player -> name OK -> Single Race ->
# ten times down to RACE -> Enter (Hometown, Corvette, the defaults)
SCRIPTS = {
    'menu': '10:01',
    'race': ','.join(['10:01', '32:1c', '36:1c', '40:1c'] + ['%d:d0' % t for t in range(44, 54)] + ['56:1c']),
}
# frame-rate benchmark: the same race, driven by the test autopilot (code 0x206: steers along the road,
# gas and brake) for 60 s from the countdown
SCRIPTS['bench'] = SCRIPTS['race'] + ',70:206+60'


def run(keys, times, prefix):
    """Launch the title with a key script (USER/keys.txt, which the port reads and removes), save
    frames at the given seconds after launch as <prefix>N.bmp, quit, fetch the log."""
    guard()
    put(USER + '/keys.txt', SCRIPTS.get(keys, keys).encode())
    started = False
    for attempt in range(2):            # after an EBOOT upload webMAN may still be busy and drop a press
        http('/play.ps3' + APP)
        time.sleep(6)
        print('launching NFS3 (pad: cross)')
        http('/pad.ps3?cross')
        t0 = time.time()
        time.sleep(1)
        pad_off()
        for _ in range(20):
            time.sleep(1)
            if in_game():
                started = True
                break
        if started:
            break
    if not started:
        delete(USER + '/keys.txt')
        raise SystemExit('the title did not start')
    for i, t in enumerate(float(x) for x in times.split(',') if x):
        time.sleep(max(0.0, t - (time.time() - t0)))
        try:
            gameshot('%s%d.bmp' % (prefix, i + 1))
        except SystemExit as e:
            print(e)
    quit_own()
    log()


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'status'
    if cmd == 'status':
        status()
    elif cmd == 'install':
        install()
    elif cmd == 'eboot':
        eboot()
    elif cmd == 'log':
        log()
    elif cmd == 'shot':
        shot(sys.argv[2])
    elif cmd == 'select':
        guard()
        http('/play.ps3' + APP)
    elif cmd == 'gameshot':
        gameshot(sys.argv[2])
    elif cmd == 'quit':
        quit_own()
    elif cmd == 'run':
        run(sys.argv[2], sys.argv[3], sys.argv[4])
    elif cmd == 'press':
        guard()
        http('/pad.ps3?' + sys.argv[2])
        time.sleep(1)
        pad_off()
    else:
        raise SystemExit(__doc__)
