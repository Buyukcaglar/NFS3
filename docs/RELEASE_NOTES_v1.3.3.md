# NFS3 v1.3.3: wheel pedals, mouse, TCP/IP

v1.3.3 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## Fixed

- **Steering wheel pedals** ([#11](https://github.com/Buyukcaglar/NFS3/issues/11), Windows): on a
  real wheel the pedals were not found, because the wheel reports nothing at the moment it is opened.
  The accelerator then worked as half of a gas / brake lever and read 0 when fully pressed, and the
  Controllers screen could not bind the pedals. Now the pedals are found from the first values the
  wheel reports, a wheel that Windows also maps as a game controller uses its trigger axes, and
  combined pedals (one axis) work as gas and brake. `USER\nfs3.log` lists what was found;
  `wheel_gas` / `wheel_brake` in `USER\port.txt` still override it. Not yet tried on a real wheel:
  reports welcome.
- **TCP/IP network game** ([#13](https://github.com/Buyukcaglar/NFS3/issues/13)): Network (TCP) is no
  longer greyed out in Connect players (the port told the game the machine had no network). On every
  platform. TCP/IP races have not been tried yet; IPX (carried over UDP on the LAN) remains the
  tested way to play between PCs, PS3s and Vitas.

## New

- **Mouse in the menus** ([#12](https://github.com/Buyukcaglar/NFS3/issues/12), Windows): the game's
  own pointer follows the mouse, landing right under it at any resolution or window size; the buttons
  and the wheel work as in the original PC game. Keyboard and controller navigation are unchanged.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.3-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.3-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.3-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
