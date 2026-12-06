# NFS3 v1.2: faster on PS Vita, controller fixes, 4K, language option

v1.2 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over v1.0 and v1.1 and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **Faster on PS Vita:** about 24-28 fps at the highest settings, up from about 17-18 fps. Drawing now
  runs on a second core, and the build is profile-guided with link-time optimisation. It is still
  below 30 fps.
- **Windows at the screen's own resolution:** the race is drawn at the monitor's resolution, for
  example 3840x2160 on a 4K screen, and scaled to the window. In v1.1 it was always 1920x1080. The
  new option `resolution = auto` or `WIDTHxHEIGHT` (for example `1920x1080` on an older graphics card).
- **Text language option:** `language = english`, `german`, `french`, `spanish`, `italian` or
  `swedish` in `USER/port.txt`, on every platform. The default `game` keeps what the game folder's
  `nfs3.ini` says. Speech follows when the game folder has that language's speech, otherwise it is
  English.
- **D-pad steering:** in a race the D-pad's left and right steer at full lock, on every platform. The
  left stick still steers analog.

## Fixed

- **Controller remapping** ([#5](https://github.com/Buyukcaglar/NFS3/issues/5)): in the Controllers
  menu, an action chosen with the controller's A / cross button now takes any button, the D-pad, a
  stick or a trigger. Before, the prompt kept the A / cross press that opened it and ignored every
  other button. Pressing a trigger there binds its own analog axis, so gas and brake can be pressed
  together (the default binding stays one combined pedal axis).
- **Crash 2 seconds after start on Windows** ([#3](https://github.com/Buyukcaglar/NFS3/issues/3),
  [#4](https://github.com/Buyukcaglar/NFS3/issues/4)): it happens when the game folder's `nfs3.exe` is
  not the Modern Patch v1.6.1 one, for example an installed game without the patch. The program now
  checks the file first and says so in a message (in the log on the consoles) instead of crashing.
- **D-pad steering on PS3** ([#2](https://github.com/Buyukcaglar/NFS3/issues/2)): see above.
- **PS Vita:** floating point now behaves exactly as on the PC (the system's flush-to-zero mode is
  off for the game).
- **Distant trees:** thin lines at the edges of far tree sprites are gone.
- **PS3:** anti-aliasing now costs almost no frame rate (its render targets are tiled and
  compressed). It stays off by default.

## Speed

| Platform | Highest settings, View Distance Full |
|---|---|
| Windows | full speed |
| PS3 | about 43 fps; a shorter View Distance is faster |
| PS Vita | about 24-28 fps (about 17-18 fps in v1.1) |

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.2-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.2-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over v1.0 and v1.1. Guide: `README-PS3.txt` |
| `NFS3-v1.2-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over v1.0 and v1.1. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
