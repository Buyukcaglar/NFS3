# NFS3 v1.3.7: 3D sound and surround, joystick axes, starting from the game folder

v1.3.7 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **3D sound and surround** ([#19](https://github.com/Buyukcaglar/NFS3/issues/19), Windows): the
  game's **D3D/EAX** sound mode is in its audio options again. The original sound driver offered it on
  sound cards with hardware DirectSound3D; the game then hands its positional sounds over as 3D sounds.
  The port now plays them itself, each placed between the speakers nearest its direction, on whatever
  Windows is set up for: stereo, quad, 5.1 or 7.1. The rest of the game's mix stays on the front
  speakers. Nothing needs installing (DirectSound wrappers such as DSOAL do not apply: the port does
  not use DirectSound). A new USER folder starts in this mode, as the original did on a 3D card;
  existing settings are kept. `USER\port.txt`: `sound_3d` (0 hides the mode), `sound_channels`
  (0 = as many speakers as Windows has, or 2, 4, 6, 8). The game sends no EAX effects itself (the
  reverb of Creative's cards came from their drivers); no reverb is added.
- **Starting from the game folder** ([#21](https://github.com/Buyukcaglar/NFS3/issues/21), Windows):
  unpack the zip's `NFS3` folder into the game folder and double-click `NFS3\nfs3.exe`: it finds the
  game by itself.

## Fixed

- **Joystick axes** ([#22](https://github.com/Buyukcaglar/NFS3/issues/22), Windows): a joystick that
  is not a wheel (a flight stick, a HOTAS) showed only its X axis and two axes taken for pedals. Its
  first six axes now reach the game as X, Y, Z, Rx, Ry and Rz and can be bound in the Controllers
  screen.

The changes are for Windows; the PS3 and PS Vita versions are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.7-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.7-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.7-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
