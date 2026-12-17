# NFS3 v1.3.4: wheel buttons, remembered game folder

v1.3.4 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## Fixed

- **Steering wheel buttons** ([#11](https://github.com/Buyukcaglar/NFS3/issues/11), Windows): the
  R2 / L2 buttons, the shifter's gears and the buttons after them did nothing in the Controllers
  screen's "Enter new control", and the paddles counted as triangle and square. Every wheel button can
  now be bound, each with its own letter. The paddles still shift by default until they are bound to
  something. Tested with a simulated wheel, not yet on a real one: reports welcome.
- **Dead Zone screen** (#11, Windows): with a wheel whose pedals have their own axes, the Y axis stays
  still, as in the original.

## New

- **The game folder is remembered** (Windows): start once with the folder as the argument, or drag it
  onto `nfs3.exe`; after that a double-click is enough.

The PS3 and PS Vita versions have no changes of their own; they are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.4-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.4-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.4-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
