# Need for Speed III: Hot Pursuit — native port for PlayStation 3, PS Vita and Windows

A native port of **Need for Speed III: Hot Pursuit** (1998) with the community **Modern Patch v1.6.1**,
for **PlayStation 3**, **PS Vita** and **Windows**. The game program is translated to C by this
project's own static recompiler. It runs natively with its own renderer, sound and controls. There is
no emulator and no Windows compatibility layer.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/).

![PS3, 1920x1080](https://raw.githubusercontent.com/Buyukcaglar/NFS3/media/screenshots/nfs3-ps3.png)

| PS Vita, 960x544 | PS3 |
|---|---|
| ![PS Vita](https://raw.githubusercontent.com/Buyukcaglar/NFS3/media/screenshots/nfs3-psvita.png) | ![PS3](https://raw.githubusercontent.com/Buyukcaglar/NFS3/media/screenshots/nfs3-ps3-2.png) |

## Versions

- **v1.4.1**, 2027-01-01: force feedback fix for PXN wheels on Windows (#29).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.4.1),
  [notes](docs/RELEASE_NOTES_v1.4.1.md).
- **v1.4.0**, 2026-12-31: a 4:3 picture on PS3; on Windows force feedback without a pull to one side (#29),
  full screen options (#30) and all eight joystick axes (#22).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.4.0),
  [notes](docs/RELEASE_NOTES_v1.4.0.md).
- **v1.3.9**, 2026-12-25: rev lights on Logitech wheels (#26), and the Controllers screen opens with a
  shifter in gear (#28), both on Windows.
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.9),
  [notes](docs/RELEASE_NOTES_v1.3.9.md).
- **v1.3.8**, 2026-12-22: on Windows the pause menu runs at the right speed and the race no longer
  speeds up after it (#25), and the car can follow an H-shifter's lever (#24).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.8),
  [notes](docs/RELEASE_NOTES_v1.3.8.md).
- **v1.3.7**, 2026-12-20: 3D sound (the game's D3D/EAX mode) with surround output on Windows (#19),
  every axis of a flight stick or HOTAS can be bound (#22), and the Windows version finds the game
  when unpacked into its folder (#21).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.7),
  [notes](docs/RELEASE_NOTES_v1.3.7.md).
- **v1.3.6**, 2026-12-18: steering wheels turn as in the original (#17), wheels and controllers shown
  by name, and '.' can be typed in IP addresses (#18).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.6),
  [notes](docs/RELEASE_NOTES_v1.3.6.md).
- **v1.3.5**, 2026-12-18: steering wheel pedals found again on wheels that report 0 at first (#11).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.5),
  [notes](docs/RELEASE_NOTES_v1.3.5.md).
- **v1.3.4**, 2026-12-17: every steering wheel button can be bound (#11), and the Windows version
  remembers the game folder.
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.4),
  [notes](docs/RELEASE_NOTES_v1.3.4.md).
- **v1.3.3**, 2026-12-15: wheel pedals found on real wheels (#11), the mouse in the menus on Windows
  (#12), TCP/IP network games no longer greyed out (#13).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.3),
  [notes](docs/RELEASE_NOTES_v1.3.3.md).
- **v1.3.2**, 2026-12-11: controls can be changed from the race's pause menu with a controller (#5).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.2),
  [notes](docs/RELEASE_NOTES_v1.3.2.md).
- **v1.3.1**, 2026-12-08: no more stripes on the road where headlights fall at night (#6, #8).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3.1),
  [notes](docs/RELEASE_NOTES_v1.3.1.md).
- **v1.3**, 2026-12-07: steering wheels with force feedback on Windows and PS3 (Logitech wheels
  on USB).
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.3),
  [notes](docs/RELEASE_NOTES_v1.3.md).
- **v1.2**, 2026-12-07: faster on PS Vita, controller remapping fixed, D-pad steering, the screen's
  own resolution on Windows (4K), a language option, and a clear message instead of a crash when the
  game folder's `nfs3.exe` is not the Modern Patch's.
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.2),
  [notes](docs/RELEASE_NOTES_v1.2.md).
- **v1.1**, 2026-12-03: anti-aliasing, mipmaps and anisotropic filtering, rumble strength and race
  rumble, split screen on PS3, ad-hoc on PS Vita.
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.1),
  [notes](docs/RELEASE_NOTES_v1.1.md).
- **v1.0**, 2026-12-03: Windows, PS3, PS Vita.
  [Release](https://github.com/Buyukcaglar/NFS3/releases/tag/v1.0),
  [notes](docs/RELEASE_NOTES_v1.0.md).

## What it does

- **Native screen sizes and widescreen:**
  - The race runs at 1920x1080 on PS3, 960x544 on PS Vita and at the screen's own resolution on Windows
    (4K on a 4K screen; option `resolution`).
  - It keeps the Modern Patch's widescreen field of view and HUD.
- **Graphics:**
  - Every Modern Patch graphics option works, and all of them start at their highest.
  - Fog, light shafts, sky and horizon, and tyre smoke are all drawn.
  - 32-bit colour and textures up to 2048x2048.
- **Controllers with analog steering and rumble:**
  - The DUALSHOCK 3 on PS3 and the built-in controls on PS Vita.
  - On Windows, any controller SDL knows, plus the keyboard.
- **Network play:**
  - LAN races between PCs, PS3s and PS Vitas, with nothing to set up.
  - Online races through the [nfs3.xyz](https://nfs3.xyz) lobby with other players of this port.
- **Saves:** settings, records, tournaments, replays and ghosts are kept apart from the game files.
- **Player names:** typed with the system keyboard on the consoles.
- **Releases:** works with the US, European and Classics PC discs (list in
  [docs/FEATURES.md](docs/FEATURES.md)).

Full list: [docs/FEATURES.md](docs/FEATURES.md).

| | Windows | PlayStation 3 | PS Vita |
|---|---|---|---|
| Resolution | window size (any) | 1920x1080 | 960x544 |
| Frame rate at the highest settings | full speed | about 43 fps (faster with a shorter View Distance) | about 24-28 fps from v1.2 (below 30 fps) |
| Needs | Windows 10 or later, OpenGL 2.1 | homebrew-enabled firmware (CFW or HEN) | HENkaku/Ensō |

## Install

Each release file comes with a short guide:

| Platform | File | Guide |
|---|---|---|
| Windows | `NFS3-v1.4.1-Windows-x64.zip` | `README.txt` inside |
| PS3 | `NFS3-v1.4.1-PS3-NFS300001-nodata.pkg` | `README-PS3.txt` |
| PS Vita | `NFS3-v1.4.1-PSVita-nodata.vpk` | `README-PSVita.txt` |

In short, every platform needs a **game folder**: the game with the Modern Patch v1.6.1 applied.

1. Make it either way:
   - **From a PC installation:** install the game in full, then unpack `nfs3_modern_patch.7z` into the
     game's folder, replacing files.
   - **From the disc or a disc image:** run `import_disc.py`, which is in the Windows zip and in this
     repository's `tools/`. It needs Python 3 and 7-Zip.
     ```
     python import_disc.py import "D:\images\nfs3.cue" --patch "C:\Downloads\nfs3_modern_patch.7z" --out "C:\NFS3"
     ```
     It writes the game folder to `C:\NFS3\<release name>\game`.
2. Point the port at the folder:
   - **Windows:** start `nfs3.exe "<game folder>"`, or let a launcher do it (below).
   - **PS3:** copy `nfs3.exe`, `nfs3.ini`, `fedata` and `gamedata` from the game folder to
     `/dev_hdd0/game/NFS300001/USRDIR/GAME/`.
   - **PS Vita:** copy the same four to `ux0:data/NFS3/GAME/`.

## Controls

| Action | PS3 (Windows controller) | PS Vita |
|---|---|---|
| Steer | left stick or D-pad left/right | left stick or D-pad left/right |
| Gas / brake | R2 / L2 (analog) | R / square |
| Handbrake | cross (A) | rear touch, right half |
| Shift up / down | triangle (Y) / square (X) | triangle / cross |
| Camera | circle (B) | circle |
| Horn / reset car | L1 / R1 | rear touch, left half / L |
| Spike strip / lights | D-pad down / up | D-pad down / up |
| Look behind | Select (Back) | Select |
| Pause | Start | Start |

The game's Controls menu can change all of these. On Windows the game's own keyboard controls work as
well. Alt+Enter switches full screen; `--fullscreen` on the command line or `fullscreen = 1` in
`USER/port.txt` starts in it.

## Play through a launcher (Windows)

- **[RecompLauncher](https://recomplauncher.com):** the release zip carries `recomplauncher.json`. The
  launcher asks for your game folder (the one with `nfs3.exe`, `fedata` and `gamedata`) and starts the
  port with it.
- **[sp00nznet's recomp-launcher](https://github.com/sp00nznet/recomp-launcher):** `launcher/launcher.json`
  and `launcher/setup.ps1` download the newest Windows release and point it at your game folder. To run
  the setup by hand:
  ```
  powershell -NoProfile -ExecutionPolicy Bypass -File launcher\setup.ps1 -Game "C:\NFS3\game"
  ```

## Linux (Wine)

There is no native Linux version. Two players report that the Windows version runs well under Wine
([#23](https://github.com/Buyukcaglar/NFS3/issues/23)). These are their steps; they have not been tested
for this project.

- **Lutris** (reported with v1.3.8 by jring123):
  1. Install Need for Speed III with Lutris's Wine installer "CD + Glide + Modern Patch". Its nGlide
     download failed for them, so they downloaded nGlide's setup by hand.
  2. Unpack the port's Windows zip into a new folder under `Program Files` of the same Wine prefix.
  3. Duplicate the game's entry in Lutris. In the copy, set the executable to the port's `nfs3.exe` and
     the argument to the installed game's folder, in quotes, for example
     `"C:\Program Files\Need For Speed III"`.
  4. If the race is not at your screen's resolution, set `resolution` in `USER/port.txt`, for example
     `resolution = 2560x1440`.
- **Bottles** (reported with v1.3.9 by CaptainCoward): start the port's `nfs3.exe` in a bottle with the
  game folder as its argument, for example `"C:/Program Files (x86)/NFS3/nfs3_modern_base_eng/"`.

## Build it yourself

[docs/BUILDING.md](docs/BUILDING.md) covers it: the recompiler, the Windows build and the PS3 and PS Vita
packages, with or without the game data inside.

## How it works

- **Recompiler:** `tools/lifter` reads the Modern Patch's `nfs3.exe` and writes C, one function per x86
  function.
- **Generated code:** the C keeps every guest memory access byte-order neutral, so the same code runs on
  the big-endian PS3.
- **Runtime:** `src/runtime` stands in for the 207 Windows functions the game calls (files, threads,
  timers, DirectInput, Winsock).
- **Native modules:** `src/thrash` and `src/sound` replace the game's renderer driver and sound DLL.
- **Platform layers:** `src/platform` holds the RSX (PS3), GXM (PS Vita) and OpenGL (Windows) renderers,
  plus each system's audio and input.
- **Hand-written routines:** a few hot game routines have native C versions in
  `src/runtime/native.c`. The translated code is kept beside each one as the fallback.

## Credits and licence

- **Code:** this project's own code is under the [MIT licence](LICENSE).
- **The game:** Need for Speed III: Hot Pursuit is © Electronic Arts. Its data and program are not
  part of this project, and this project is unaffiliated with Electronic Arts.
- **Modern Patch:** the Modern Patch is by VEG.
- **Other components:** [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [NOTICE.md](NOTICE.md)
  list them and what was used from them.

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Play with RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="40"></picture></a>
<a href="https://recompstore.com/dev/buyukcaglar"><img alt="RecompStore verified developer" src="https://recompstore.com/assets/press/verified-dark.svg" height="40"></a>
