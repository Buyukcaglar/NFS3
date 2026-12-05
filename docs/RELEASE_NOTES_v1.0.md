# NFS3 v1.0: first release

v1.0 is the first release of the native port of **Need for Speed III: Hot Pursuit**, with the Modern
Patch v1.6.1, for **Windows, PlayStation 3 and PS Vita**.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## What is in it

- **The whole game,** translated from the Modern Patch's `nfs3.exe` by this project's static
  recompiler: every track, car and mode, including Hot Pursuit, tournaments, knockouts, replays and
  ghosts.
- **Native renderers:**

  | Platform | Renderer | Race resolution |
  |---|---|---|
  | PS3 | RSX | 1920x1080 |
  | PS Vita | GXM | 960x544 |
  | Windows | OpenGL 2.1 | the window's size; Alt+Enter for full screen |

  All three keep the Modern Patch's widescreen view and HUD, with fog, light shafts, sky, horizon and
  tyre smoke.
- **Highest settings by default:** every graphics option starts at its highest. Cameras 3 and 4 are Roof
  Cam and Bumper Cam.
- **Controllers:**
  - DUALSHOCK 3 with analog steering, analog gas and brake, and rumble.
  - On PS Vita, its own controls with the rear touch.
  - On Windows, any SDL controller with rumble, plus the keyboard.
  - On the consoles, player names are typed with the system keyboard.
- **Network play:**
  - LAN races between PCs, PS3s and PS Vitas (IPX mode, nothing to set up).
  - Online races with other players of this port through the [nfs3.xyz](https://nfs3.xyz) lobby.
  - So far races have been tried between PCs only; console network play is untested.
- **Saves:** kept apart from the game files.
  - Windows: `USER` beside `nfs3.exe`.
  - PS3: `/dev_hdd0/game/NFS300001/USRDIR/USER`.
  - PS Vita: `ux0:data/NFS3/USER`.
- **Every US and European PC disc release** works as the game folder, as does a full PC installation with
  the patch. A disc image is turned into a game folder with `import_disc.py`.
- **Quit to System** returns to the XMB or LiveArea.

## Speed

| Platform | Highest settings, View Distance Full |
|---|---|
| Windows | full speed |
| PS3 | about 43 fps; a shorter View Distance is faster |
| PS Vita | about 17-18 fps (corrected 2026-12-05: "about 30 fps" was wrong; measured 55-58 ms a frame) |

## Files

| File | What it is |
|---|---|
| `NFS3-v1.0-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.0-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files. Guide: `README-PS3.txt` |
| `NFS3-v1.0-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
