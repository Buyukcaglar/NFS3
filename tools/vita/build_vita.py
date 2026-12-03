"""Build the PS Vita port: compile the lifted code and runtime with VitaSDK's arm-vita-eabi-gcc, link,
make eboot.bin (vita-elf-create, vita-make-fself) and param.sfo (vita-mksfoex).

usage: python -I tools/vita/build_vita.py [--opt -O2] [--full [--data DIR]]
  --data DIR   game folder for the full VPK (default _work/game; an edition: _work/editions/<name>/game)
Needs _work/gen (tools/lifter/lift.py) and VitaSDK in _work/toolchain/vitasdk (snapshot 20261124.972.1 for
Windows with the libvita2d, zlib and libpng packages; copied from the NFSSE port's build folder).
Shaders: gfx_vita.c compiles its Cg programs on the console the first time (libshacccg.suprx) and caches
them in ux0:data/NFS3/shaders; GXP files put in _work/vita/shaders are built into the eboot instead.
Makes _work/vita/nfs3_update.vpk: the binary update (eboot, param.sfo, LiveArea), no game files. Once the
full VPK (--full: nfs3_full.vpk, game files in app0:GAME) has been installed, every later build ships as the
update VPK, installed over it in VitaShell; it must never carry or remove the game files.
"""
import argparse
import concurrent.futures as cf
import glob
import os
import struct
import subprocess
import sys
import zipfile
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
WORK = os.path.join(ROOT, '_work')
SDK = os.environ.get('NFS3_VITASDK') or os.path.join(WORK, 'toolchain', 'vitasdk')   # or your own VitaSDK
OUT = os.path.join(WORK, 'vita')

TITLE = 'Need for Speed III: Hot Pursuit'
SHORT_TITLE = TITLE                    # the name under the bubble: the full title (owner's request)
TITLE_ID = 'NFS300001'
APP_VER = '01.10'

MBEDTLS = os.path.join(ROOT, '_work', 'ext', 'mbedtls-3.6.8')   # tools/fetch_deps.py
SRCS = ['src/x86/x86.c', 'src/runtime/core.c', 'src/runtime/galloc.c', 'src/runtime/sched.c', 'src/runtime/win_kernel.c',
        'src/runtime/win_misc.c', 'src/runtime/win_sock.c', 'src/platform/net_bsd.c', 'src/online/online.c', 'src/online/tls.c', 'src/runtime/win_user.c', 'src/runtime/win_module.c', 'src/runtime/dinput.c', 'src/runtime/native.c',
        'src/thrash/thrash.c', 'src/sound/eacsnd.c', 'src/platform/keyq.c', 'src/runtime/autopilot.c',
        'src/platform/vita/plat_vita.c', 'src/platform/vita/gfx_vita.c', 'src/platform/vita/audio_vita.c',
        'src/platform/vita/input_vita.c', 'src/platform/vita/main_vita.c']
LIBS = ['-lSceDisplay_stub', '-lSceGxm_stub', '-lSceSysmodule_stub', '-lSceCtrl_stub', '-lSceTouch_stub', '-lSceAppMgr_stub',
        '-lSceAudio_stub', '-lSceCommonDialog_stub', '-lScePower_stub', '-lSceShaccCg_stub_weak', '-lSceKernelModulemgr_stub', '-lSceNet_stub', '-lSceNetCtl_stub', '-lScePspnetAdhoc_stub', '-lm']


def tool(name):
    for n in ('arm-vita-eabi-' + name, name):
        for ext in ('.exe', ''):
            p = os.path.join(SDK, 'bin', n + ext)
            if os.path.exists(p):
                return p
    raise SystemExit('VitaSDK tool missing: %s (expected in %s)' % (name, SDK))


def env():
    e = dict(os.environ)
    e['VITASDK'] = SDK
    e['PATH'] = os.path.join(SDK, 'bin') + os.pathsep + e.get('PATH', '')
    return e


def run(cmd):
    r = subprocess.run([str(c) for c in cmd], env=env(), capture_output=True, text=True)
    if r.returncode:
        sys.stderr.write(' '.join(str(c) for c in cmd)[:600] + '\n' + r.stdout[-4000:] + r.stderr[-4000:] + '\n')
    return r.returncode


def placeholder_bmp(path, w, h, size):
    """A 24-bit BMP with 'NFS III' in gold on dark (System.Drawing), until the owner supplies artwork."""
    ps = ("Add-Type -AssemblyName System.Drawing; $b=New-Object System.Drawing.Bitmap %d,%d; "
          "$g=[System.Drawing.Graphics]::FromImage($b); $g.TextRenderingHint='AntiAlias'; "
          "$g.Clear([System.Drawing.Color]::FromArgb(255,16,16,24)); "
          "$f=New-Object System.Drawing.Font('Arial',%d,[System.Drawing.FontStyle]::Bold); "
          "$s=New-Object System.Drawing.StringFormat; $s.Alignment='Center'; $s.LineAlignment='Center'; "
          "$r=New-Object System.Drawing.RectangleF 0,0,%d,%d; "
          "$g.DrawString('NFS III',$f,[System.Drawing.Brushes]::Gold,$r,$s); "
          "$b.Save('%s',[System.Drawing.Imaging.ImageFormat]::Bmp); $g.Dispose(); $b.Dispose()") % (w, h, size, w, h, path)
    subprocess.run([os.path.join(os.environ.get('SystemRoot', 'C:' + chr(92) + 'Windows'), 'System32', 'WindowsPowerShell', 'v1.0',
                                 'powershell.exe'), '-NoProfile', '-Command', ps], check=True)


def bmp_to_png8(bmp):
    """A BMP (24 or 32 bits, bottom-up) as an 8-bit palette PNG, which the Vita's LiveArea requires."""
    d = open(bmp, 'rb').read()
    off, w, h, bpp = struct.unpack_from('<I', d, 10)[0], struct.unpack_from('<i', d, 18)[0], struct.unpack_from('<i', d, 22)[0], struct.unpack_from('<H', d, 28)[0]
    bps = bpp // 8
    row = (w * bps + 3) & ~3
    pix = []
    for y in range(abs(h)):
        r0 = off + (abs(h) - 1 - y if h > 0 else y) * row
        pix.append([(d[r0 + x * bps + 2], d[r0 + x * bps + 1], d[r0 + x * bps]) for x in range(w)])
    shift = 0
    while len({(r >> shift, g >> shift, b >> shift) for line in pix for (r, g, b) in line}) > 256:
        shift += 1
    pal, index, raw = [], {}, bytearray()
    for line in pix:
        raw.append(0)
        for (r, g, b) in line:
            k = (r >> shift, g >> shift, b >> shift)
            if k not in index:
                index[k] = len(pal)
                pal.append((k[0] << shift, k[1] << shift, k[2] << shift))
            raw.append(index[k])

    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xFFFFFFFF)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, abs(h), 8, 3, 0, 0, 0)) +
            chunk(b'PLTE', b''.join(bytes(c) for c in pal)) + chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def frame(fid, text, attrs, style):
    """A LiveArea text frame."""
    return ('  <frame id="%s">\n    <liveitem>\n      <text %s>\n        <str %s>%s</str>\n      </text>\n'
            '    </liveitem>\n  </frame>\n' % (fid, attrs, style, text.replace('&', '&amp;')))


def display_version():
    """APP_VER as players read it: 01.00 -> v1.0, 01.23 -> v1.23"""
    major, minor = APP_VER.split('.')
    return 'v%d.%s' % (int(major), minor.rstrip('0') or '0')


def template():
    """The LiveArea card laid out like VitaShell's (style psmobile, gate on the right): the full name on one
    line at the bottom left (frame2; owner's request: 'Need for Speed III: Hot Pursuit' everywhere) and the
    version (frame4), as text over bg.png."""
    import datetime
    built = datetime.date.today().strftime('%Y-%m-%d')
    return ('<?xml version="1.0" encoding="utf-8"?>\n<livearea style="psmobile" format-ver="01.00" content-rev="1">\n'
            '  <livearea-background>\n    <image>bg.png</image>\n  </livearea-background>\n'
            '  <gate>\n    <startup-image>startup.png</startup-image>\n  </gate>\n'
            + frame('frame2', TITLE,
                    'valign="bottom" align="left" text-align="left" text-valign="bottom" line-space="3" word-wrap="off" ellipsis="on"',
                    'color="#ffffff" size="36" bold="on" shadow="on"')
            + frame('frame4', '%s (build %s)' % (display_version(), built),
                    'align="left" text-align="left" word-wrap="off" ellipsis="on"', 'size="18" color="#ffffff" shadow="on"')
            + '</livearea>\n')


GAME_TOP = {'NFS3.EXE', 'NFS3.INI', 'FEDATA', 'GAMEDATA'}   # what the port reads (as tools/vita/console.py uploads)
GAME_DRIVERS = 'DRIVERS/NATIVE/'
DEFAULT_DATA = os.path.join(WORK, 'game')      # disc fedata + gamedata with the Modern Patch applied


def game_files(src=DEFAULT_DATA):
    """{path in the game folder: file} for the files the port reads, from _work/game or another game folder."""
    files = {}
    for dp, dn, fn in os.walk(src):
        rel_d = os.path.relpath(dp, src).replace(os.sep, '/')
        rel_d = '' if rel_d == '.' else rel_d
        for name in fn:
            rel = (rel_d + '/' + name) if rel_d else name
            if rel.upper().startswith('FEDATA/CONFIG/') and rel.upper() != 'FEDATA/CONFIG/PLATCFG.DAT':
                continue                # settings written by PC test runs (the disc has none): never shipped
            if rel.upper().split('/')[0] in GAME_TOP or rel.upper().startswith(GAME_DRIVERS):
                files[rel] = os.path.join(dp, name)
    return files


def make_vpk(eboot, sfo, out, full=False, data=DEFAULT_DATA):
    """The VPK; full: with the game files in it (app0:GAME, which main_vita.c prefers), one install."""
    pics = {}
    for name, w, h, size, art in (('sce_sys/icon0.png', 128, 128, 22, 'vita_icon0.png'),
                                  ('sce_sys/livearea/contents/bg.png', 840, 500, 72, 'vita_bg.png'),
                                  ('sce_sys/livearea/contents/startup.png', 280, 158, 32, 'vita_startup.png')):
        art = os.path.join(ROOT, '_work', 'art', art)   # the owner's artwork (tools/make_art.py), else a placeholder
        if os.path.exists(art):
            pics[name] = open(art, 'rb').read()
            continue
        bmp = os.path.join(OUT, 'pic.bmp')
        placeholder_bmp(bmp, w, h, size)
        pics[name] = bmp_to_png8(bmp)
        os.remove(bmp)
    tmp = out + '.tmp'
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED, compresslevel=6, allowZip64=False) as z:
        z.write(eboot, 'eboot.bin')
        z.write(sfo, 'sce_sys/param.sfo')
        for k, v in pics.items():
            z.writestr(k, v)
        z.writestr('sce_sys/livearea/contents/template.xml', template())
        # licences of what is compiled in (mbedTLS: Apache-2.0, needs its text alongside)
        z.write(os.path.join(ROOT, 'THIRD_PARTY_NOTICES.md'), 'LICENSES/THIRD_PARTY_NOTICES.md')
        z.write(os.path.join(MBEDTLS, 'LICENSE'), 'LICENSES/MBEDTLS_LICENSE.txt')
        if full:
            for rel, path in sorted(game_files(data).items()):
                z.write(path, 'GAME/' + rel, compress_type=zipfile.ZIP_DEFLATED, compresslevel=1)
    os.replace(tmp, out)
    print('made %s (%.1f MB%s)' % (out, os.path.getsize(out) / 1048576,
                                   ', game files included' if full else '; binary update, no game files'))


def embed_shaders():
    """_work/vita/gxp_embed.c: the GXP files in _work/vita/shaders as a table for gfx_vita.c (empty when none)."""
    os.makedirs(OUT, exist_ok=True)
    out = os.path.join(OUT, 'gxp_embed.c')
    files = sorted(glob.glob(os.path.join(OUT, 'shaders', '*.gxp')))
    lines = ['/* made by tools/vita/build_vita.py */', 'typedef struct { const char *name; const unsigned char *data; unsigned size; } GxpFile;']
    for i, f in enumerate(files):
        data = open(f, 'rb').read()
        lines.append('static const unsigned char g%d[] __attribute__((aligned(16))) = {%s};' % (i, ','.join(str(b) for b in data)))
    lines.append('const GxpFile gxp_embedded[] = {')
    for i, f in enumerate(files):
        lines.append('    {"%s", g%d, %d},' % (os.path.basename(f), i, os.path.getsize(f)))
    lines.append('    {0, 0, 0}};')
    text = '\n'.join(lines) + '\n'
    if not os.path.exists(out) or open(out).read() != text:
        open(out, 'w').write(text)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--opt', default='-O2')
    ap.add_argument('--full', action='store_true', help='also make nfs3_full.vpk, with the game files in it')
    ap.add_argument('--data', default=DEFAULT_DATA, help='game folder for --full (default: _work/game)')
    a = ap.parse_args()
    if not os.path.isfile(os.path.join(a.data, 'nfs3.exe')):
        raise SystemExit('nfs3.exe not found in ' + a.data)
    # -ffp-contract=off: no fused multiply-add, the arithmetic stays the x86 program's
    flags = [a.opt, '-std=gnu99', '-mcpu=cortex-a9', '-mfpu=neon', '-mthumb', '-fno-strict-aliasing', '-fwrapv',
             '-ffp-contract=off', '-w', '-I' + os.path.join(ROOT, 'src', 'x86'), '-I' + os.path.join(ROOT, 'src', 'runtime'),
             '-I' + os.path.join(ROOT, 'src', 'thrash'), '-I' + os.path.join(ROOT, 'src', 'platform'),
             '-I' + os.path.join(ROOT, 'src', 'online'), '-I' + os.path.join(MBEDTLS, 'include'),
             '-DMBEDTLS_USER_CONFIG_FILE="tls_config.h"']
    gen_flags = ['-include', os.path.join(ROOT, 'src', 'x86', 'x86_trace.h')]
    obj = os.path.join(OUT, 'obj' + a.opt.replace('-', '_'))
    os.makedirs(obj, exist_ok=True)
    gen = sorted(glob.glob(os.path.join(WORK, 'gen', 'nfs3_*.c')))
    if not gen:
        raise SystemExit('_work/gen is empty: run tools/lifter/lift.py first')
    tls = sorted(glob.glob(os.path.join(MBEDTLS, 'library', '*.c')))
    if not tls:
        raise SystemExit('mbedTLS missing: run tools/fetch_deps.py first')
    srcs = gen + [os.path.join(ROOT, s) for s in SRCS] + [embed_shaders()] + tls
    hdr_t = max(os.path.getmtime(h) for h in glob.glob(os.path.join(ROOT, 'src', '**', '*.h'), recursive=True))
    hdr_t = max([hdr_t] + [os.path.getmtime(h) for h in glob.glob(os.path.join(WORK, 'gen', '*.h'))])
    jobs, objs = [], []
    for s in srcs:
        o = os.path.join(obj, ('mbed_' if s in tls else '') + os.path.basename(s)[:-2] + '.o')
        objs.append(o)
        if not os.path.exists(o) or os.path.getmtime(o) < max(os.path.getmtime(s), hdr_t):
            jobs.append((s, o))
    gcc = tool('gcc')
    fails = 0

    def comp(j):
        extra = gen_flags if j[0] in gen else []
        return run([gcc] + flags + extra + ['-c', j[0], '-o', j[1]])
    with cf.ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
        for (s, o), rc in zip(jobs, ex.map(comp, jobs)):
            if rc:
                fails += 1
                print('compile failed:', s)
    if fails:
        raise SystemExit(1)
    elf = os.path.join(OUT, 'nfs3.elf')
    rsp = os.path.join(OUT, 'objs.rsp')
    with open(rsp, 'w') as f:
        f.write('\n'.join('"%s"' % o.replace('\\', '/') for o in objs))
    link = [gcc, '-mcpu=cortex-a9', '-mfpu=neon', '-mthumb', '-Wl,-q', '-Wl,--gc-sections', '-o', elf, '@' + rsp]
    if run(link + LIBS):
        raise SystemExit('link failed')
    print('built %s (%d compiled)' % (elf, len(jobs)))
    velf, eboot, sfo = os.path.join(OUT, 'nfs3.velf'), os.path.join(OUT, 'eboot.bin'), os.path.join(OUT, 'param.sfo')
    if run([tool('vita-elf-create'), elf, velf]):
        # vita-elf-create appends its module data (a few KB) after the code segment; when the code ends
        # just short of the 64 KB boundary where the data segment starts, there is no room and the tool
        # crashes (the Windows build silently, heap corruption). 4 KB more read-only data moves the data
        # segment to the next boundary.
        pad_c, pad_o = os.path.join(OUT, 'pad.c'), os.path.join(OUT, 'pad.o')
        with open(pad_c, 'w') as f:
            f.write('__attribute__((used)) const char nfs3_segment_pad[4096] = { 1 };\n')
        if run([gcc] + flags + ['-c', pad_c, '-o', pad_o]) or run(link + ['-Wl,--undefined=nfs3_segment_pad', pad_o] + LIBS):
            raise SystemExit('link failed')
        print('relinked with a 4 KB pad after the code segment')
        if run([tool('vita-elf-create'), elf, velf]):
            raise SystemExit('vita-elf-create failed')
    if run([tool('vita-make-fself'), '-s', '-c', velf, eboot]):
        raise SystemExit('vita-make-fself failed')
    if run([tool('vita-mksfoex'), '-s', 'TITLE_ID=' + TITLE_ID, '-s', 'APP_VER=' + APP_VER, '-s', 'STITLE=' + SHORT_TITLE,
            '-d', 'ATTRIBUTE2=12', TITLE, sfo]):
        raise SystemExit('vita-mksfoex failed')
    print('made %s (%.1f MB), %s' % (eboot, os.path.getsize(eboot) / 1048576, sfo))
    make_vpk(eboot, sfo, os.path.join(OUT, 'nfs3_update.vpk'))
    if a.full:
        make_vpk(eboot, sfo, os.path.join(OUT, 'nfs3_full.vpk'), full=True, data=a.data)


if __name__ == '__main__':
    main()
