"""PS3 packaging: ELF -> sprx-linked ELF -> NPDRM EBOOT.BIN (scetool) -> PARAM.SFO + ICON0.PNG -> installable PKG.

Python ports of PSL1GHT's sprxlinker, ps3py/sfo.py and ps3py/pkg.py (debug/"free" package, as installed by
homebrew-enabled firmware). The PKG is written in two streaming passes, so the ~460 MB game data never has
to be held in memory. Adapted from the NFSSE port's script.

usage: python -I tools/ps3/package.py [--data DIR] [--no-data]     (normally called by build_ps3.py --package)
  --data DIR   game folder (default _work/game; an edition: _work/editions/<name>/game, tools/import_disc.py)
"""
import argparse
import hashlib
import os
import shutil
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(__file__))
from ps3env import ROOT, WORK, SCETOOL, tool, env  # noqa: E402

TITLE = 'Need for Speed III: Hot Pursuit'
TITLE_ID = 'NFS300001'
CONTENT_ID = 'UP0001-NFS300001_00-NFS3PS3NATIVE001'
APP_VER = '01.00'
OUT = os.path.join(WORK, 'ps3')
DEFAULT_DATA = os.path.join(WORK, 'game')      # disc fedata + gamedata with the Modern Patch applied
# Game data shipped in USRDIR/GAME: the patched executable (loaded as data by the runtime), its settings
# and the two data trees. The Windows renderer and sound DLLs are replaced by native code.
KEEP_TOP = {'NFS3.EXE', 'NFS3.INI', 'FEDATA', 'GAMEDATA'}
KEEP_DRIVERS = 'DRIVERS/NATIVE/'                 # the port's own renderer entry (thrash.ini + placeholder DLL)


# ------------------------------------------------------------------ sprxlinker
def sprx_link(path):
    with open(path, 'r+b') as f:
        b = bytearray(f.read())
        assert b[:4] == b'\x7fELF' and b[4] == 2 and b[5] == 2, 'expected a big-endian ELF64'
        b[7] = 102                                           # ELFOSABI_CELLLV2
        shoff, = struct.unpack_from('>Q', b, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from('>HHH', b, 0x3A)
        secs = []
        for i in range(shnum):
            name, typ, flags, addr, off, size = struct.unpack_from('>IIQQQQ', b, shoff + i * shentsize)
            secs.append([name, addr, off, size])
        stro = secs[shstrndx][2]

        def sname(s):
            e = b.index(0, stro + s[0])
            return b[stro + s[0]:e].decode()
        sec = {sname(s): s for s in secs}
        prx = sec.get('.sys_proc_prx_param')
        if not prx or bytes(b[prx[2]:prx[2] + 8]) != bytes.fromhex('000000281b434cec'):
            raise SystemExit('elf has no prx parameter section')
        stub, fnid = sec['.lib.stub'], sec['.rodata.sceFNID']
        n = stub[3] // 0x2C
        fnids = [struct.unpack_from('>I', b, stub[2] + k * 0x2C + 0x14)[0] for k in range(n)]
        for k in range(n):
            end = fnid[1] + fnid[3]
            for j in range(n):
                if j != k and fnids[k] <= fnids[j] < end:
                    end = fnids[j]
            struct.pack_into('>H', b, stub[2] + k * 0x2C + 6, (end - fnids[k]) // 4)
        opd = sec['.opd']
        for k in range(opd[3] // 24):
            o = opd[2] + 24 * k
            func, rtoc = struct.unpack_from('>QQ', b, o)
            struct.pack_into('>Q', b, o + 16, ((func << 32) | (rtoc & 0xFFFFFFFF)) & 0xFFFFFFFFFFFFFFFF)
        f.seek(0)
        f.write(b)


# ------------------------------------------------------------------ PARAM.SFO
def make_sfo(path):
    kv = [('APP_VER', APP_VER), ('ATTRIBUTE', 0), ('BOOTABLE', 1), ('CATEGORY', 'HG'),
          ('LICENSE', 'Native PS3 port of Need for Speed III: Hot Pursuit. Requires your own copy of the game.'),
          ('PARENTAL_LEVEL', 0), ('PS3_SYSTEM_VER', '03.5500'), ('RESOLUTION', 63), ('SOUND_FORMAT', 279),
          ('TITLE', TITLE), ('TITLE_ID', TITLE_ID), ('VERSION', APP_VER)]
    align = lambda n, a: (n + a - 1) & ~(a - 1)
    pad = {'TITLE': 0x80, 'LICENSE': 0x200, 'TITLE_ID': 0x10}
    ents, keys, vals = b'', b'', b''
    for k, v in kv:
        if isinstance(v, int):
            raw, typ, ln, pl = struct.pack('<I', v), 4, 4, 4
        else:
            raw = v.encode('utf-8') + b'\0'
            typ, ln, pl = 2, len(raw), align(len(raw), pad.get(k, 4))
            raw += b'\0' * (pl - ln)
        ents += struct.pack('<HBBIII', len(keys), 4, typ, ln, pl, len(vals))
        keys += k.encode('ascii') + b'\0'
        vals += raw
    keyoff = 20 + 16 * len(kv)
    valoff = align(keyoff + len(keys), 4)
    data = struct.pack('<IIIII', 0x46535000, 0x101, keyoff, valoff, len(kv)) + ents + keys
    data += b'\0' * (valoff - len(data)) + vals
    with open(path, 'wb') as f:
        f.write(data)


def make_icon(path):
    """ICON0.PNG is 320x176: the owner's artwork from tools/make_art.py when made, else a placeholder."""
    art = os.path.join(ROOT, '_work', 'art', 'ps3_icon0.png')
    if os.path.exists(art):
        shutil.copyfile(art, path)
        return
    ps = ("Add-Type -AssemblyName System.Drawing; $b=New-Object System.Drawing.Bitmap 320,176; "
          "$g=[System.Drawing.Graphics]::FromImage($b); $g.TextRenderingHint='AntiAlias'; "
          "$g.Clear([System.Drawing.Color]::FromArgb(255,16,16,24)); "
          "$f=New-Object System.Drawing.Font('Arial',40,[System.Drawing.FontStyle]::Bold); "
          "$s=New-Object System.Drawing.StringFormat; $s.Alignment='Center'; $s.LineAlignment='Center'; "
          "$r=New-Object System.Drawing.RectangleF 0,0,320,176; "
          "$g.DrawString('NFS III',$f,[System.Drawing.Brushes]::Gold,$r,$s); "
          "$b.Save('%s',[System.Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $b.Dispose()") % path
    subprocess.run([os.path.join(os.environ.get('SystemRoot', 'C:' + chr(92) + 'Windows'), 'System32', 'WindowsPowerShell', 'v1.0', 'powershell.exe'), '-NoProfile', '-Command', ps], check=True)


# ------------------------------------------------------------------ EBOOT.BIN
def make_eboot(elf, out):
    stripped = os.path.join(OUT, 'nfs3.stripped.elf')
    subprocess.run([tool('strip'), elf, '-o', stripped], env=env(), check=True)
    sprx_link(stripped)
    if os.path.exists(out):
        os.remove(out)
    if not os.path.exists(SCETOOL):
        make_eboot_wsl(stripped, out)
        return
    cmd = [SCETOOL, '--category=SELF', '--compress-data=TRUE', '--skip-sections=FALSE', '--key-revision=0A',
           '--program-auth-id=1010000001000003', '--program-vendor-id=01000002', '--program-type=NPDRM',
           '--self-app-version=0001000000000000', '--self-fw-version=0003005500000000', '--self-add-shdrs=TRUE',
           '--self-ctrl-flags=4000000000000000000000000000000000000000000000000000000000000002',
           '--self-cap-flags=00000000000000000000000000000000000000000000007B0000000100000000',
           '--np-license-type=FREE', '--np-app-type=EXEC', '--np-content-id=' + CONTENT_ID,
           '--np-real-fname=EBOOT.BIN', '--encrypt', stripped, out]
    r = subprocess.run(cmd, cwd=os.path.join(os.path.dirname(os.path.dirname(SCETOOL)), 'PS3'),
                       capture_output=True, text=True)
    ok = os.path.exists(out) and open(out, 'rb').read(4) == b'SCE\0'
    if r.returncode or not ok:
        print(r.stdout, r.stderr)
        raise SystemExit('scetool failed')
    print('EBOOT.BIN %d bytes' % os.path.getsize(out))


def make_eboot_wsl(stripped, out):
    """Without scetool: make_self_npdrm of the ps3toolchain in WSL (NFS3_WSL_SELF, default
    /usr/local/ps3dev/bin/make_self_npdrm), the same NPDRM EBOOT for the same content id."""
    def wslpath(p):
        p = os.path.abspath(p)
        return '/mnt/' + p[0].lower() + p[2:].replace(chr(92), '/')
    exe = os.environ.get('NFS3_WSL_SELF', '/usr/local/ps3dev/bin/make_self_npdrm')
    r = subprocess.run(['wsl', '-e', exe, wslpath(stripped), wslpath(out), CONTENT_ID], capture_output=True, text=True)
    ok = os.path.exists(out) and open(out, 'rb').read(4) == b'SCE\0'
    if r.returncode or not ok:
        print(r.stdout, r.stderr)
        raise SystemExit('make_self_npdrm (WSL) failed; set NFS3_SCETOOL to a scetool.exe with its keys instead')
    print('EBOOT.BIN %d bytes (make_self_npdrm in WSL)' % os.path.getsize(out))


# ------------------------------------------------------------------ PKG (port of ps3py/pkg.py, streaming)
def ctx_from(key16):
    return bytearray(key16[0:8] * 2 + key16[8:16] * 2 + b'\0' * 0x20)


class Crypt:
    """keystream block i = SHA1(ctx[0:0x38] || be64(counter + i))[0:16]"""
    def __init__(self, key16, start=0):
        c = ctx_from(key16)
        self.prefix = bytes(c[:0x38])
        self.ctr = start

    rest = b''          # unused keystream of a partly consumed block: calls may split data anywhere

    def run(self, data):
        need = len(data) - len(self.rest)
        n = max(0, (need + 15) // 16)
        p, c0, sha = self.prefix, self.ctr, hashlib.sha1
        ks = self.rest + b''.join(sha(p + ((c0 + i) & 0xFFFFFFFFFFFFFFFF).to_bytes(8, 'big')).digest()[:16]
                                  for i in range(n))
        self.ctr = (c0 + n) & 0xFFFFFFFFFFFFFFFF
        self.rest = ks[len(data):]
        ks = ks[:len(data)]
        if not data:
            return b''
        return (int.from_bytes(data, 'big') ^ int.from_bytes(ks, 'big')).to_bytes(len(data), 'big')


def pkg_items(root_files):
    """root_files: list of (pkg path, source path or None for a directory), in pkg.py order."""
    items = []
    for path, src in root_files:
        name = path.encode('utf-8')
        if src is None:
            items.append([name, None, 0, 0x80000004])
        elif path == 'USRDIR/EBOOT.BIN':
            sz = os.path.getsize(src)
            items.append([name, src, ((sz - 0x30 + 63) & ~63) + 0x30, 0x80000001])
        else:
            items.append([name, src, os.path.getsize(src), 0x80000003])
    return items


def walk_tree(entries):
    """pkg.py's getFiles order: per directory, files first, then each subdirectory (entry, then its contents).
    entries: dict pkg path -> source path (files only); directories are implied."""
    tree = {}
    for p, s in entries.items():
        node = tree
        parts = p.split('/')
        for d in parts[:-1]:
            node = node.setdefault(d + '/', {})
        node[parts[-1]] = s
    out = []

    def rec(node, prefix):
        for k in sorted(x for x in node if not x.endswith('/')):
            out.append((prefix + k, node[k]))
        for k in sorted(x for x in node if x.endswith('/')):
            out.append((prefix + k[:-1], None))
            rec(node[k], prefix + k)
    rec(tree, '')
    return out


def make_pkg(entries, out_path):
    items = pkg_items(walk_tree(entries))
    n = len(items)
    off = 0x20 * n
    for it in items:
        it.append(off)                                      # name offset
        off += (len(it[0]) + 15) & ~15
    for it in items:
        it.append(off)                                      # data offset
        off += (it[2] + 15) & ~15
    desc = b''.join(struct.pack('>IIQQII', it[4], len(it[0]), it[5], it[2], it[3], 0) for it in items)
    desc += b''.join(it[0] + b'\0' * (((len(it[0]) + 15) & ~15) - len(it[0])) for it in items)
    data_size = off
    CH = 1 << 22

    def file_chunks(it):
        if it[1] is None:
            return
        left = it[2]
        with open(it[1], 'rb') as f:
            while True:
                d = f.read(CH)
                if not d:
                    break
                yield d
                left -= len(d)
        padded = ((it[2] + 15) & ~15)
        real = os.path.getsize(it[1])
        if padded - real > 0:
            yield b'\0' * (padded - real)

    # pass 1: QA digest = SHA1(file data..., header with zero digest/content id, descriptors)
    qa = hashlib.sha1()
    for it in items:
        if it[1] is not None:
            with open(it[1], 'rb') as f:
                for d in iter(lambda: f.read(CH), b''):
                    qa.update(d)

    def header(content, digest, klic):
        h = struct.pack('>IIIIIIQQQ', 0x7F504B47, 1, 0xC0, 5, 0x80, n, data_size + 0x1A0, 0x140, data_size)
        return h + content.ljust(0x30, b'\0') + digest + klic
    qa.update(header(b'', b'\0' * 16, b'\0' * 16))
    qa.update(desc)
    digest = qa.digest()[:16]
    klic = Crypt(digest, 0xFFFFFFFFFFFFFFFF).run(b'\0' * 16)
    head = header(CONTENT_ID.encode('ascii')[:0x30], digest, klic)
    head_sha = hashlib.sha1(head).digest()[3:19]
    meta = struct.pack('>IIIIIIIIIIIHHIIIHH', 1, 4, 3, 2, 4, 5, 3, 4, 0xE, 4, 8, 0, 0, data_size, 5, 4, 0x1061, 0)
    meta_sha = hashlib.sha1(meta).digest()[3:19]
    pad_enc = Crypt(meta_sha).run(b'\0' * 0x30)
    pad_enc2 = Crypt(head_sha).run(pad_enc)
    tmp = out_path + '.part'
    with open(tmp, 'wb') as o:
        o.write(head + head_sha + pad_enc2 + meta + meta_sha + pad_enc)
        assert o.tell() == 0x140
        cr = Crypt(digest)
        o.write(cr.run(desc))
        done = 0
        for it in items:
            for d in file_chunks(it):
                o.write(cr.run(d))
                done += len(d)
        o.write(b'\0' * 0x60)
        assert o.tell() == data_size + 0x1A0, (o.tell(), data_size + 0x1A0)
    os.replace(tmp, out_path)
    print('%s: %d items, %.1f MB' % (out_path, n, os.path.getsize(out_path) / 1048576))


def game_files(data):
    out = {}
    for dp, dn, fn in os.walk(data):
        rel_d = os.path.relpath(dp, data).replace('\\', '/')
        rel_d = '' if rel_d == '.' else rel_d
        for f in fn:
            rel = (rel_d + '/' + f) if rel_d else f
            if rel.upper().startswith('FEDATA/CONFIG/') and rel.upper() != 'FEDATA/CONFIG/PLATCFG.DAT':
                continue                # settings written by PC test runs (the disc has none): never shipped
            if rel.upper().split('/')[0] in KEEP_TOP or rel.upper().startswith(KEEP_DRIVERS):
                out[rel] = os.path.join(dp, f)
    return out


def make(elf, data=DEFAULT_DATA, with_data=True):
    stage = os.path.join(OUT, 'pkgroot')
    if os.path.isdir(stage):
        shutil.rmtree(stage)
    os.makedirs(os.path.join(stage, 'USRDIR'))
    make_eboot(elf, os.path.join(stage, 'USRDIR', 'EBOOT.BIN'))
    make_sfo(os.path.join(stage, 'PARAM.SFO'))
    make_icon(os.path.join(stage, 'ICON0.PNG'))
    entries = {'ICON0.PNG': os.path.join(stage, 'ICON0.PNG'), 'PARAM.SFO': os.path.join(stage, 'PARAM.SFO'),
               'USRDIR/EBOOT.BIN': os.path.join(stage, 'USRDIR', 'EBOOT.BIN'),
               # licences of what is compiled in (mbedTLS: Apache-2.0, needs its text alongside)
               'USRDIR/LICENSES/THIRD_PARTY_NOTICES.md': os.path.join(ROOT, 'THIRD_PARTY_NOTICES.md'),
               'USRDIR/LICENSES/MBEDTLS_LICENSE.txt': os.path.join(ROOT, '_work', 'ext', 'mbedtls-3.6.8', 'LICENSE')}
    if with_data:
        g = game_files(data)
        if not any(k.upper() == 'NFS3.EXE' for k in g):
            raise SystemExit('nfs3.exe not found in ' + data)
        print('game data: %d files, %.1f MB' % (len(g), sum(os.path.getsize(v) for v in g.values()) / 1048576))
        for k, v in g.items():
            entries['USRDIR/GAME/' + k] = v
    name = '%s%s.pkg' % (CONTENT_ID, '' if with_data else '_nodata')
    make_pkg(entries, os.path.join(OUT, name))
    return os.path.join(OUT, name)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--elf', default=os.path.join(OUT, 'nfs3.elf'))
    ap.add_argument('--data', default=DEFAULT_DATA)
    ap.add_argument('--no-data', action='store_true')
    a = ap.parse_args()
    make(a.elf, a.data, not a.no_data)
