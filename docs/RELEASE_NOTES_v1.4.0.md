# NFS3 v1.4.0: 4:3 picture on PS3, wheel, joystick and full screen fixes on Windows

v1.4.0 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **4:3 picture** (PS3): Options > Graphics > Screen Size chooses 16:9 or 4:3. At 480 and 576 lines 4:3
  fills the screen; at 720p and 1080p it stands in the middle. Not tried on a real 4:3 TV yet.
- **The dashboard's steering wheel** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29), Windows): `wheel_animation` in `USER\port.txt` sets how
  far it turns: `lock` as far as your own wheel, or a number of degrees lock to lock.
- **Neutral with an H-shifter** (Windows): the lever left between gears for a second puts the car in neutral.
- **All eight joystick axes** ([#22](https://github.com/Buyukcaglar/NFS3/issues/22), Windows): both sliders of a flight stick or HOTAS can be bound too.
  The game's own screen only has the names X, Y and Z; `USER\nfs3.log` shows the real axis.
- **Start in full screen** ([#30](https://github.com/Buyukcaglar/NFS3/issues/30), Windows): `--fullscreen` or `--windowed` on the command line, or
  `fullscreen` in `USER\port.txt`.

## Fixed

- **Force feedback pulling to one side on rough ground** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29), Windows): the port kept sending the
  vibration again while it played, which some wheels' drivers turn into a steady pull. It is now sent only
  when it changes, in whole cycles.
- **Full screen errors** ([#30](https://github.com/Buyukcaglar/NFS3/issues/30), Windows): the options above were taken for the game folder, and a
  `resolution` the display can't show ended the program. An error that ends the program now opens a message.
- **`wheel_rotation`** (Windows) also works for wheels that Windows lists as joysticks, such as the PXN V99.

## Known issues

- **Freeze on entering a race** ([#20](https://github.com/Buyukcaglar/NFS3/issues/20), PS3): we could not reproduce it. If it happens, wait 40 seconds;
  `USER/nfs3.log` then says what the game was waiting for.
- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.
- The wheel and joystick changes were tested with simulated devices, not with real ones.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.4.0-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.4.0-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.4.0-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
