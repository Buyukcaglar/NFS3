"""Imports a Need for Speed III PC disc (any release) as a game data source for the port.

usage:
  python -I tools/import_disc.py import <src>... [--name SHORT] [--language LANG] [--keep-image] [--replace]
                                        [--patch PATCH] [--out DIR]
  python -I tools/import_disc.py compare <game folder> [--ref DIR]       (default ref: _work/game)
  python -I tools/import_disc.py language <game folder> <english|german|french|spanish|italian|swedish>

<src> is a .7z holding a BIN/CUE (or an ISO), a .cue, a .bin, an .iso, or a folder (every .7z/.cue/.iso in it).
Each source gets its own new folder _work/editions/<short name>/ (the short name comes from the release name,
e.g. "europe_en-fr-de_sold-out-software_alt"; --name overrides it):
  raw/          what the .7z held (removed after a good import unless --keep-image)
  disc/         every file of the disc's ISO9660 filesystem (Joliet names when present), lower case
  game/         the playable folder, built like _work/game: the disc's fedata + gamedata, the Modern Patch
                files (_work/patch) on top, the port's renderer entry drivers/native, and nfs3.ini with
                ThrashDriver=native and Language=<--language, default english>
  edition.json  what the disc is: source, track mode, volume, languages (text, speech), exe hash, files

The data is read, never run: nothing from the disc or the archive is executed, 7-Zip only unpacks into the
edition's own empty folder, and every name taken from the disc is checked before it becomes a path.
--patch PATCH   the Modern Patch v1.6.1: its .7z archive or the folder it unpacks to (default _work/patch)
--out DIR       put the edition folders in DIR instead of _work/editions

Never commit or share _work (EA's data).
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WORK = os.path.join(ROOT, '_work')
EDITIONS = os.path.join(WORK, 'editions')
PATCH = os.path.join(WORK, 'patch')            # the Modern Patch v1.6.1, unpacked
REF_GAME = os.path.join(WORK, 'game')
SEVENZIP = r'C:\Program Files\7-Zip\7z.exe'
SYNC = b'\x00' + b'\xff' * 10 + b'\x00'
LANGS = ('english', 'german', 'french', 'spanish', 'italian', 'swedish')
TEXT_EXT = {'eng': 'english', 'ger': 'german', 'fre': 'french', 'spa': 'spanish', 'ita': 'italian', 'swe': 'swedish'}
KNOWN_EXE = {'b390be67925b2ad0857fc67dd6431ce68be597253eaa47c30789dc885a19d51b': 'retail 1.0 (Classics disc, _references/NFS3.iso)',
             '240a083a78ac3b836f0bdf3fe643a1c6568c12eefa5a186a2f6edd808596dca6': 'Modern Patch 1.6.1'}
NATIVE_THRASH_INI = b'[THRASH]\r\nFile=nativea.dll\r\nType=d3d\r\nFogSupport=1\r\n'
NATIVE_DLL = b'placeholder: the renderer is native code in the port\r\n'
# Written by the game at run time in _work/game (PC test runs): not part of an edition's data.
RUNTIME_FILES = re.compile(r'^(ghost\.gst|replay\.rp3|fedata/config/config\.dat.*|fedata/stats/carspecs/player\d\.spc)$')


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


# ------------------------------------------------------------------ disc image
class Image:
    """User data sectors of a data track: 2048-byte ISO, raw MODE1/2352, raw MODE2/2352 (XA form 1), MODE2/2336."""

    def __init__(self, path, cue_mode=None):
        self.f = open(path, 'rb')
        size = os.path.getsize(path)
        head = self.f.read(16)
        self.f.seek(16 * 2352)
        s16 = self.f.read(16)
        if head[:12] == SYNC or s16[:12] == SYNC:          # raw sectors: the sync pattern decides, not the cue
            self.size, self.mode = 2352, (s16 or head)[15]
            self.offset = 16 if self.mode == 1 else 24
        elif cue_mode == 'MODE2/2336' or (size % 2336 == 0 and size % 2048):
            self.size, self.mode, self.offset = 2336, 2, 8
        else:
            self.size, self.mode, self.offset = 2048, 1, 0
        self.label = '%s/%d' % ('MODE1' if self.mode == 1 else 'MODE2', self.size)
        if cue_mode and cue_mode.upper() != self.label:
            print('  note: cue says %s, the sectors are %s' % (cue_mode, self.label))
        self.form2 = 0

    def read(self, lba, count=1):
        out = []
        for i in range(count):
            self.f.seek((lba + i) * self.size)
            s = self.f.read(self.size)
            if self.size == 2352 and self.mode == 2 and s[18] & 0x20:   # XA form 2: no ISO9660 file data there
                self.form2 += 1
            out.append(s[self.offset:self.offset + 2048])
        return b''.join(out)


def iso_date(b):
    """7-byte directory record date -> POSIX time (UTC)."""
    y, mo, d, h, mi, s, tz = struct.unpack('6Bb', b)
    try:
        t = datetime.datetime(1900 + y, mo, d, h, mi, s, tzinfo=datetime.timezone(datetime.timedelta(minutes=15 * tz)))
        return t.timestamp()
    except (ValueError, OverflowError):
        return None


SAFE_NAME = re.compile(r'^[^\x00-\x1f<>:"/\\|?*]+$')


def safe(name):
    if not SAFE_NAME.match(name) or name in ('.', '..') or name.rstrip(' .') != name:
        raise SystemExit('refusing unsafe name on the disc: %r' % name)
    return name.lower()


class Iso:
    def __init__(self, img):
        self.img = img
        pvd = img.read(16)
        if pvd[1:6] != b'CD001' or pvd[0] != 1:
            raise SystemExit('no ISO9660 primary volume descriptor at sector 16')
        self.volume = pvd[40:72].decode('latin1').strip()
        self.created = pvd[813:830].decode('latin1')
        self.joliet = False
        root = pvd[156:190]
        for lba in range(17, 32):
            vd = img.read(lba)
            if vd[1:6] != b'CD001' or vd[0] == 255:
                break
            if vd[0] == 2 and vd[88:91] in (b'%/@', b'%/C', b'%/E'):
                self.joliet, root = True, vd[156:190]
                break
        self.root = root

    def name(self, raw):
        if self.joliet:
            n = raw.decode('utf-16-be', 'replace')
        else:
            n = raw.decode('latin1')
        n = n.split(';')[0]
        if not self.joliet and n.endswith('.'):
            n = n[:-1]
        return n

    def walk(self, rec=None, path=''):
        """Yields (relative path, is_dir, lba, size, mtime)."""
        rec = rec or self.root
        lba, size = struct.unpack_from('<I', rec, 2)[0], struct.unpack_from('<I', rec, 10)[0]
        data = self.img.read(lba, (size + 2047) // 2048)
        pos, pending = 0, {}
        while pos < size:
            n = data[pos]
            if n == 0:                                       # records never cross a sector: on to the next
                pos = (pos // 2048 + 1) * 2048
                continue
            r = data[pos:pos + n]
            pos += n
            nl = r[32]
            raw = r[33:33 + nl]
            if raw in (b'\x00', b'\x01'):
                continue
            flags = r[25]
            name = safe(self.name(raw))
            rel = path + '/' + name if path else name
            e_lba, e_size = struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0]
            if flags & 2:
                yield rel, True, e_lba, e_size, iso_date(r[18:25])
                yield from self.walk(r, rel)
            elif flags & 0x80 or rel in pending:             # multi-extent file: the parts in order
                pending.setdefault(rel, []).append((e_lba, e_size))
                if not flags & 0x80:
                    yield rel, False, pending.pop(rel), None, iso_date(r[18:25])
            else:
                yield rel, False, [(e_lba, e_size)], e_size, iso_date(r[18:25])

    def extract(self, out):
        n = total = 0
        for rel, is_dir, ext, size, mtime in self.walk():
            dst = os.path.join(out, *rel.split('/'))
            if is_dir:
                os.makedirs(dst, exist_ok=True)
                continue
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            if os.path.exists(dst):
                raise SystemExit('two disc files map to one name (case): ' + rel)
            with open(dst, 'wb') as f:
                for lba, sz in ext:
                    left = sz
                    while left:
                        k = min(left, 512 * 2048)
                        chunk = self.img.read(lba, (k + 2047) // 2048)[:k]
                        f.write(chunk)
                        lba += (k + 2047) // 2048
                        left -= k
                        total += k
            if mtime:
                os.utime(dst, (mtime, mtime))
            n += 1
        return n, total


def parse_cue(path):
    """[(bin path, mode)] for the data tracks of a cue sheet."""
    tracks, cur = [], None
    base = os.path.dirname(path)
    for line in open(path, encoding='latin1'):
        m = re.match(r'\s*FILE\s+"?(.+?)"?\s+\w+\s*$', line, re.I)
        if m:
            name = os.path.basename(m.group(1).replace('\\', '/'))     # only next to the cue
            cur = os.path.join(base, name)
            continue
        m = re.match(r'\s*TRACK\s+(\d+)\s+(\S+)', line, re.I)
        if m and m.group(2).upper() != 'AUDIO':
            tracks.append((cur, m.group(2).upper()))
    return tracks


# ------------------------------------------------------------------ edition
def short_name(src):
    stem = os.path.basename(src)
    stem = re.sub(r'\.(7z|cue|bin|iso)$', '', stem, flags=re.I)
    groups = re.findall(r'\(([^)]*)\)', stem)
    if not groups:
        return re.sub(r'[^a-z0-9]+', '-', stem.lower()).strip('-')
    return '_'.join(re.sub(r'[^a-z0-9]+', '-', g.lower()).strip('-') for g in groups)


def find_data(disc):
    """The folder holding both fedata and gamedata (names are lower case already)."""
    hits = []
    for dp, dn, fn in os.walk(disc):
        if 'fedata' in dn and 'gamedata' in dn:
            hits.append(dp)
    if not hits:
        return None
    return min(hits, key=lambda p: p.count(os.sep))


def describe(disc, data, iso, img):
    info = {'volume': iso.volume, 'volume_created': iso.created, 'joliet': iso.joliet, 'track': img.label}
    text = os.path.join(data, 'fedata', 'text')
    info['text_languages'] = sorted(TEXT_EXT[f.split('.')[-1]] for f in os.listdir(text)
                                    if f.startswith('text.') and f.split('.')[-1] in TEXT_EXT) if os.path.isdir(text) else []
    sp = os.path.join(data, 'gamedata', 'audio', 'speech')
    info['speech_languages'] = sorted(d for d in os.listdir(sp) if os.path.isdir(os.path.join(sp, d))) if os.path.isdir(sp) else []
    exe = os.path.join(data, 'nfs3.exe')
    if os.path.isfile(exe):
        h = sha256(exe)
        info['exe_sha256'], info['exe_size'] = h, os.path.getsize(exe)
        info['exe'] = KNOWN_EXE.get(h, 'unknown build')
        pe = open(exe, 'rb').read()
        off = struct.unpack_from('<I', pe, 0x3c)[0]
        info['exe_timestamp'] = datetime.datetime.fromtimestamp(struct.unpack_from('<I', pe, off + 8)[0],
                                                                datetime.timezone.utc).isoformat()
    info['top_level'] = sorted(os.listdir(disc))
    return info


MODERN_PATCH_EXE = '240a083a78ac3b836f0bdf3fe643a1c6568c12eefa5a186a2f6edd808596dca6'


def patch_folder(src, scratch):
    """The Modern Patch's files: src itself when it is a folder, else its .7z unpacked into scratch."""
    if os.path.isdir(src):
        folder = src
    else:
        if not src.lower().endswith('.7z') or not os.path.isfile(src):
            raise SystemExit('--patch: give the Modern Patch v1.6.1 .7z archive or its unpacked folder: ' + src)
        if os.path.exists(scratch):
            shutil.rmtree(scratch)
        os.makedirs(scratch)
        r = subprocess.run([SEVENZIP, 'x', '-y', '-bd', '-o' + scratch, '--', src], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode != 0:
            raise SystemExit('7-Zip failed on the patch (%d):\n%s' % (r.returncode, r.stdout[-2000:]))
        folder = scratch
    for dp, dn, fn in os.walk(folder):              # the folder that holds nfs3.exe (archives may nest one)
        for f in fn:
            if f.lower() == 'nfs3.exe':
                if sha256(os.path.join(dp, f)) != MODERN_PATCH_EXE:
                    raise SystemExit('%s is not the Modern Patch v1.6.1 nfs3.exe' % os.path.join(dp, f))
                return dp
    raise SystemExit('no nfs3.exe in the Modern Patch at ' + src)


def assemble(data, game, language, patch=PATCH):
    """_work/game's recipe: disc fedata + gamedata, Modern Patch on top, native renderer entry, nfs3.ini."""
    for top in ('fedata', 'gamedata'):
        shutil.copytree(os.path.join(data, top), os.path.join(game, top))
    for dp, dn, fn in os.walk(patch):
        rel_d = os.path.relpath(dp, patch)
        for name in fn:
            dst = os.path.join(game, rel_d.lower(), name.lower()) if rel_d != '.' else os.path.join(game, name.lower())
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            shutil.copy2(os.path.join(dp, name), dst)
    nat = os.path.join(game, 'drivers', 'native')
    os.makedirs(nat, exist_ok=True)
    open(os.path.join(nat, 'thrash.ini'), 'wb').write(NATIVE_THRASH_INI)
    open(os.path.join(nat, 'nativea.dll'), 'wb').write(NATIVE_DLL)
    set_ini(os.path.join(game, 'nfs3.ini'), ThrashDriver='native', Language=language)


def set_ini(path, **kv):
    """Sets keys in nfs3.ini, written as _work/game's: LF line ends, no final line end."""
    lines = open(path, encoding='latin1').read().splitlines()
    for k, v in kv.items():
        for i, line in enumerate(lines):
            if line.split('=')[0].strip().lower() == k.lower():
                lines[i] = '%s=%s' % (k, v)
                break
        else:
            lines.append('%s=%s' % (k, v))
    open(path, 'wb').write('\n'.join(lines).encode('latin1'))


def import_one(src, name=None, language='english', keep_image=False, replace=False, patch=PATCH, out=EDITIONS):
    src = os.path.abspath(src)
    name = name or short_name(src)
    if not re.match(r'^[a-z0-9][a-z0-9_.-]*$', name):
        raise SystemExit('bad short name: ' + name)
    dest = os.path.join(out, name)
    if os.path.exists(dest):
        if not replace:
            print('%s: already imported (%s); --replace to redo' % (name, dest))
            return dest
        shutil.rmtree(dest)
    os.makedirs(dest)
    print('%s <- %s' % (name, src))
    ext = os.path.splitext(src)[1].lower()
    unpacked = []
    if ext == '.7z':
        raw = os.path.join(dest, 'raw')
        os.makedirs(raw)
        r = subprocess.run([SEVENZIP, 'x', '-y', '-bd', '-o' + raw, '--', src], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode not in (0, 1):                   # 1: warnings (these archives carry a short tail)
            raise SystemExit('7-Zip failed (%d):\n%s' % (r.returncode, r.stdout[-2000:]))
        for dp, dn, fn in os.walk(raw):
            for f in fn:
                p = os.path.join(dp, f)
                if os.path.islink(p):
                    raise SystemExit('archive holds a link: ' + p)
                unpacked.append(p)
        cues = [p for p in unpacked if p.lower().endswith('.cue')]
        isos = [p for p in unpacked if p.lower().endswith('.iso')]
        if len(cues) + len(isos) != 1:
            raise SystemExit('expected one .cue or .iso in the archive, found: %s' % [os.path.basename(p) for p in unpacked])
        image = (cues or isos)[0]
    else:
        image = src
    if image.lower().endswith('.cue'):
        tracks = parse_cue(image)
        if not tracks:
            raise SystemExit('no data track in ' + image)
        bin_path, mode = tracks[0]
    else:
        bin_path, mode = image, None
    img = Image(bin_path, mode)
    iso = Iso(img)
    disc = os.path.join(dest, 'disc')
    os.makedirs(disc)
    n, total = iso.extract(disc)
    print('  %s, volume %r (%s), %d files, %.1f MB%s' % (img.label, iso.volume, 'Joliet' if iso.joliet else 'ISO9660',
                                                         n, total / 1048576, ', %d form-2 sectors' % img.form2 if img.form2 else ''))
    data = find_data(disc)
    if not data:
        archives = [os.path.relpath(os.path.join(dp, f), disc) for dp, dn, fn in os.walk(disc) for f in fn
                    if f.endswith(('.cab', '.z', '.zip', '.lzh', '.hdr'))]
        raise SystemExit('no fedata + gamedata folders on the disc; archives found: %s' % archives)
    info = describe(disc, data, iso, img)
    if language not in info['speech_languages']:
        print('  note: no %s speech on this disc (has %s)' % (language, info['speech_languages']))
    game = os.path.join(dest, 'game')
    assemble(data, game, language, patch)
    info.update({'name': name, 'source': os.path.basename(src), 'source_size': os.path.getsize(src),
                 'source_sha256': sha256(src) if os.path.isfile(src) else None, 'cue_mode': mode,
                 'data_folder': os.path.relpath(data, disc).replace(os.sep, '/'), 'language': language,
                 'imported_utc': datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
                 'game_files': manifest(game)})
    json.dump(info, open(os.path.join(dest, 'edition.json'), 'w'), indent=1)
    print('  text %s, speech %s, exe: %s' % (','.join(info['text_languages']), ','.join(info['speech_languages']), info.get('exe')))
    if unpacked and not keep_image:
        for p in unpacked:
            if p.lower().endswith('.cue'):
                shutil.copy2(p, os.path.join(dest, 'source.cue'))
        img.f.close()
        shutil.rmtree(os.path.join(dest, 'raw'))
    print('  game folder: %s' % game)
    return dest


# ------------------------------------------------------------------ compare
def manifest(folder):
    out = {}
    for dp, dn, fn in os.walk(folder):
        for f in fn:
            p = os.path.join(dp, f)
            rel = os.path.relpath(p, folder).replace(os.sep, '/').lower()
            out[rel] = [os.path.getsize(p), sha256(p)]
    return out


def kind(rel):
    if rel.startswith('gamedata/audio/speech/'):
        return 'speech'
    if rel.startswith('fedata/text/'):
        return 'font' if rel.endswith('.ffn') else 'text'
    if rel.endswith('.mad'):
        return 'movie'
    if rel.startswith('fedata/art/') or rel.endswith(('.qfs', '.fsh')):
        return 'art'
    if rel.endswith('.mnu'):
        return 'menu'
    return 'other'


def compare(game, ref=REF_GAME, quiet=False):
    a = {k: v for k, v in manifest(ref).items() if not RUNTIME_FILES.match(k)}
    b = {k: v for k, v in manifest(game).items() if not RUNTIME_FILES.match(k)}
    only_ref = sorted(set(a) - set(b))
    only_new = sorted(set(b) - set(a))
    diff = sorted(k for k in set(a) & set(b) if a[k][1] != b[k][1])
    res = {'same': len(set(a) & set(b)) - len(diff), 'differ': diff, 'missing': only_ref, 'extra': only_new}
    if not quiet:
        print('%s vs %s: %d identical, %d differ, %d missing, %d extra' % (game, ref, res['same'], len(diff), len(only_ref), len(only_new)))
        for label, lst in (('differ', diff), ('missing', only_ref), ('extra', only_new)):
            for k in lst:
                print('  %-7s %-6s %s%s' % (label, kind(k), k, '  (%d -> %d bytes)' % (a[k][0], b[k][0]) if label == 'differ' else ''))
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('import')
    p.add_argument('src', nargs='+')
    p.add_argument('--name')
    p.add_argument('--language', default='english', choices=LANGS)
    p.add_argument('--keep-image', action='store_true')
    p.add_argument('--replace', action='store_true')
    p.add_argument('--patch', default=PATCH, help='Modern Patch v1.6.1: .7z or folder (default _work/patch)')
    p.add_argument('--out', default=EDITIONS, help='folder for the editions (default _work/editions)')
    p = sub.add_parser('compare')
    p.add_argument('game')
    p.add_argument('--ref', default=REF_GAME)
    p = sub.add_parser('language')
    p.add_argument('game')
    p.add_argument('language', choices=LANGS)
    a = ap.parse_args()
    if a.cmd == 'compare':
        compare(a.game, a.ref)
        return
    if a.cmd == 'language':
        if not os.path.isfile(os.path.join(a.game, 'nfs3.ini')):
            raise SystemExit('no nfs3.ini in ' + a.game)
        set_ini(os.path.join(a.game, 'nfs3.ini'), Language=a.language)
        if not os.path.isdir(os.path.join(a.game, 'gamedata', 'audio', 'speech', a.language)):
            print('note: no %s speech in this folder: the game speaks English (the Modern Patch falls back)' % a.language)
        print('%s: Language=%s' % (a.game, a.language))
        return
    srcs = []
    for s in a.src:
        if os.path.isdir(s):
            srcs += sorted(os.path.join(s, f) for f in os.listdir(s) if f.lower().endswith(('.7z', '.cue', '.iso')))
        else:
            srcs.append(s)
    if a.name and len(srcs) > 1:
        raise SystemExit('--name needs a single source')
    os.makedirs(a.out, exist_ok=True)
    patch = patch_folder(os.path.abspath(a.patch), os.path.join(os.path.abspath(a.out), '_modern_patch'))
    failed = []
    for s in srcs:
        try:
            import_one(s, a.name, a.language, a.keep_image, a.replace, patch, os.path.abspath(a.out))
        except SystemExit as e:
            print('  FAILED: %s' % e)
            failed.append(s)
    if failed:
        print('%d of %d failed' % (len(failed), len(srcs)))
        sys.exit(1)


if __name__ == '__main__':
    main()
