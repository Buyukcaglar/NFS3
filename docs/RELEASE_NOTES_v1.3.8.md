# NFS3 v1.3.8: pause menu speed, H-shifters

v1.3.8 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **H-shifter** ([#24](https://github.com/Buyukcaglar/NFS3/issues/24), Windows): with Transmission on
  Manual the car follows the lever of an H-shifter, reverse included; between gears it stays in the
  last one. Logitech's shifter on a G29 or G923 (PlayStation version) is found by itself, unless one of
  its gears is bound in the Controllers screen. For others, `wheel_gears` in `USER\port.txt` lists the
  shifter's wheel button numbers from 0, 1st gear first and reverse last, such as
  `wheel_gears = 12, 13, 14, 15, 16, 17, 18`. The game itself shifts one gear at a time, so skipping
  gears passes quickly through those between, and below a certain speed it holds a car in 3rd instead
  of a higher gear; the lever's gear follows once the car is faster. Tested with a simulated wheel, not yet with a real shifter.

## Fixed

- **Pause menu speed** ([#25](https://github.com/Buyukcaglar/NFS3/issues/25), Windows): while the
  race's pause menu was open the game's clock ran slow (at 60 Hz a little over half speed), and after
  closing it the race ran too fast for a moment while the clock caught up. Both are gone.

The changes are for Windows; the PS3 and PS Vita versions are released to keep the versions
together.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3.8-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3.8-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3.8-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
