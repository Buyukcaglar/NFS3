Need for Speed III: Hot Pursuit - native PlayStation 3 port, v1.4.0
https://github.com/Buyukcaglar/NFS3

NFS3-v1.4.0-PS3-NFS300001-nodata.pkg is the program only. It is made from a translation of the game's
own program and contains none of the game's data: you need your own copy of Need for Speed III: Hot
Pursuit (a PC disc) and the free Modern Patch v1.6.1 by VEG (https://veg.by/en/projects/nfs3/).

NEEDS: a PS3 with homebrew-enabled firmware (CFW or HEN) and a way to copy files to it (FTP, for
example webMAN's, or a USB stick and a file manager).

1. INSTALL THE PACKAGE

   Copy the .pkg to the PS3 and install it with Package Manager (Install Package Files). The game
   appears as "Need for Speed III: Hot Pursuit" under Game.

2. COPY THE GAME FILES (once)

   Make a game folder on a PC: the game with the Modern Patch v1.6.1 applied (see the README on the
   project page: from an installed game, or with import_disc.py from the disc). Copy these four from it
   to /dev_hdd0/game/NFS300001/USRDIR/GAME/ :
       nfs3.exe   nfs3.ini   fedata   gamedata
   (about 460 MB). Updating the package later keeps them.

3. CONTROLS (DUALSHOCK 3)

     left stick / D-pad  steer    R2 / L2   gas / brake (analog)
     cross  handbrake             circle  camera
     triangle / square  shift up / down
     L1  horn     R1  reset car   D-pad down / up  spike strip / lights
     Select  look behind          Start  pause
   The game's Controllers menu changes them: choose an action, then press the button, trigger or
   stick to use (R2 or L2 there binds that trigger's own axis, so gas and brake work together).
   The controller rumbles with the game's force feedback.
   Logitech steering wheels on USB (Driving Force EX, Pro and GT, G25, G27, G29 in PS3 mode): the
   wheel steers, the pedals are gas and brake, the paddles shift, and the game's force feedback turns
   the wheel. USER/port.txt: wheel_lock (degrees lock to lock, default 270), wheel_force (percent),
   wheel_invert, and wheel = off to leave the wheel alone.
   Player names are typed with the system keyboard.

4. GOOD TO KNOW

   - The race runs at 1920x1080 with the Modern Patch's widescreen view, all graphics options at their
     highest: about 43 fps; a shorter View Distance (Options) is faster.
   - 4:3 TV: set Options > Graphics > Screen Size to 4:3. The race, menus and films then keep their
     proportions: at 480 or 576 lines the picture fills the screen; at 720p and 1080p, whose signal is
     always 16:9, it is the middle of it with black borders at the sides.
   - Saves and the log (nfs3.log) are in /dev_hdd0/game/NFS300001/USRDIR/USER.
   - Network play: IPX in the game's network menu finds every PC, PS3 and PS Vita running this port on
     your network; the same screen joins this port's room in the nfs3.xyz lobby for online races.
   - Quit to System returns to the XMB.
   - Port options (anti-aliasing, filtering, rumble strength, wheels, text language) are in
     USER/port.txt, explained inside. One from an earlier version lacks the wheel lines: delete it to
     get them.
   - Split screen: Two Players in the game's menus, with a second controller for player 2.

Need for Speed III: Hot Pursuit is (c) Electronic Arts. This project is unaffiliated with Electronic
Arts. The Modern Patch is by VEG. This project's code is under the MIT licence; the package's
USRDIR/LICENSES lists the libraries it uses.

By Onur BUYUKCAGLAR, with Anthropic Claude AI assistance.
