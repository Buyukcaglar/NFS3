# NFS3 v1.3.5: steering wheel pedals

v1.3.5 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## Fixed

- **Steering wheel pedals** ([#11](https://github.com/Buyukcaglar/NFS3/issues/11), Windows): when
  Windows reported every axis of a wheel as 0 at first, the port took the pedals for a single gas /
  brake lever. The accelerator then braked at rest, the brake pedal did nothing, the Dead Zone screen
  showed Y, Z and Z rotation moving together, and in the Controllers screen any button or pedal bound
  "Axis Y". An axis that has read nothing but 0 now waits for its first real value, and the pedals
  are found from that. Combined pedals (one axis) still work as gas and brake on that axis. Tested
  with a simulated wheel that reports 0 at first, as the logs showed: reports from real wheels welcome.

The PS3 and PS Vita versions have no changes of their own; they are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.5-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.5-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.5-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
