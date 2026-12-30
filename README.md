# DCS-TouchyVR

VR quality-of-life tools for DCS World, in one OpenXR layer and one script. Files and logs use the project's first name, GazeRadio.

- **Radio menu** you operate by looking at it
- **Floating CDU** for the A-10C II, pushed with your tracked fingers
- **Cockpit touch**: buttons, switches and knobs with bare hands (A-10C II, F/A-18C, F-16C, JF-17)
- **HUD and helmet lines** in a thin greenish cyan (A-10C, F/A-18C, F-16C), in VR and on a flat screen
- **Picture filter**: clarity, sharpness, softer highlights and whites
- **Texture shrinker** that saves video memory
- **Performance recording**

## Before you install

- Developed and flown on one PC: DCS 2.9.34, Windows 11, Quest 3 through Virtual Desktop (VDXR), RTX 5070. Other headsets and runtimes are untested.
- Cockpit touch and the CDU need a headset and runtime that offer OpenXR hand tracking.
- Apart from two options (`flat`, `radiopanel`), everything goes into Saved Games plus one entry in the registry's list of OpenXR layers.
  The HUD, shrinker and picture features change what DCS draws in memory. Whether a server accepts that is up to the server.
- Not affiliated with or endorsed by Eagle Dynamics. Use at your own risk.

## Install

1. Download the zip from [Releases](https://github.com/Bullat951/DCS-TouchyVR/releases) and unpack it.
2. Close DCS and double-click `TouchyVR.cmd`. Do not run it as administrator.
3. Pick features by number. The first one also installs the radio menu and the CDU.

Without the menu:

```powershell
.\TouchyVR.cmd -On touch,hud,picture
.\TouchyVR.cmd -Off picture
.\TouchyVR.cmd -Install
.\TouchyVR.cmd -Status
.\TouchyVR.cmd -Uninstall
```

`-Install` installs or updates and keeps your features and settings. `-Uninstall` also deletes the settings and recordings.
The CDU and touch add one line to `Saved Games\DCS\Scripts\Export.lua`.

`-On radiopanel` appends one line to DCS's own `RadioCommandDialogsPanel.lua`. It is needed only if the radial never appears and `dcs.log` says
`radio panel is NOT reachable from hooks`. DCS updates and repairs can remove that line, and servers that
check for unmodified scripts may reject it.

## Sharpening

Too much sharpening can make thin bright lines in the cockpit flicker. `-Sharpening Off` (S in the menu) sets DCS's own sharpening and the filter's
`sharpness` and `clarity` to 0 and remembers your values; `-Sharpening On` puts them back. Virtual Desktop has its own setting in the headset.

## Radio menu

1. Open the radio menu as usual. The radial appears where you are looking and stays put.
2. Look at an item. Slots follow a clock face: F1 at 1 o'clock, F11 (back) at 11, F12 (exit) at 12.
3. Press your DCS bind for `Command Menu Select Item`. Looking at the centre or an empty slot selects nothing.

F-keys and the stock menu keep working. Settings are in `Saved Games\DCS\Scripts\GazeRadio\gazeradio.ini`.

## CDU (A-10C II)

1. Turn a palm towards your face and pinch thumb and middle finger for half a second. The panel opens where you look.
   `Ctrl+Shift+Alt+C` does the same.
2. Point with the index finger and push a key. An amber outline shows the key under your fingertip. Pull back to release;
   holding a key works as in the cockpit.
3. To move it, pinch thumb and index finger on the title bar, drag, and let go. From then on it always opens there,
   also after restarting DCS. Until the first move it opens where you look.
4. Close it with the X, or the same pinch or keys.

The place is saved as `place=` under `[cdu]`. Delete that line to make the panel open where you look again. If the saved
place is more than 1 m from your head, it opens where you look for that time.

While the panel is open your tracked hands are drawn over it, in flight gloves with the end of a sleeve. `hand=0` shows only a fingertip dot instead, and
`hand_opacity` sets how solid they look. N, E, S and W are blue for typing coordinates.

The dashes beside the screen are the line select keys. DIM/BRT and the two unused keys are left out.
Settings are under `[cdu]` in `gazeradio.ini`. After a DCS update that changes CDU pages, rebuild `lua/cdu_layout.lua`
with `tools/gen_cdu_layout.lua`.

## Cockpit touch (A-10C II, F/A-18C, F-16C, JF-17)

`-On touch` lets your bare hands operate the front panels and the main electrical switches. Nothing is marked until your
hand is within about 4 cm of a control; then only that control gets a see-through blue bubble and its name. The bubble is
stronger while the control is pressed or held.

**Your hands** appear by themselves: each is drawn once its thumb or index fingertip is within about 12 cm of a control, and goes
away when you pull it back. There is no gesture for it.

- **Buttons:** point with the index finger and push through the button, or pause on it and jab forward about 1.5 cm.
  Pull back 1 cm to release. A held finger holds the button. The finger has to be within 6.5 mm of the middle of the button.
- **Switches:** put the tip of your thumb at the switch (within about 1 cm) and close the index finger onto it. They need not touch: 3 cm apart takes it, opening
  past about 4 cm lets go. Move about 1.5 cm the way the switch flips; another 2 cm goes one position further. Sprung
  positions return when you let go.
- **Knobs and selectors:** pinch the same way and twist your hand, let go, and pinch again to turn further. Knobs follow a
  slow twist about one to one and go up to three times as far when you twist quickly; the first 4 degrees are ignored.
  Selectors move one position per 25 degrees or so.
- **Standby attitude indicator:** twist to trim. Pull your hand back 2 cm to pull the knob, twist while pulled to cage or uncage.
- **F/A-18C:** the main panel down to the ECM panel, both vertical panels, and the battery and generator switches. The UFC channel
  knobs go one channel per 20 degrees of twist; pull them 2 cm as in the real jet. Pulling the radar altimeter knob runs its test.
  There is no CDU panel there.
- **F-16C:** the main panel, ICP, displays, gear and CMDS panels, threat warning panel, HUD and sensor power panels and MAIN PWR.
- **JF-17:** the three displays, UFCP, gear, master arm, light, flap and brake panel, warning panel, and the power, INS and avionics (AAP) panels on the right.
- `Ctrl+Shift+Alt+T` turns touch on or off. It is off while the CDU panel is open.

Never operated: fire handles and extinguisher, stores, countermeasure and canopy jettison, canopy switch, auxiliary gear
handle, downlock override. Master Arm, gun, laser and the gear lever do work.
In the F/A-18C: fire lights and extinguisher, every jettison control including station select and ECM JETT, auxiliary release,
canopy jettison, downlock override, spin recovery. The brake and wing fold handles show "not yet".
In the F-16C: emergency, ground and CMDS jettison, ALT REL, downlock release, alternate gear, ejection safety lever, canopy handle and switch.
In the JF-17: emergency and ground jettison, gear override, drag chute, fire warning light, ejection seat lever. The emergency brake handle shows "not yet".
The rest of the side consoles is not covered in any of them, so the F-16C's EPU switch and the JF-17's fuel cut-offs are not touched either.

After recentring, touch pauses and shows "Lining up again: hold your head still" until it has found the cockpit again,
about a second with a still head. This also works in a turn, but takes longer.

`-On touchtest` marks every control instead and presses nothing. Resting a fingertip on a control for a second
clicks and logs how far off it was. `-On touch` goes back to normal touch, `-Off touch,touchtest` turns both off.

After a DCS update that changes the cockpit, rebuild `layer/touch_points.inc` and `lua/touch_map.lua` (the others: the same names with `_f18`, `_f16`, `_jf17`) with
`tools/edm_connectors.py`, `tools/edm_rotation.py`, `tools/dump_clickables.lua` and `tools/gen_touch_points.py`, then run `build.cmd`.

## Texture shrinker (experimental)

`-On slim` creates DCS's 4K textures at half their width and height, which saves three quarters of the
memory of each. `-On slim2k` does the same to 2K textures. `-Off slim` turns it off. DCS files are not changed.
Only complete, compressed, read-only textures are touched. Cockpits stay as they are: with the shrinker on,
`-On` and `-Install` search your installed aircraft, in DCS and in `Saved Games\DCS\Mods\aircraft`, and your cockpit liveries for cockpit textures and
write them to `keep_sharp.txt` beside the DLL. The first search took 35 seconds for 19 modules; later ones read only files that changed.
**Run `-Install` again after buying a module or updating DCS**, otherwise new cockpit textures get softer.
For aircraft in Saved Games, only files with "cockpit" in their folder or name are recognised. If the search fails, a warning says so and
the list that comes with the toolkit is used: A-10C, A-10C II and F/A-18C.
If something looks broken, turn it off. `gazeradio.log` says how many textures were halved (`SLIM` lines).

## Clean glass for the JF-17

The JF-17's canopy, displays and HUD glass have reflections, smears and a pilot painted onto them. This makes a cockpit livery without them,
with a slightly purple HUD glass, from your own installed files (needs Python; DCS files are only read):

```powershell
python tools\clear_glass_jf17.py "<DCS World>\Mods\aircraft\JF-17" "$env:USERPROFILE\Saved Games\DCS\Liveries"
```

Then choose `Clear glass, purple HUD` as the cockpit livery under Options, Special, JF-17. For another tint add the red, green and blue
the glass lets through, such as `228,205,247`; `255,255,255` is no tint. To undo it, choose another livery.

## HUD and helmet line colour and width (A-10C, F/A-18C, F-16C)

`-On hud` draws the HUD and helmet symbols in a greenish cyan, at 0.42 of DCS's line width. Change `color`, `width`
and `brightness` under `[hud]` in `gazeradio.ini` and restart DCS. `-Off hud` turns it off; your values stay.
No DCS file or script changes: when DCS creates the small shaders for these lines, the layer hands it ones that do the same
except for that exact green. Displays, radar warning, UFC and other colours stay as they are. If DCS changes that shader, it is left alone.
`gazeradio.log` says `HUD line shader replaced` and `HUD line shape replaced` when it worked. Whether a server accepts visual mods is up to the server.

The A-10C and A-10C II draw their HUD and helmet from five pictures of letters and symbols. The layer recognises exactly those files as DCS
loads them, hands DCS a copy with thinner strokes, and colours only those; the CDU and radar warning display share the green and stay.
Seen from the seat, strokes keep a minimum of about 0.6 pixel so that letters stay readable, so they end up at half to two thirds of
DCS's width. Dots such as the gun's aiming point keep their size, night yellow stays yellow, and a `width` above 1 counts as 1 here.
The log says `HUD A-10C ... thinned` five times. If an update changes one of the files, that one stays as DCS made it.

## The same HUD colours on a flat screen

`-On flat` adds one file, `dxgi.dll`, beside `DCS.exe` (`-Off flat` removes it). DCS loads it at start; it passes everything on to
Windows' own file and changes only the HUD and helmet lines, with the values under `[hud]` in `gazeradio.ini`. `enabled` there is for VR
only: here the file itself is the switch. When the VR layer is loaded, it stands aside. It writes `gazeradio-flat.log` beside the ini.
ReShade uses the same file name, so only one of the two can be there. A DCS repair may remove it. Whether the integrity check or
a server accepts an added file has not been tested.

## Picture filter

`-On picture` adds clarity and sharpness and brings down highlights and whites in the headset. DCS files are not changed.
`Ctrl+Shift+Alt+F` compares with DCS's own picture; `Ctrl+Shift+Alt+PageUp` / `PageDown` make the whole effect stronger or weaker in
steps of a quarter and remember it. The single values are under `[picture]` in `gazeradio.ini` and apply within a second of saving.
It works on each eye's finished picture with a compute shader (about 0.3 ms for both on an RTX 5070). The radio menu, CDU panel, gloves and
touch labels are not filtered; the HUD and displays are. If something is not as expected, `gazeradio.log` says so (`PICTURE` lines) and
DCS's picture is left alone. It does not work with DCS's quad views.

## Performance probe

`-On perf` records one line a second to `Scripts\GazeRadio\perf`: frame times, CPU threads, GPU load, video
memory, RAM and where you look, plus a list of the larger textures DCS creates after VR starts. The probe itself changes
nothing that DCS draws. `-Off perf` turns it off; recordings stay. `python tools\read_perf.py <perf-*.csv>` summarises one.

## Parts

- `lua/bridge.lua` publishes the open menu over local UDP and applies the highlight.
- `lua/GazeRadio-hook.lua` attaches the bridge from the hook state when it can.
- `lua/cdu.lua` sends the CDU text and presses its keys; `lua/cdu_layout.lua` holds field positions.
  It also operates touched controls, only those listed in the `lua/touch_map*.lua` files.
- `layer/gazeradio.cpp` is the OpenXR layer. It is active only in `DCS.exe` with D3D11.
- `build.cmd` builds `dist/gazeradio.dll` and the mock-runtime test. `tests/` holds the tests.

## Limits

- The radial hides while the sim is paused if the bridge runs through the panel patch.
- The CDU shows NO DATA and takes no presses while the sim is paused.
- If nothing appears after installing or updating another OpenXR tool, run `TouchyVR.cmd -Install` again. OpenXR OBS Mirror's
  installer (0.3.0-beta.15) clears the Windows list of OpenXR layers, which unregisters this one.
- Logs: `gazeradio.log` beside the DLL (previous run: `gazeradio-old.log`), `Logs\GazeRadio-cdu.log`, and `GazeRadio` lines in `dcs.log`.

## Build

Needs Visual Studio 2022 or its Build Tools with C++. `build.cmd` writes the two DLLs to `dist` and a test program to `build`.
Some HUD tests compare against shaders and textures from your own DCS installation. Those belong to Eagle Dynamics and are not included here,
so these tests do not run from a fresh copy of the repository.

The position tables in `layer/touch_points*.inc`, `lua/touch_map*.lua` and `lua/cdu_layout.lua` were generated with `tools/` from an installed DCS.

## License

[Apache License 2.0](LICENSE). The OpenXR headers in `third_party` are by The Khronos Group, see [NOTICE](NOTICE).
DCS World and the aircraft names belong to their owners.
