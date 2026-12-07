# NFS3 v1.3: steering wheels with force feedback

v1.3 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over earlier versions and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **Steering wheels with force feedback** ([#7](https://github.com/Buyukcaglar/NFS3/issues/7)). The
  game's own force effects (the wheel's centring and pull, vibrations, crash jolts) turn the wheel.
  - **Windows:** any wheel or joystick with its own driver installed. The wheel steers, the pedals
    are gas and brake (found by their resting position), the buttons follow a Logitech G29 / G920
    layout with the paddles shifting. Forces go through SDL's haptics.
  - **PS3:** Logitech wheels on USB: Driving Force EX, Pro and GT, G25, G27, G29 (in PS3 mode).
    The DUALSHOCK 3 keeps its rumble.
  - **Options** in `USER/port.txt`: `wheel_lock` (the game's full lock in degrees, default 270),
    `wheel_rotation` (Windows: what the wheel's driver is set to, default 900), `wheel_force`
    (percent), `wheel_invert` (if the forces push the wrong way), `wheel = off` (PS3), and on Windows
    the axes and buttons if they are not found by themselves. A `port.txt` from an earlier version
    lacks these lines: delete it to get them, or add them by hand.
  - Not yet tried with a real wheel: reports on the issue are welcome, especially the force
    direction, the pedals and the button layout.

## Known issue

- **Online play through nfs3.xyz:** since 2026-12-04 the nfs3.xyz lobby admits only its own web page,
  so this port can't join its rooms. LAN play between all ports works.

## Files

| File | What it is |
|---|---|
| `NFS3-v1.3-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.3-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PS3.txt` |
| `NFS3-v1.3-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over earlier versions. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
