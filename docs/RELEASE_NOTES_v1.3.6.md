# NFS3 v1.3.6: wheel steering, wheel names, IP addresses

v1.3.6 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## Fixed

- **Steering wheel lock** ([#17](https://github.com/Buyukcaglar/NFS3/issues/17), Windows): the port
  took every wheel to turn 900 degrees and put the game's full lock at 270, so a wheel set to turn
  less, or one that only turns 240 degrees such as the MOMO, reached full lock at 20 to 40 degrees. As
  in the original, the wheel's whole turn is now the game's full lock: set how far it turns in its
  driver (Logitech G HUB: operating range). To keep a wide range such as 900 degrees, set
  `wheel_rotation` in `USER\port.txt` to it; the game's full lock is then at `wheel_lock` (default
  270). A `port.txt` that still has the old default (900) gets the new one by itself; one you changed
  is kept.
- **Wheel names** (#17, Windows): the Controllers and Dead Zone screens show the wheel or controller
  by its own name (for example "Logitech G923 Racing Wheel") instead of "Controller", as the original
  does.
- **Typing a '.'** ([#18](https://github.com/Buyukcaglar/NFS3/issues/18)): the '.' key typed nothing
  in the game's text fields, so the IP address of a TCP/IP game could not be entered. The punctuation
  keys and the number pad's digits and '.' now type too.

The changes are for Windows; the PS3 and PS Vita versions are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.6-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.6-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.6-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
