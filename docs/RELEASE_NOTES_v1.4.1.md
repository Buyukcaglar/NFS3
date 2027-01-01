# NFS3 v1.4.1: force feedback fix for PXN wheels on Windows

v1.4.1 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1.
This version changes the **Windows** program only. The PS3 and PS Vita packages play as v1.4.0; there is no
need to update them.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the patch.
Each release file comes with a guide to making the game folder.

## Fixed

- **Force feedback still pulling to one side on rough ground with a PXN V99** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29)): the port sent the
  game's square-shaped vibration as a triangle wave. PXN's wheels say they can play that, but their
  Linux driver only ever sends them sine waves. The port now sends sine waves only.
- **`wheel_effects = constant`** in `USER\port.txt`: if a wheel still pulls or feels wrong, the port
  works all forces out itself and sends them as one.
- **Pedals on a joystick's second axis**: such a wheel read full gas or full brake all the time.

## Good to know

- **Updating**: your settings and saves are in the `USER` folder beside `nfs3.exe`. Unzip a new version over
  the old folder, or copy `USER` into the new one; a folder without it starts with a new `port.txt`.
- These changes were tested with a simulated wheel, not with a real one.

## Files

| Platform | File | Guide |
|---|---|---|
| Windows (10 or later, 64-bit) | `NFS3-v1.4.1-Windows-x64.zip` | `README.txt` inside |
| PS3 (CFW or HEN) | `NFS3-v1.4.1-PS3-NFS300001-nodata.pkg` | `README-PS3.txt` |
| PS Vita (HENkaku/Ensō) | `NFS3-v1.4.1-PSVita-nodata.vpk` | `README-PSVita.txt` |

`SHA256SUMS.txt` has the checksums.
