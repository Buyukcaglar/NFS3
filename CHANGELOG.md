# Changelog

## 1.4.1: 2027-01-01

Windows only; the PS3 and PS Vita versions play as v1.4.0.

- **Force feedback still pulling to one side on rough ground with a PXN V99** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29)): the port sent the
  game's square-shaped vibration as a triangle wave. PXN's wheels say they can play that, but their
  Linux driver only ever sends them sine waves. The port now sends sine waves only.
- **`wheel_effects = constant`** in `USER/port.txt`: if a wheel still pulls or feels wrong, the port
  works all forces out itself and sends them as one.
- **Pedals on a joystick's second axis**: such a wheel read full gas or full brake all the time.

## 1.4.0: 2026-12-31

- **Force feedback no longer pulls to one side on rough ground** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29), Windows): on gravel, wood
  and cobblestone the vibration could turn into a steady pull with some wheels' drivers, because the port kept
  sending it again while it played. It is now sent only when it changes, and always plays whole cycles.
- **The dashboard's steering wheel** ([#29](https://github.com/Buyukcaglar/NFS3/issues/29), Windows): `wheel_animation` in
  `USER/port.txt` sets how far it turns: `lock` as far as your own wheel at the game's full lock, or a
  number of degrees lock to lock. The default, `game`, is the original's 180 degrees, less at speed.
- **Neutral with an H-shifter** ([#24](https://github.com/Buyukcaglar/NFS3/issues/24), Windows): the lever left between gears for a second puts the
  car in neutral; a quicker shift goes straight to the next gear.
- **`wheel_rotation` for every wheel** (Windows): it had no effect on a wheel that Windows' game controller
  list does not know as one, such as the PXN V99.
- **4:3 picture** (PS3): Options > Graphics > Screen Size chooses 16:9 or 4:3 (`aspect` in
  `USER/port.txt`). At 480 and 576 lines 4:3 fills the screen; at 720p and 1080p it stands in the middle.
- **Full screen** ([#30](https://github.com/Buyukcaglar/NFS3/issues/30), Windows): `--fullscreen` and `--windowed` on the command line are no longer
  taken for the game folder, `fullscreen` in `USER/port.txt` chooses how the game starts, and a
  `resolution` the display can't show falls back to one it can.
- **Error messages** ([#30](https://github.com/Buyukcaglar/NFS3/issues/30), Windows): an error that ends the program opens a message window. Where the game folder can't
  be written, the saves go to `%APPDATA%\NFS3`.
- **All eight joystick axes** ([#22](https://github.com/Buyukcaglar/NFS3/issues/22), Windows): both sliders of a flight stick or HOTAS can be bound
  too, and Z and Rz stay themselves.
- **Freeze on entering a race** ([#20](https://github.com/Buyukcaglar/NFS3/issues/20), PS3): not reproduced. When no picture comes for 10 seconds,
  `USER/nfs3.log` now says what the game is waiting for.
- **Linux** ([#23](https://github.com/Buyukcaglar/NFS3/issues/23)): the README describes how players run the Windows version with Lutris and Bottles.

## 1.3.9: 2026-12-25

- **Rev lights** (#26, Windows): the rev lights of a Logitech G27, G29 or G923 (PlayStation version)
  follow the engine speed. The last one comes on where the game's own rev counter changes colour, and
  they all flash near the limiter. `wheel_lights = 0` in `USER\port.txt` leaves them off.
- **Controllers screen with a shifter** (#28, Windows): the screen no longer hangs when it is opened with
  an H-shifter's lever in gear, or with any other wheel or joystick button held. "Enter new control"
  ignores the gear the lever is already in and takes the one it is moved to.

## 1.3.8: 2026-12-22

- **Pause menu speed** (#25, Windows): while the race's pause menu was open the game's clock ran slow
  (at 60 Hz a little over half speed), and after closing it the race ran too fast for a moment while
  the clock caught up. Both are gone.
- **H-shifter** (#24, Windows): with Transmission on Manual the car follows the lever of an H-shifter,
  reverse included. Logitech's shifter on a G29 or G923 (PlayStation version) is found by itself; for
  others `wheel_gears` in `USER/port.txt` lists the shifter's buttons.

## 1.3.7: 2026-12-20

- **3D sound and surround** (#19, Windows): the game's D3D/EAX sound mode is offered again. The
  original sound driver offered it on cards with hardware DirectSound3D; the port now plays the game's
  3D sounds itself, each placed between the speakers nearest its direction, on whatever Windows is set
  up for (stereo, quad, 5.1, 7.1). Nothing needs installing. A new USER folder starts in this mode, as
  the original did on a 3D card. `USER/port.txt`: `sound_3d`, `sound_channels`. The game sends no EAX
  effects itself; no reverb is added.
- **Joystick axes** (#22, Windows): a joystick that is not a wheel (a flight stick, a HOTAS) showed only
  its X axis and two axes taken for pedals. Its first six axes now reach the game as X, Y, Z, Rx, Ry
  and Rz and can be bound in the Controllers screen.
- **Game folder** (#21, Windows): with no folder given or remembered, nfs3.exe uses its own folder or
  the one above it when the game is there, so the release's NFS3 folder unpacked into the game folder
  starts with a double-click.

## 1.3.6: 2026-12-18

- **Steering wheel lock** (#17, Windows): the port took every wheel to turn 900 degrees and put the
  game's full lock at 270, so a wheel set to turn less (or a MOMO, which turns 240) reached full lock
  at 20 to 40 degrees. As in the original, the wheel's whole turn is now the game's full lock;
  `wheel_rotation` in `USER/port.txt` keeps the old way for a wide range such as 900 degrees. A
  port.txt with the old default (900) gets the new one.
- **Wheel names** (#17, Windows): the Controllers and Dead Zone screens show the wheel or controller
  by its own name instead of "Controller".
- **Typing a '.'** (#18): the '.' key (and the other punctuation keys and the number pad) typed
  nothing in the game's text fields, so an IP address could not be entered to join a TCP/IP game.

## 1.3.5: 2026-12-18

- **Steering wheel pedals, again** (#11, Windows): v1.3.4 could take a wheel's pedals for a single
  gas / brake lever when Windows reported every axis as 0 at first, so the accelerator braked at rest,
  the brake did nothing, and in the Controllers screen any button bound "Axis Y". An axis that has
  read nothing but 0 now waits for its first real value, and the pedals are found from that.

## 1.3.4: 2026-12-17

- **Every steering wheel button can be bound** (#11, Windows): the R2 / L2 buttons, the paddles, the
  shifter's gears and the buttons after them register in the Controllers screen, each with its own
  letter. The paddles still shift by default until they are bound to something.
- **Dead Zone screen** (#11, Windows): with a wheel whose pedals have their own axes, the Y axis stays
  still, as in the original.
- **The game folder is remembered** (Windows): start once with the folder as the argument (or drag it
  onto `nfs3.exe`); after that a double-click is enough.

## 1.3.3: 2026-12-15

- **Steering wheel pedals** (#11): on a real wheel the pedals were not found (the wheel reports
  nothing when it is opened), so the accelerator became half of a gas / brake lever and read 0 when
  fully pressed. The pedals are now found from the first values the wheel reports, a wheel SDL maps
  as a controller uses its triggers' axes, and a fully pressed lever no longer wraps to 0.
- **Mouse in the menus** (#12, Windows): the game's pointer follows the mouse, and its buttons and
  wheel work, as in the original PC game.
- **TCP/IP network game** (#13): no longer greyed out in Connect players (the port told the game the
  PC had no network).

## 1.3.2: 2026-12-11

- **Controller remapping from the pause menu** (#5): the race's pause menu now works like the main
  menu's Controllers screen: any button, the D-pad, a stick or a trigger can be bound (it had kept
  only the button that opened the prompt).

## 1.3.1: 2026-12-08

- **Headlights at night** (#6, #8): no more stripes or flicker on the road where headlights (the
  player's and the other cars') light it, on every platform.

## 1.3: 2026-12-07

- **Steering wheels with force feedback** (#7). Windows: any wheel or joystick with its own driver,
  forces through the system's DirectInput (the game's centring and pull, vibrations and crash
  jolts on the wheel). PS3: Logitech wheels on USB (Driving Force EX, Pro and GT, G25, G27, G29).
  Options `wheel_lock`, `wheel_rotation` (Windows), `wheel_force`, `wheel_invert`, and the axes and
  buttons on Windows. Not yet tried with a real wheel.

## 1.2: 2026-12-07

- **PS Vita about 24-28 fps** (was about 17-18): drawing on a second core, profile-guided build with
  link-time optimisation.
- **Windows race resolution:** the screen's own (4K on a 4K screen), option `resolution`.
- **Text language option** `language` on every platform.
- **D-pad steering** in a race on every platform (#2).
- **Controller remapping fixed** (#5): any button, the D-pad, a stick or a trigger can be bound; a
  trigger binds its own analog axis, so gas and brake work together.
- **Wrong `nfs3.exe`** (not the Modern Patch's) gives a message instead of a crash (#3, #4).
- **PS Vita:** exact floating point (flush-to-zero off).
- **Distant trees:** no lines at the edges of far tree sprites.
- **PS3:** anti-aliasing costs almost no frame rate (tiled, compressed targets); still off by default.

## 1.1: 2026-12-03

- **Port options file** `USER/port.txt`, written with explanations on the first start (delete it to
  get the defaults back).
- **Texture filtering:** mipmaps for the game's textures, so far road and scenery no longer shimmer;
  trilinear filtering on every platform, anisotropic filtering on Windows (16x) and PS3 (4x).
- **Anti-aliasing:** 4x on Windows and PS Vita by default; 2x or 4x on PS3 as an option (off by
  default there, since it costs frame rate).
- **Split screen on PS3:** the game's Two Players mode with a second DUALSHOCK 3 for player 2 (also
  two controllers on Windows).
- **Ad-hoc on PS Vita:** the IPX network mode runs over wireless ad-hoc when no access point is
  connected (option `adhoc`), for races between nearby PS Vitas with no router.
- **On-screen keyboard:** closes by itself when the game's name field closes first.
- **Rumble:** strength option (`rumble = off`, `low` or `high`), and new effects from the race itself:
  impacts and hard landings, tyre slip, and jolts off the road.

## 1.0: first release, 2026-12-03

- **Platforms:** native port of Need for Speed III: Hot Pursuit with the Modern Patch v1.6.1, for
  Windows, PlayStation 3 and PS Vita.
- **Picture:**
  - 1920x1080 on PS3, 960x544 on PS Vita, any window size on Windows.
  - The Modern Patch's widescreen view, with every graphics option at its highest.
- **Controls:**
  - DUALSHOCK 3 with analog pedals and rumble.
  - PS Vita controls with the rear touch.
  - SDL controllers and the keyboard on Windows.
- **Network play:** LAN play between all ports, and online play through the nfs3.xyz lobby.
- **Saves** are kept apart from the game files.
- **Game folders:** every US and European PC disc release works, and `import_disc.py` makes the game
  folder.
- **Launchers:** RecompLauncher and sp00nznet's recomp-launcher.
