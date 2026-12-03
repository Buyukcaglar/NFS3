"""Fetch the third-party sources the build needs into _work/ext (not part of this repository).

  mbedTLS 3.6 LTS (Apache-2.0): TLS for the online lobby (wss://nfs3.xyz/net) on every platform.

The archive is checked against the SHA-256 the release publishes.

usage: python -I tools/fetch_deps.py
"""
import hashlib
import os
import tarfile
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..'))
EXT = os.path.join(ROOT, '_work', 'ext')
MBEDTLS = 'mbedtls-3.6.8'
BASE = 'https://github.com/Mbed-TLS/mbedtls/releases/download/%s/' % MBEDTLS


def get(url):
    req = urllib.request.Request(url, headers={'User-Agent': 'nfs3-port-build'})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def mbedtls():
    dst = os.path.join(EXT, MBEDTLS)
    if os.path.isdir(os.path.join(dst, 'library')):
        print(MBEDTLS, 'already in', dst)
        return dst
    os.makedirs(EXT, exist_ok=True)
    name = MBEDTLS + '.tar.bz2'
    sums = get(BASE + MBEDTLS + '-sha256sum.txt').decode()
    want = next(l.split()[0] for l in sums.splitlines() if l.strip().endswith(name))
    data = get(BASE + name)
    got = hashlib.sha256(data).hexdigest()
    if got != want:
        raise SystemExit('%s: SHA-256 %s, expected %s' % (name, got, want))
    path = os.path.join(EXT, name)
    with open(path, 'wb') as f:
        f.write(data)
    with tarfile.open(path) as t:
        for m in t.getmembers():               # keep everything inside EXT
            if os.path.isabs(m.name) or '..' in m.name.split('/'):
                raise SystemExit('unsafe path in archive: ' + m.name)
        t.extractall(EXT)
    os.remove(path)
    print(MBEDTLS, 'fetched to', dst)
    return dst


if __name__ == '__main__':
    mbedtls()
