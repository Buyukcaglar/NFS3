Need for Speed III: Hot Pursuit - native Windows port, v1.4.1
https://github.com/Buyukcaglar/NFS3

This program is made from a translation of the game's own program. It contains none of the game's
data: you need your own copy of Need for Speed III: Hot Pursuit (a PC disc) and the free Modern Patch
v1.6.1 by VEG (https://veg.by/en/projects/nfs3/).

1. MAKE A GAME FOLDER (once)

   The game folder is the game with the Modern Patch v1.6.1 applied: nfs3.exe, nfs3.ini, fedata and
   gamedata. Make it either way:

   - From an installed game: install it in full from your disc, then unpack nfs3_modern_patch.7z into
     the game's folder, replacing files.
   - From the disc or a disc image (.cue/.bin, .iso, or a .7z holding one), with Python 3 and 7-Zip
     installed:
       python import_disc.py import "D:\images\nfs3.cue" --patch "C:\Downloads\nfs3_modern_patch.7z" --out "C:\NFS3"
     The game folder is then C:\NFS3\<release name>\game.

   The program checks that the folder's nfs3.exe is the Modern Patch's: an installed game without the
   patch shows a message saying so.

2. START THE GAME

   The first time, drag the game folder onto nfs3.exe, or start it with the folder as its argument:
       "C:\Ports\NFS3\nfs3.exe" "C:\NFS3\usa-asia_en-es\game"
   or let RecompLauncher (https://recomplauncher.com) do it: it reads recomplauncher.json and asks for
   the game folder.
   The folder is remembered (USER\gamefolder.txt): after that, double-click nfs3.exe.
   Or unpack this NFS3 folder into the game folder (so that it holds NFS3\nfs3.exe beside the game's
   own nfs3.exe, fedata and gamedata) and double-click NFS3\nfs3.exe: it finds the game by itself.

   Alt+Enter switches full screen; to start in it, add --fullscreen after the game folder or set
   fullscreen = 1 in USER\port.txt. The window can be resized. The race is drawn at the screen's own
   resolution (4K on a 4K screen) and scaled to the window; USER\port.txt can set another (resolution).

3. CONTROLS

   The game's own keyboard controls, and the first game controller found:
     left stick  steer            RT / LT   gas / brake
     A  handbrake   B  camera     Y / X     shift up / down
     LB  horn       RB  reset car D-pad down / up   spike strip / lights
     D-pad left / right  steer (full lock)
     Back  look behind            Start     pause
   The game's Controllers menu changes them: choose an action, then press the button, trigger or
   stick to use. Pressing RT or LT there binds that trigger's own axis, so gas and brake work together.
   Controllers rumble with the game's force feedback.
   The mouse works in the menus, as in the original PC game.

   Steering wheels (install the wheel's own driver): the wheel steers, the pedals are gas and brake,
   and the game's force feedback turns the wheel (its centring and pull, vibrations, crash jolts).
   The paddles shift; the other buttons follow the pad's layout (Logitech G29 / G920 order), and
   the Controllers menu changes them as for a controller: any wheel button can be chosen there (the
   game calls both pedals "Axis Z", but they are separate axes). Other joysticks (flight sticks,
   HOTAS) work the same way, and the Controllers menu can choose any of their axes, up to eight,
   sliders included.
   As in the original, the wheel's whole turn is the game's full lock: set how far it turns in its
   driver (Logitech G HUB: operating range). To keep a wide range such as 900 degrees, set
   wheel_rotation in USER\port.txt to it; the game's full lock is then at wheel_lock (default 270).
   Also there: wheel_force (strength, percent) and wheel_invert; the axes and buttons can be chosen
   there if they are not found by themselves. The Controllers menu shows the wheel by its own name.
   If the forces pull to one side or feel wrong, try wheel_effects = constant in USER\port.txt.
   The dashboard's steering wheel turns 180 degrees, as in the original: wheel_animation = lock turns
   it as far as yours, and wheel_animation = 900 (for example) that many degrees lock to lock.

   H-shifters: set Transmission to Manual for the car, and the car follows the lever; left between
   gears for a second it means neutral. Logitech's shifter on a G29 or G923 (PlayStation version) is found by
   itself, unless you have bound one of its gears in the Controllers menu. For others, add a line to
   USER\port.txt with the shifter's wheel button numbers, counted from 0, 1st gear first and reverse
   last: wheel_gears = 12, 13, 14, 15, 16, 17, 18. wheel_gears = off turns it off.
   Rev lights: those of a Logitech G27, G29 or G923 (PlayStation version) show the engine speed; the
   last one means shift up. wheel_lights = 0 in USER\port.txt leaves them off.

   3D sound: choose D3D/EAX in the game's audio options. The sounds the game places in 3D are then
   played around you, on every speaker Windows is set up for (stereo, quad, 5.1 or 7.1),
   as the original did with a 3D sound card; nothing needs installing. The music and the sounds the
   game mixes itself stay on the front speakers. With a new USER folder the game picks it by itself;
   Stereo and Dolby Surround are still there. USER\port.txt: sound_3d, sound_channels.

4. SAVES AND LOG

   Settings, records, tournaments, replays and ghosts are kept in the USER folder beside nfs3.exe,
   with the log (nfs3.log); in %APPDATA%\NFS3 when the program's own folder cannot be written to
   (for example under Program Files). The game folder is never written to. USER\port.txt holds the port's own
   options (resolution, anti-aliasing, filtering, rumble strength, wheels, text language), explained
   inside. A port.txt from an earlier version lacks the wheel lines: delete it to get them.

   To update, unzip the new version over the old folder, or copy the old USER folder into the new one.

5. NETWORK PLAY

   Pick IPX in the game's network menu. Every PC, PS3 and PS Vita running this port on your network
   finds the others' games (UDP ports 21800-21815). The same screen also joins this port's room in the
   nfs3.xyz lobby, where you can race other players of this port online. USER\online.txt changes it:
   online=0 for LAN only, name=, room=, password=.
   TCP/IP (Network (TCP)) is there too, for games between PCs by address.

NEEDS: Windows 10 or later (64-bit), a graphics card with OpenGL 2.1.

Need for Speed III: Hot Pursuit is (c) Electronic Arts. This project is unaffiliated with Electronic
Arts. The Modern Patch is by VEG. This project's code is under the MIT licence (LICENSE.txt); the
libraries it uses are listed in THIRD_PARTY_NOTICES.md and LICENSES\.

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
