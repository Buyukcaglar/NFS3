# NFS3 v1.1: picture, rumble, split screen and ad-hoc

v1.1 of the native port of **Need for Speed III: Hot Pursuit**, with the Modern Patch v1.6.1, for
**Windows, PlayStation 3 and PS Vita**. It installs over v1.0 and keeps the game files and saves.

**The downloads contain no game data. You need your own copy of the game** (a PC disc) and the free
[Modern Patch v1.6.1 by VEG](https://veg.by/en/projects/nfs3/). Each release file comes with a guide
to making the game folder.

## New

- **Port options file:** `USER/port.txt` is written with explanations on the first start. Delete it to
  get the defaults back.
- **Texture filtering:** the game's textures now have mipmaps, so distant road and scenery no longer
  shimmer. Filtering is trilinear everywhere, with anisotropic filtering on Windows (16x) and PS3 (4x).
- **Anti-aliasing:**

  | Platform | Default | Option |
  |---|---|---|
  | Windows | 4x | off, 2x, 4x, 8x |
  | PS Vita | 4x | off, 4x |
  | PS3 | off (it costs frame rate) | 2x or 4x |

- **Rumble:**
  - A strength option: `rumble = off`, `low` or `high`.
  - New effects from the race itself: impacts and hard landings, tyre slip, and jolts off the road.
- **Split screen on PS3:** the game's Two Players mode (Single Race, Hot Pursuit, Knockout,
  Tournament) with a second DUALSHOCK 3 for player 2. On Windows it works with two controllers.
- **Ad-hoc on PS Vita:** with no Wi-Fi access point connected, the IPX network mode runs over wireless
  ad-hoc, so nearby PS Vitas can race with no router. Option: `adhoc = auto`, `on` or `off`. This has
  not yet been tried between two real PS Vitas, so reports are welcome.
- **On-screen keyboard:** it now closes by itself when the game's name field closes first.

## Speed

| Platform | Highest settings, View Distance Full |
|---|---|
| Windows | full speed |
| PS3 | about 43 fps; a shorter View Distance is faster |
| PS Vita | about 17-18 fps (corrected 2026-12-05: "about 30 fps" was wrong; measured 55-58 ms a frame). 4x anti-aliasing costs about 0.5 ms of GPU time |

## Files

| File | What it is |
|---|---|
| `NFS3-v1.1-Windows-x64.zip` | `NFS3/`: `nfs3.exe` with its DLLs, `README.txt`, `LICENSE.txt`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `recomplauncher.json`, `import_disc.py` |
| `NFS3-v1.1-PS3-NFS300001-nodata.pkg` | the PS3 package (title ID NFS300001) without the game files; installs over v1.0. Guide: `README-PS3.txt` |
| `NFS3-v1.1-PSVita-nodata.vpk` | the PS Vita package (title ID NFS300001) without the game files; installs over v1.0. Guide: `README-PSVita.txt` |
| `SHA256SUMS.txt` | SHA-256 of every file |

Full feature list: [FEATURES.md](https://github.com/Buyukcaglar/NFS3/blob/main/docs/FEATURES.md). Changes: [CHANGELOG.md](https://github.com/Buyukcaglar/NFS3/blob/main/CHANGELOG.md).

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
