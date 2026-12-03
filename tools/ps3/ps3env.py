"""Paths of the PS3 toolchain (PSDK3v2 portable + PSL1GHT source + scetool), shared with the NFSSE port.
C:\Projects\PS3Firmware is read-only: tools are called in place, nothing is written there.
Elsewhere, point to your own copies: NFS3_PS3DEV (the ps3dev folder holding ppu/bin), NFS3_PSL1GHT_SRC (the
PSL1GHT source tree) and NFS3_SCETOOL (scetool.exe, with its keys and data folders beside it)."""
import os

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
WORK = os.path.join(ROOT, '_work')
PS3FW = r'C:\Projects\PS3Firmware'
PS3DEV = os.environ.get('NFS3_PS3DEV') or os.path.join(PS3FW, 'tools', 'toolchains', 'psdk3v2-c920bc3-portable', 'extracted', 'ps3dev')
PSL1GHT_SRC = os.environ.get('NFS3_PSL1GHT_SRC') or os.path.join(PS3FW, 'tools', 'psl1ght-reference-20261014', 'source')
PSL1GHT_OUT = os.path.join(WORK, 'ps3', 'psl1ght')
SCETOOL = os.environ.get('NFS3_SCETOOL') or os.path.join(PS3FW, 'tools', 'scetool_keys', 'Release', 'scetool.exe')


def tool(name):
    return os.path.join(PS3DEV, 'ppu', 'bin', 'ppu-%s.exe' % name)


def env():
    e = dict(os.environ)
    e['PS3DEV'] = PS3DEV
    e['PSL1GHT'] = PSL1GHT_OUT
    kit = os.path.dirname(os.path.dirname(PS3DEV))      # MinGW runtime DLLs needed by cc1/as
    e['PATH'] = os.pathsep.join([os.path.join(kit, 'runtime', 'MinGW', 'bin'),
                                 os.path.join(kit, 'runtime-gcc', 'MinGW', 'bin'), os.path.join(PS3DEV, 'bin'),
                                 os.path.join(PS3DEV, 'ppu', 'bin'), e.get('PATH', '')])
    return e
