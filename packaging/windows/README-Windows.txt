SpartanPort for Windows
=======================

No game files are included. You need your own copy of the game (CUSA01623) as a folder
containing eboot.bin, sce_module and sce_sys. Tested title IDs: CUSA01623 and CUSA01715;
versions 01.00 and 01.02. Other builds may work, but are not guaranteed.

Requirements
- Windows 10 (1903 or newer) or Windows 11, 64-bit.
- A 64-bit processor with AVX: Intel Sandy Bridge (2011) or newer, AMD FX or newer. Sandy/Ivy
  Bridge and AMD FX run with emulated instructions (an "ISA:" log line; speed not measured yet).
  Older processors stop at start with a "STOP: this CPU lacks" line in the log.
- A graphics card with Vulkan 1.3 and an up-to-date driver.
  Nothing else: no Python is needed, and the libraries are inside this folder.

Starting
1. Extract this folder anywhere, for example C:\Games\spartanport-windows (not inside the zip).
2. Open "SpartanPort.exe". If Windows shows "Windows protected your PC", click More info,
   then Run anyway: the program is not digitally signed.
3. On the first start, "Initial setup" guides you in three steps. In Folders, click Browse...
   next to Game folder and select the folder with eboot.bin. Graphics card and Video can stay
   as they are. Click Finish.
4. On Home, click PLAY. The first start takes longer: it prepares the game and its shaders.
   Esc, or Circle on the controller, skips the shaders, which then compile while you play.

Everything can be changed later: the game folder on Game, resolution and frame rates on
Performance, the picture on Graphics. The launcher opens in English; change its language on
the Launcher page.
Patches and fixes are included and applied automatically: texture fix, skip videos with X, the
fix for walls that trap Kratos at high frame rates and a 120 FPS engine are on by default.
The startup black-screen fix is always requested, even with older saved patch lists. Each
patch applies only where its signature matches; a resolution patch replaces the texture fix.
The launcher has Home, Graphics, Performance, Game, Cheats, Controls, Trophies, Mods, Support and
Launcher pages. Click Save to keep pending changes before playing. Upscalers (FSR, TAA, XeSS) and
AMD FSR frame generation (2x, 3x, 4x) are off by default: Graphics -> Upscaling.

While playing
- F1 on the keyboard, or R3 + L2 on the controller, opens the port's menu: display, graphics,
  performance and its overlay, game, controls, audio and cheats. Up to 3.3.0 the key was Insert.
- Shaders that are still missing compile in the background while you play. Stutters,
  missing effects and short FPS drops can still happen the first time.
- Keyboard and mouse: WASD move, mouse or arrows camera, Space Cross, Left Shift Circle, left
  click Square, right click Triangle, Q/E L1/R1, R L2, Z/X L3/R3, F Rage of Sparta, 1/2/3/4
  weapons, Tab Options, P photo mode and Esc pause menu. Change them on the Controls page. On
  controllers without a touchpad, View opens pause and L1 + View opens photo mode.
- Free camera and Over The Shoulder camera (both off by default, on the Cheats page and in the
  port's menu): G or a tap of L3 switches the camera, T or a tap of R3 locks it on an enemy.
- New Game+: choose a difficulty already finished and the game asks how to start.
- Controls -> In-game button icons: Original (default), Match my controller, Xbox,
  Nintendo or Keyboard (your keyboard mapping's keys; also Match my controller without a gamepad).
  Generated copies do not change the game folder. Changing controllers needs a restart.

Next time
- "Play SpartanPort.exe" starts the game straight away with the saved settings. Make a
  desktop shortcut to it (Launcher -> Desktop shortcut), or add it to Steam with "Add a
  Non-Steam Game".
- Launcher -> Check for updates downloads and installs a new version. Saves and settings are
  kept.

Data
- Saves, shader cache and the log: user\ next to SpartanPort.exe (keep it when updating).
- Settings: spartanport.ini next to SpartanPort.exe, with the launcher's own options beside it.
- Generated files (prepared game image, patches): out\.

Problems
- Importing shadPS4 saves: see "Importing shadPS4 saves" in the project's README:
  https://github.com/FelipePrado0/SpartanPort#importing-shadps4-saves
  Destination: user\savedata\1\CUSA01623\ next to SpartanPort.exe, or
  <custom Saves folder>\savedata\1\CUSA01623\. RPCS3 saves are not compatible.
  Do not rename shadPS4's param.sfo to param.bin; the formats differ.
  The save screen lists the 512 newest saves and says how many older ones it leaves out.
- RTSS/Afterburner and ReShade must target bin\spartanport-probe.exe, not the launcher.
  Select Vulkan in the ReShade installer. Report the overlay versions if it still fails.
- Black screen at start: use the latest release, which includes the startup deadlock patch.
  If it persists, report the GPU, driver, game build and Support -> Log output. Clearing the
  shader cache is not a general fix and requires rebuilding it on the next launch.
- Shadows or objects look wrong or missing: turn off Performance -> GPU data -> Native renderer
  and start the game again. Report it with your log and the place in the game.
- Yellow/orange/white textures or wrong lighting: try disabling Performance -> GPU data ->
  Deferred GPU readbacks and restart. This workaround can cause stutters.
- Memory error (error 1450): increase the Windows page file. Win+R ->
  SystemPropertiesAdvanced -> Performance Settings -> Advanced -> Virtual memory Change ->
  set C: to 16384 MB initial, 24576 MB maximum -> Set -> OK, then restart your PC.
- The game does not open: check Support -> Log, and send user\last_run.log with your report.
  With a custom Saves folder, last_run.log is in that folder instead.
  Next to it, last_run.jsonl has the same lines with the time, level and area of each one, for
  tools and for telling which event came first; attach both files when you report a bug.
- Other known GPU, audio, crash and progress issues are tracked in the release notes and issues:
  https://github.com/FelipePrado0/SpartanPort/releases/latest
  https://github.com/FelipePrado0/SpartanPort/issues

Documentation and other platforms
- This text is maintained with the source; changes reach packaged copies in the next build.
- Links to other documentation and to the translated READMEs open the online repository and need
  an internet connection.
- What works, and how to turn it on: https://github.com/FelipePrado0/SpartanPort#what-works
- A Linux AppImage is also available on the Releases page. It requires Linux
  x86-64, glibc 2.39 or newer, AVX and Vulkan 1.3; see the project's README for instructions.

This project is not affiliated with Sony Interactive Entertainment or Santa Monica Studio.
God of War is a trademark of Sony Interactive Entertainment.
