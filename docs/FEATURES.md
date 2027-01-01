# Features (v1.4.1)

Everything here applies to every platform unless a platform is named.

## The game

- **The whole game.** All tracks and cars, Hot Pursuit (police chases), Single Race, Tournament,
  Knockout, Practice, replays and ghosts, the showcase and the car screens. It is the PC game with the
  Modern Patch v1.6.1, translated from its program, so handling, physics and AI are the original's.
- **Modern Patch v1.6.1 features** come with the translated program:
  - widescreen field of view (H+) with a centred horizon;
  - the HUD laid out per resolution;
  - Rear View Detail, Rear View Camera and the Fog setting;
  - rotating wheels and better models on the other cars, and mirrors that no longer vanish;
  - High car detail and the fixes for high-poly cars;
  - faster loading.
- **The highest graphics settings by default.** Every option starts on, high or full: View Distance,
  Car Detail, Horizon, Special Effects, Fog, Rear View.
- **Default cameras:** cameras 3 and 4 are Roof Cam and Bumper Cam. In the original game they were None.
- **Settings the consoles fix, whatever `nfs3.ini` says:**
  - textures up to 2048x2048;
  - no wait on the loading screen;
  - no PC screenshot tool (the consoles have their own).

## Picture

- **Native renderers:** RSX (PS3), GXM (PS Vita) and OpenGL 2.1 (Windows). They take the place of the
  game's 3D drivers.
- **Race resolution:** 1920x1080 on PS3 and 960x544 on PS Vita. On Windows the race is drawn at the
  screen's own resolution (for example 3840x2160 on a 4K screen; option `resolution`) and scaled to the
  window; the window can be resized, and Alt+Enter switches full screen.
- **Menus and movies** are drawn at 640x480, scaled to the screen and centred. The front end's art is
  smoothed where scaling would make it jagged.
- **Effects:**
  - fog (per vertex, as the DX7 renderer does);
  - additive light shafts and glows;
  - sky and horizon, tyre smoke, car reflections in the showroom.
- **Depth:** 24-bit depth, with no z-fighting.

## Sound

- The game's own mixer, played at 48 kHz on the consoles: engine, effects, speech and music.
- **Windows:** the game's D3D/EAX sound mode. The game's 3D sounds are played by the port, each placed
  between the speakers nearest its direction, on whatever Windows is set up for (stereo, quad, 5.1,
  7.1); the rest of the game's mix stays on the front pair. Nothing needs installing.

## Controls

- **PS3:** DUALSHOCK 3.
  - Analog steering on the left stick, or full lock with the D-pad's left and right in a race.
  - Analog gas (R2) and brake (L2).
  - Force feedback on the controller's two motors: collisions, surfaces, wheel forces.
  - Logitech steering wheels on USB (Driving Force EX, Pro and GT, G25, G27, G29) with force
    feedback: the game's centring and pull, vibrations and crash jolts turn the wheel.
- **PS Vita:** the built-in controls.
  - Gas on R, brake on square, handbrake and horn on the rear touch.
  - On a PlayStation TV with a DUALSHOCK 3 or 4, that controller rumbles.
- **Windows:**
  - the keyboard (the game's own keys);
  - the first game controller SDL finds, with the same layout as the PS3 and with rumble;
  - a steering wheel or joystick with its own driver, with force feedback through SDL's haptics
    (lock, strength, axes and buttons in `USER/port.txt`). The pedals are found from the first real
    values the wheel reports; combined pedals (one axis) work as gas and brake on that axis. Every wheel
    button can be bound in the Controllers screen, which shows the wheel or controller by its own name.
    As in the original, the wheel's whole turn (as its driver sets it) is the game's full lock;
    `wheel_rotation` keeps a wide range such as 900 degrees with full lock at `wheel_lock`.
    With a manual gearbox the car follows an H-shifter's lever (`wheel_gears`); a second between gears is neutral.
    The dashboard's steering wheel can turn as far as yours (`wheel_animation`).
    The rev lights of a Logitech G27, G29 or G923 (PlayStation version) show the engine speed (`wheel_lights`).
    A joystick that is not a wheel (a flight stick, a HOTAS) shows up to eight axes to the game, sliders
    included, each of which can be bound;
  - the mouse in the menus, as in the original PC game: the game's pointer follows the system's
    cursor, which is hidden over the picture; the buttons and the wheel work too.
- **Split screen:** the game's Two Players mode (Single Race, Hot Pursuit, Knockout,
  Tournament), one view above the other.
  - PS3: a second DUALSHOCK 3 drives player 2 (bottom view); player 1 keeps the first. The second
    controller can be connected any time.
  - Windows: two game controllers, connected when the game starts; or the keyboard for one player.
- **Remapping:** the game's Controllers menu can bind every action to any controller button, the D-pad
  or an analog axis. Pressing R2 or L2 there binds that trigger's own analog axis, so gas and brake can
  then be pressed together (the default binding is one combined pedal axis).
- **Player names:**
  - PS3 and PS Vita: typed with the system's on-screen keyboard.
  - Windows: typed with the keyboard.

## Port options

`USER/port.txt` (in the save folder below) holds the port's own options; the game keeps its own in
its menus. The file is written with explanations on the first start; delete it to get the defaults
back.

| Option | Values | Default |
|---|---|---|
| `antialias` | `0` off, `2`, `4` (Windows also `8`) samples; PS Vita `0` or `4` | Windows 4, PS3 0, PS Vita 4 |
| `mipmaps` | `1` smooth far textures, `0` as the original | 1 |
| `anisotropy` | `1` to `16` (not on PS Vita) | Windows 16, PS3 4 |
| `rumble` | `off`, `low`, `high` | high |
| `adhoc` (PS Vita) | `auto`, `on`, `off`: network play over wireless ad-hoc | auto |
| `resolution` (Windows) | `auto` (the screen's own) or `WIDTHxHEIGHT`, e.g. `1920x1080` | auto |
| `fullscreen` (Windows) | `1` starts in full screen, `0` in a window; Alt+Enter switches | 0 |
| `aspect` (PS3) | the TV's shape, `16:9` or `4:3`; also Options > Graphics > Screen Size in the game | 16:9 |
| `wheel_gears` (Windows) | an H-shifter's wheel button numbers from 0: 1st gear first, reverse last; `auto` knows Logitech's on a G29 or G923 (PlayStation version); `off` | auto |
| `wheel_animation` (Windows) | how far the dashboard's steering wheel turns lock to lock: `game` as the original (180 degrees, less at speed), `lock` as far as yours at full lock, or degrees (`40` to `1800`) | game |
| `wheel_effects` (Windows) | `auto`: the wheel plays the springs and vibrations itself; `constant`: the port works them out as one force, for a wheel that pulls to one side | auto |
| `wheel_lights` (Windows) | `1` a Logitech G27's, G29's or G923's (PlayStation version) rev lights show the engine speed, `0` leaves them off | 1 |
| `sound_3d` (Windows) | `1` offers the game's D3D/EAX sound mode, `0` hides it | 1 |
| `sound_channels` (Windows) | `0` as many speakers as Windows is set up for, or `2`, `4`, `6`, `8` | 0 |
| `language` | `game` (the game folder's `nfs3.ini`), `english`, `german`, `french`, `spanish`, `italian`, `swedish`: the game's text; speech follows where the game folder has it, else English | game |

With `rumble = high` the pad also rumbles from the race itself, on top of the game's own force
feedback: impacts and hard landings (large motor), tyre slip in skids and slides (small motor), and
jolts off the road. `low` halves the strength and keeps only the impacts.

## Saves

- **What is saved:** settings, records, player history, tournaments, knockouts, ghosts and replays.
- **Where:**
  - Windows: `USER` beside `nfs3.exe`; `%APPDATA%\NFS3` when that folder cannot be written to.
  - PS3: `/dev_hdd0/game/NFS300001/USRDIR/USER`.
  - PS Vita: `ux0:data/NFS3/USER`.
- **Game files are never written to,** so replacing the game files keeps the saves.

## Network play

- **LAN (the game's IPX mode):**
  - Every PC, PS3 and PS Vita running this port on one network sees the others' games, with nothing to
    set up.
  - Packets travel as UDP on ports 21800-21815.
- **Ad-hoc on PS Vita:** with no Wi-Fi access point connected (or `adhoc = on` in
  `USER/port.txt`), the IPX mode runs over the Vita's wireless ad-hoc instead, so nearby PS Vitas
  race each other with no router. Ad-hoc Vitas see only each other, not the LAN or the lobby. Not yet
  tried on hardware.
- **Online:**
  - Opening the IPX screen also joins this port's room in the [nfs3.xyz](https://nfs3.xyz) lobby,
    "NFS3 PS3/Vita/PC port". Players there race through the lobby's relay.
  - The port tells the lobby its own build tag. Browser players run a different program, and the lobby
    keeps different builds apart, as races between them would not stay in step.
  - Settings, in `USER/online.txt`:

    | Setting | What it does |
    |---|---|
    | `online=0` | LAN only |
    | `name=` | your name in the lobby |
    | `room=` | another room's code |
    | `password=` | that room's password |

- **TCP/IP mode** uses the system's sockets directly (on every platform).
- **Tested:** races between PCs, on the LAN and through the relay. Races with and between consoles use
  the same code but have not been tried yet.

## Game releases

- **Supported:** game folders made from these PC discs are accepted. The game's own text language and
  speech can be chosen with `import_disc.py language`.
  - Need for Speed III: Hot Pursuit, Classics;
  - USA/Asia (En,Es);
  - USA Walmart Edition;
  - USA Rerelease;
  - Europe (En,Es,Sv), with its Alt and Rerelease discs;
  - Europe (En,Fr,De) Rerelease 2001-06-14, plain and Alt;
  - Europe (En,Fr,De) Sold Out Software, plain and Alt.
- **Not supported:** the USA OEM "try before you buy" disc keeps its game files encrypted until
  purchase.
- **PC installations:** a folder with the Modern Patch v1.6.1 applied works, whichever 3D driver its
  `nfs3.ini` names. The port always uses its own renderer.

## Performance

| | Highest settings, View Distance Full |
|---|---|
| Windows | full speed (60 fps and more) |
| PS3 | about 43 fps; faster with a shorter View Distance |
| PS Vita | about 24-28 fps from v1.2 (about 17-18 fps in v1.1). Not yet 30 fps |

**How the speed comes:**
- The translated code is optimised by the recompiler:
  - registers and flags kept in local variables;
  - the x87 stack in local variables;
  - compares and branches fused into plain C comparisons;
  - float loads batched.
- Hot routines have native versions: the scenery transform, quad and triangle submission, the polygon
  flush and the bucket sort.

## Exit

- **Quit to System** returns to the XMB on PS3 and to LiveArea on PS Vita.
- **Quit Game** in the PS button menu also works on PS3.
