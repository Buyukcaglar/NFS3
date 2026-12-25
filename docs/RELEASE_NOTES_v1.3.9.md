# NFS3 v1.3.9: rev lights, Controllers screen with a shifter

v1.3.9 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **Rev lights** ([#26](https://github.com/Buyukcaglar/NFS3/issues/26), Windows): the rev lights of a
  Logitech G27, G29 or G923 (PlayStation version) follow the engine speed. They come on one after the
  other; the last one lights where the game's own digital rev counter changes colour, its hint to shift
  up, and near the limiter they all flash. They work with a manual or automatic gearbox and go out in the
  pause menu. `wheel_lights = 0` in `USER\port.txt` leaves them off. The G923's Xbox version uses another
  protocol and isn't supported. Tested with a simulated wheel, not yet with a real one.

## Fixed

- **Controllers screen with a shifter** ([#28](https://github.com/Buyukcaglar/NFS3/issues/28), Windows):
  the screen no longer hangs when it is opened with an H-shifter's lever in gear, or with any other wheel
  or joystick button held. "Enter new control" ignores the gear the lever is already in and takes the one
  it is moved to.

The changes are for Windows; the PS3 and PS Vita versions are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.9-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.9-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.9-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
