> **Project lineage.** Super Mario Galaxy Diorama MR is built on
> [GalaxyQuest](https://github.com/bigmak94/GalaxyQuest), the native Meta Quest
> VR port created by bigmak94 from the
> [Petari](https://github.com/SMGCommunity/Petari) decompilation by
> SMGCommunity. GalaxyQuest, its original tools and documentation were
> developed with Claude Code. The Diorama MR adaptation was designed, directed
> and tested by Galatea Interactive and implemented in collaboration with
> OpenAI Codex.

<p align="center">
  <img src="docs/images/cover.jpg" alt="Super Mario Galaxy Diorama MR cover" width="380">
</p>

# Super Mario Galaxy Diorama MR

**Play Super Mario Galaxy as a mixed-reality tabletop, natively on Meta Quest
3 and Quest 3S.**

This Galatea Diorama Mods edition installs beside the upstream GalaxyQuest app
and adds room-scale manipulation, static-world controls, level selection,
headset-relative spatial audio and passthrough colour treatments. See
[the Diorama MR notes](docs/DIORAMA_MR.md) for its controls, settings and
installation details.

Mario's universe becomes a living diorama in front of you: planets float at
arm's length, you lean in to look around them, and you aim at star bits with
your own hand. If you prefer the original camera, the whole game also plays
on a giant virtual screen, just like on a TV.

This is a **native port, not an emulator**. The game's own code, recreated
in C++ by the [Petari decompilation project](https://github.com/SMGCommunity/Petari),
is compiled for the headset's processor. A new platform layer stands in for
the Wii's hardware (graphics, sound, controllers, saves) and presents the
game in VR through OpenXR.

![Mario on a pirate ship in the diorama view](docs/images/diorama.jpg)

> **You need your own copy of Super Mario Galaxy.** Neither this repository
> nor the app contains any game data. You convert your own disc once (its
> files, and the few pieces of data its program holds), copy the result to
> the headset, and the app reads it from there.

## Diorama MR features

- **A complete mixed-reality diorama, not a level demo.** The original
  galaxies, missions, physics, enemies, story and saves run natively on the
  headset while the world appears as a miniature in the player's room.
- **Static Diorama is the clean-install default.** The miniature remains fixed
  in physical space instead of automatically following Mario or rotating with
  planetary gravity. Mario can therefore run along a wall or underneath a
  planet while the player sees and controls him upside down.
- **Free tabletop manipulation.** One grip drags the diorama; both grips move,
  freely rotate and resize it around a stable pivot. Recenter places Mario in
  front at the widest view. Holding the Meta button also recenters on Mario,
  retaining the selected zoom in moving Diorama mode. Sudden pipe or zone warps recenter
  automatically. *Align static world* can turn the model around Mario until he
  stands upright again. The same grips remain available when passthrough is
  disabled, in both Static Diorama and the moving presentation.
- **The original moving presentation remains available.** Turning Static
  Diorama off makes the world follow Mario and rotate with his changing
  gravity, as in the upstream GalaxyQuest diorama. *Keep view on new level*
  can preserve a player's chosen position, scale and angle across transitions.
- **GalaxyQuest VR mode.** Open the pause menu, go to **Diorama**, and turn
  on **GalaxyQuest VR** for the original moving VR framing and scene-relative
  stick directions, with the HUD on the front panel. Launch Star flights, pipes,
  doors and supported real-time cutscenes stay in VR. **Room around screens**
  and **Stereoscopic 3D** control the presentation of menus and virtual screens.
  **Fixed view on gravity change** holds the viewing angle on honeycomb walls
  and in designated gravity rooms while the camera follows Mario. In Gateway
  Galaxy, the rabbit's pipe and Rosalina's reveal use stable framing.
  In Space Junk Galaxy's Pull Star Path mission, surface changes use smoother
  camera realignment while continuing to follow Mario.
- **Working cannon aiming in both immersive modes.** Entering a cannon's
  aiming view opens the virtual screen with the game camera and its sight
  aligned to the controller pointer. Diorama or GalaxyQuest VR resumes once
  aiming ends.
- **Optional camera orbit and transition controls.** The **Camera** tab groups
  horizontal and vertical right-stick turning, smooth or snap rotation, and
  comfort settings. Vertical orbit is optional in moving immersive VR. Auto
  camera fading in GalaxyQuest VR and the immersive mission-intro fade are
  independent options, both off by default. They can be restored individually.
- **Live world during dialogue (experimental).** Enable it in the **Game**
  tab to let scenery and enemies continue moving during immersive NPC
  conversations. The original dialogue behavior is the default.
- **Headset-relative movement and spatial audio.** Movement remains intuitive
  around every side of a planet, while Mario and world sounds are positioned
  relative to the listener and retain a quiet minimum volume at long range.
- **Mario gloves and a wrist HUD.** The game's own glove models follow the
  player's hands at a natural physical size. Small life, star-bit and
  contextual counters sit above the hands during gameplay. Narrative cards
  remain together above the left hand long enough to read; dialogue and menus
  automatically return to the normal panel. Both options can be disabled.
- **Optional Star Bit Vacuum.** Enable it in the **Game** tab, grab the
  collector from your hip and point it at Star Bits. The transparent reservoir
  fills with up to 18 miniature Star Bits using the game's own models and
  materials. They move when shaken, with directional glass taps proportional
  to impacts. Use the trigger to fire from the nozzle, consuming a visible bit
  and matching its color. Release the grip to return the collector to your
  hip. This option is off by default.
- **Immersive cutscenes by default.** Real-time scripted scenes and galaxy
  arrivals remain inside the diorama whenever the game has a valid 3D scene.
  Actual menus and pre-rendered movies continue to use the virtual screen,
  where real-time 3D scenes are stereoscopic by default.
- **Optional left-handed controls.** The Wii Remote pointer, tilt and shake can
  move to the left controller. Its trigger then shoots star bits, the right
  trigger becomes Z, and X confirms pointer menus while A remains jump and
  talk during gameplay.
- **Two independent passthrough treatments.** *Room color tint* keeps the real
  room visible and borrows the current world's palette; it is enabled by
  default. The optional *Sky background* instead restores a soft version of
  the game's rendered sky behind the miniature. Either treatment can be
  disabled separately.
- **Direct galaxy and mission selection.** The in-headset **Level** tab groups
  destinations by Observatory dome and special area. Pick a region, a galaxy
  and a mission, then select **GO**. A direct jump enters the selected mission
  without completing the story prerequisites for unlocking it on the map.
- **Quest-aware presentation and performance.** Dynamic resolution rises when
  GPU time permits, and adaptive effect quality gently reduces newly emitted
  3D smoke, trails, sparks and explosions only after sustained GPU pressure.
  HUD, gameplay objects, collisions, menus and text are never removed. A giant
  virtual screen and stereoscopic 3D remain available for cutscenes or for
  playing from the original game camera.

## What's different from the Wii version

| | On the Wii | In this port |
|---|---|---|
| Presentation | TV picture from the game camera | A 3D diorama in front of you, or a giant 16:9 virtual screen |
| Picture | 640x456 at 60 frames a second | Each eye rendered at about the headset's own resolution (it adapts to the load), shown at 120 Hz |
| Pointing | Wii Remote pointer on the TV | A laser from the right controller, or the left in left-handed mode, that reaches into the world |
| Spin | Shake the Wii Remote | B or Y, or a flick of either controller |
| Star Ball and Ray | Tilt the Wii Remote | Tilt the Wii Remote hand: right by default, left in left-handed mode |
| Cutscenes and dialogues | Skippable in some places | Hold A to skip any cutscene or a whole dialogue |
| Luigi | After collecting all 120 stars | On any save file from the start |
| Miis | Can be save file icons | Not available: pick one of the game's icons |

**The diorama.** Each level is shown at 1/500 scale on an invisible
tabletop, with Mario about 1.5 m in front of you and a little below eye
level. On a clean installation the world is static: it stays where you place
it while Mario can run around every side of a planet, including upside down.
Two grips freely reorient or resize the model, and movement remains relative
to the headset. If *Static Diorama* is turned off, the world instead follows
Mario smoothly and rotates with his gravity so he remains upright. You look
around with your own head, and the right stick turns the view in 45 degree
steps. When scenery comes between you and Mario, the part in the way fades
out. Real-time galaxy intros, scripted scenes and launch star flights remain
immersive whenever their 3D scene is available. Actual menus, pre-rendered
movies and a few special views use a virtual screen, while the pause menu and
HUD float on a panel in front of you.

**The giant screen.** The game starts as the mixed-reality diorama. Turn
*Giant screen* on in the VR settings to play the whole game on a 16:9 screen
from the original game camera, as on a TV. The settings panel also sets how
far away the screen is: 4.5 m by default, farther for a TV seen from the
couch, nearer for a cinema. *Stereoscopic 3D* is enabled by default, so
each eye gets its own picture, as in a 3D cinema: the game's world gets
real depth, far behind the screen and out in front of it (*3D depth* sets
how much). Switch *Passthrough* on to see your own room around the screen
instead of the dark.

**Comfort.** Manual snap turns happen behind a short blink, and the edges of
the view can darken while the world turns. The **Camera** tab offers smooth
turning, optional vertical orbit and independent fades for automatic camera
cuts in GalaxyQuest VR and immersive mission arrivals. Traditional game wipes
remain active. See [docs/CONTROLS.md](docs/CONTROLS.md) for the full settings.

**Languages.** The game plays in any language your disc has (English,
French, German, Spanish or Italian on the European disc; English, French or
Spanish on the American one): pick it on the *Game* tab of the VR settings.

**Picture and smoothness.** The headset runs at 120 Hz with Meta's
Application SpaceWarp, the resolution adapts to the load, and Meta Quest
Super Resolution (plus optional AMD FidelityFX CAS sharpening) keeps the
picture crisp. The HUD, menus and texts are separate layers, sharp at any
resolution.

Some galaxies are more demanding, especially those with large oceans, many
objects or complex effects on screen. Frame rates may drop in these areas,
and how noticeable this feels varies from player to player. If the reduced
smoothness bothers you, open the Diorama MR menu with X or Menu and try
lowering **Picture > Lowest resolution** from its default `0.70` to `0.65`.
Going down to `0.50` gives the GPU substantially more room at the cost of a
softer image. Resolution automatically rises again when GPU time permits.
You can also temporarily turn **Passthrough** off to reduce the rendering
load while continuing to enjoy Static Diorama, including its grab, rotation
and zoom controls. Further optimization of demanding stages is planned.

**Everything else is the original game.** Levels, physics, enemies, music,
story and saves all come from the game's own code and your own game files.

![The pause menu with the VR settings panel](docs/images/pause_settings.jpg)

## What you need

- A **Meta Quest 3 or 3S** with
  about 7 GB free, and a **USB-C data cable** to connect it to the computer
  (a charge-only cable does not work).
- **Your Super Mario Galaxy disc**, dumped as an ISO, RVZ or WBFS image (for
  example with [CleanRip](https://wiibrew.org/wiki/CleanRip) on a Wii), or
  already extracted. The European (RMGP01) and American (RMGE01) discs are
  tested; the Japanese and Korean ones have not been tried yet.
- A **computer** with about 16 GB free (10 GB if your disc is already
  extracted). The installer runs on **Windows**; macOS and Linux users can
  follow the [manual installation steps](#installing-manually) below.
- The [**Windows installer**](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest/download/Super-Mario-Galaxy-Diorama-MR-Installer-windows-x86_64.exe)
  from the [latest Diorama MR release](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest).
  It includes the APK, converter, Python, DolphinTool and adb, so no separate
  downloads or terminal commands are needed.

## Installing

### Windows installer (recommended)

1. **Enable developer mode** on the headset, connect it to your computer
   with a USB data cable, and allow USB debugging in the headset. Follow
   [step 1 below](#1-turn-on-developer-mode-on-the-headset) or
   [Meta's setup guide](https://developers.meta.com/horizon/documentation/android-apps/enable-developer-mode).
2. Download and open
   [`Super-Mario-Galaxy-Diorama-MR-Installer-windows-x86_64.exe`](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest/download/Super-Mario-Galaxy-Diorama-MR-Installer-windows-x86_64.exe).
3. Click **Choose disc** and select your own Super Mario Galaxy ISO, RVZ or
   WBFS image. If you have already extracted the disc, select **Use extracted
   folder** and choose that folder or its `DATA` folder.
4. Select your headset if several devices are connected, then click
   **Install**. The installer extracts the disc, converts the game files,
   installs the app and copies the files to the headset. Movies are included
   by default, and temporary files are cleaned up automatically. You can
   select **Temporary installation location** to use a different drive. The
   installer automatically creates a working folder in that location.
5. When installation finishes, put on the headset and open
   **Library > Unknown Sources > Super Mario Galaxy Diorama MR**.

Allow half an hour, most of it waiting for files to copy. For more details,
logs and installer build instructions, see
[docs/DESKTOP_INSTALLER.md](docs/DESKTOP_INSTALLER.md).

To update an existing installation, connect the headset and click
**Update Existing Installation** in the latest Windows installer. It checks
the existing game files and replaces only the APK, keeping saves and settings.
You can leave the disc selection empty.

## Installing manually

If you prefer not to use the installer, or use macOS or Linux, follow the
original steps below. You need three free programs on your computer:

- [Python 3.8 or newer](https://www.python.org/downloads/), which runs
  the converter;
- [adb](https://developer.android.com/tools/releases/platform-tools), the
  Android *platform-tools*, which talks to the headset (a zip to unpack,
  nothing to install);
- [Dolphin](https://dolphin-emu.org/), which extracts the disc.

You also need the two downloads of the
[latest Diorama MR release](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest):

- [`Super-Mario-Galaxy-Diorama-MR.apk`](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest/download/Super-Mario-Galaxy-Diorama-MR.apk),
  the app;
- [`Super-Mario-Galaxy-Diorama-MR-converter.zip`](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/releases/latest/download/Super-Mario-Galaxy-Diorama-MR-converter.zip),
  the Python scripts (`.py` files) that convert your game files and copy
  them to the headset.

> **You do not need to download or clone this repository.** Every Python
> file the steps below use is in `Super-Mario-Galaxy-Diorama-MR-converter.zip`, on
> the release page of this repository. (They are the ones under `tools/` here: if you
> did clone the repository, run the same commands from its root.)

In short: turn on developer mode, install the app, extract your disc,
convert it, copy the result to the headset. Allow half an hour, most of it
waiting for files to copy.

> **Which Python command?** The steps below write `python`. Type what your
> system uses instead:
>
> - **Windows: `py`** (for example `py tools/cook/cook.py ...`). `python`
>   often does nothing there, or opens the Microsoft Store.
> - **macOS and Linux: `python3`**.

### 1. Turn on developer mode on the headset

Developer mode lets the headset run apps that do not come from the store.
It is turned on from your phone, once:

1. You need a free Meta developer account, made with the Meta account
   your headset uses (Meta asks you to verify the account). Meta's page
   linked below shows how.
2. Open the **Meta Horizon** app on your phone, tap the headset icon, tap
   your headset at the top, then **Headset Settings**, **Developer Mode**,
   and switch it on.
3. Connect the headset to the computer with the USB cable and put it on.
   When it asks to **allow USB debugging**, choose *Always allow from this
   computer*.

Meta's own page for this, with pictures:
[Enable developer mode](https://developers.meta.com/horizon/documentation/android-apps/enable-developer-mode).

### 2. Put everything in one folder

1. Unzip `Super-Mario-Galaxy-Diorama-MR-converter.zip`. You get a folder,
   `Super-Mario-Galaxy-Diorama-MR-converter`, with a `tools` folder and a
   `README.txt` in it.
   Everything below happens in this folder.
2. Move `Super-Mario-Galaxy-Diorama-MR.apk` into it.
3. Get **adb**, the program that talks to the headset. It is part of
   Google's *SDK Platform-Tools*, a free zip of about 10 MB with nothing to
   install. Download the one for your computer:
   - [Windows](https://dl.google.com/android/repository/platform-tools-latest-windows.zip)
   - [macOS](https://dl.google.com/android/repository/platform-tools-latest-darwin.zip)
   - [Linux](https://dl.google.com/android/repository/platform-tools-latest-linux.zip)

   (These are the download links of Google's
   [SDK Platform-Tools page](https://developer.android.com/tools/releases/platform-tools).)

   The zip holds a single folder named `platform-tools`. Open the zip and
   drag that folder into `Super-Mario-Galaxy-Diorama-MR-converter`. You should end
   up with `Super-Mario-Galaxy-Diorama-MR-converter/platform-tools/adb` (`adb.exe`
   on Windows). On
   Windows, *Extract All* puts the `platform-tools` folder inside another
   one named `platform-tools-latest-windows`: move it out of there into
   `Super-Mario-Galaxy-Diorama-MR-converter`.

### 3. Open a terminal in that folder

- **Windows:** open the `Super-Mario-Galaxy-Diorama-MR-converter` folder in File
  Explorer,
  click in the address bar, type `cmd` and press Enter. Then tell this
  window where adb is:

  ```
  set PATH=%PATH%;%CD%\platform-tools
  ```

- **macOS and Linux:** open a terminal, `cd` to the folder, then:

  ```
  export PATH="$PATH:$PWD/platform-tools"
  ```

Check that both tools answer (`py` on Windows, `python3` on macOS and
Linux):

```
python --version
adb devices
```

The first must print Python 3.8 or newer. The second must list one device
with the word `device` next to it. `unauthorized` means the USB debugging
question is waiting in the headset (step 1); an empty list means the cable
carries no data or developer mode is off.

### 4. Install the app

```
adb install --no-incremental -r Super-Mario-Galaxy-Diorama-MR.apk
```

It ends with `Success`. Keep `--no-incremental`: with an incremental
install (the default of recent adb versions) the app does not start.

### 5. Extract your disc with Dolphin

In Dolphin's game list, right-click the game, *Properties*, *Filesystem*
tab, right-click the disc at the top of the list, *Extract Entire Disc...*,
and choose a new, empty folder named `extracted` inside
`Super-Mario-Galaxy-Diorama-MR-converter`. When it is done, `extracted` holds a
`DATA` folder with `sys` and `files` in it.

(Or on the command line:
`DolphinTool extract -i "Super Mario Galaxy.rvz" -o extracted`.)

### 6. Convert the game files

```
python tools/cook/cook.py extracted cooked --with-movies
```

(On Windows: `py tools/cook/cook.py extracted cooked --with-movies`.)

This reads `extracted` and writes the converted game into a new `cooked`
folder (3.3 GB), in a few minutes at most. When it is done it prints
`cooked ... disc files in ...s`, a table of file types and a few lines
starting with `note`: those are normal. The converter also takes a few pieces of data
from the game's program (`sys/main.dol`), which is why it wants the whole
extracted disc.

- Without `--with-movies` the prologue and ending movies are left out
  (2.3 GB less): the game skips them and the story goes on.
- If your extracted disc is somewhere else, give its path instead of
  `extracted`, in quotes if it has spaces:
  `python tools/cook/cook.py "D:\Games\SMG extracted" cooked --with-movies`.

### 7. Copy the game files to the headset

```
python tools/push_data.py cooked
```

(On Windows: `py tools/push_data.py cooked`.)

It packs the `cooked` folder, copies it over USB and unpacks it on the
headset: several minutes, and it needs about 3.3 GB of free space on the
computer meanwhile. It ends with `done: the game files are in ...`. Leave
the headset connected until then.

- `adb not found`: the terminal does not know where adb is. Run the `set
  PATH` (or `export PATH`) line of step 3 again in this window.
- `no headset found`: see the `adb devices` check of step 3.
- Without adb, you can copy the `cooked` folder with the computer's file
  manager instead, the headset connected over USB (for example into
  *Download*), and pick it on the app's setup screen (below).

### 8. Play

Put the headset on and start **Super Mario Galaxy Diorama MR** from *Library*,
*Unknown Sources* (apps you install yourself are listed there, not in the
main grid). The game starts as a mixed-reality diorama; X or the Menu button
opens the pause menu and its Diorama MR settings.

### If something goes wrong

- **`python` is not recognized, or opens the Microsoft Store** (Windows):
  use `py` instead.
- **`adb` is not recognized**: run the `set PATH` line of step 3 in this
  terminal window; it is forgotten when the window closes.
- **The app does not start after installing it**: it was installed without
  `--no-incremental`. Install it again with the command
  of step 4.
- **The app shows a setup screen instead of the game**: it found no game
  files. Run step 7, or pick the folder you copied on that screen (see
  below).
- **A folder shows as *Not converted* or *Convert again*** on the setup
  screen: run step 6 with the current converter, then step 7.
- **A folder shows as *Unknown disc*** on the setup screen: it has none of
  the folders the game keeps its texts in (`EuEnglish`, `UsEnglish`...).
  The copy is incomplete, or the disc is not Super Mario Galaxy: run
  steps 6 and 7 again.

### Where the game files go

The app reads the game from its own storage folder on the headset,
`/sdcard/Android/data/com.galateainteractive.galaxyquest.tabletopmr/files/game`,
and keeps its saves in its private storage. No path on your computer is built
into it:
`tools/push_data.py` copies the converted files to that folder, from
wherever you converted them.

If the app finds no game files there, it opens a **setup screen** instead
of the game. It lists the folders on the headset that hold the game's
files: aim at one and press A to play from it (the app remembers it). To
list folders outside the app's own storage, such as *Download*, press
*Allow access to all files* and allow it in the settings page that opens;
then come back to the app. A folder of files extracted from the disc but
not converted shows as *Not converted*: convert it with `cook.py` first.
One converted by an older `cook.py` shows as *Convert again*: convert the
disc again with the current one.

- **Updating**: install a newer APK over the old one with the same `adb
  install` command. Your saves and game files stay.
- **Uninstalling** deletes the saves and the game files with the app.
- An APK you built yourself is signed with your own key. To switch between
  it and the released one, uninstall first (back up the saves first, see
  below).

### Backing up and moving your saves

The saves stay in the app's private storage on the headset. To keep a copy
on your computer, connect the headset as for the installation and run,
in the converter's folder (`Super-Mario-Galaxy-Diorama-MR-converter.zip` on the
release page;
it needs Python and adb as in the [manual installation](#installing-manually),
also if you installed with the Windows installer):

```
python tools/saves.py backup
```

(On Windows: `py tools/saves.py backup`.)

It writes `Super-Mario-Galaxy-Diorama-MR-saves-<date>.tar` (a few dozen kB). To put it back,
after a reinstall or on another headset with Super Mario Galaxy Diorama MR installed:

```
python tools/saves.py restore Super-Mario-Galaxy-Diorama-MR-saves-<date>.tar
```

Restoring closes the app and replaces its saves on that headset (it backs
up the ones it replaces first, next to the file). The app keeps its saves
in the same place whichever disc you converted, European or American.

## Controls

| Touch Plus | Wii | In the game |
|---|---|---|
| Left thumbstick | Nunchuk stick | Move |
| A | A | Jump, talk, confirm. Hold to float as Boo Mario or skip a cutscene or a dialogue |
| B or Y, or a flick of either controller | Shake | Spin |
| Right trigger | B | Shoot star bits, cancel |
| Right controller aim | Pointer | Collect star bits, grab Pull Stars, point at menus |
| Left trigger | Z | Crouch, ground pound, long and back flip jumps |
| Left grip | C | Put the game camera behind Mario |
| X or Menu | − and + | Pause menu (with the VR settings) |
| Right stick left / right | D-pad | Turn the view round Mario: the diorama, or on the giant screen the game camera (*Invert camera* in the VR settings swaps the two sides) |
| Right stick up | D-pad up | First-person look |

To recentre the view, hold the Meta button on the right controller. All the
details, and the settings file, are in [docs/CONTROLS.md](docs/CONTROLS.md).

## Building from source

The release APK is built from this repository as it is; you can build it
yourself too. You need:

- the [Android NDK r29](https://developer.android.com/ndk/downloads),
- the Android SDK with *build-tools* and the *android-36* platform (from
  Android Studio's SDK Manager, or `sdkmanager`),
- a JDK 17 or newer (Android Studio's own works),
- [CMake](https://cmake.org/download/) 3.24 or newer, [Ninja](https://ninja-build.org/),
  Python 3 and bash (on Windows, [Git Bash](https://git-scm.com/downloads)).

```
git clone https://github.com/galateainteractive/super-mario-galaxy-diorama-mr.git
cd super-mario-galaxy-diorama-mr
export ANDROID_NDK_HOME=/path/to/android-ndk-r29   # if not found by itself
export ANDROID_HOME=/path/to/Android/Sdk           # likewise
./build_android.sh
tools/package_apk.sh
adb install --no-incremental -r out/Super-Mario-Galaxy-Diorama-MR.apk
```

`python tools/package_converter.py` makes the release's other download,
`out/Super-Mario-Galaxy-Diorama-MR-converter.zip`: the converter and `push_data.py`
with the modules they import.

The first build downloads the Khronos OpenXR loader from Maven Central.
`tools/env.sh` lists every variable the scripts read (`JAVA_HOME`, `CMAKE`,
`NINJA`, `PYTHON`, `ADB`). The builds are made on Windows 11 with Git Bash;
Linux and macOS use the same scripts but are untested.

## How it works

- `decomp/` holds the [Petari](https://github.com/SMGCommunity/Petari)
  sources with the changes the port needs: little-endian and 64-bit fixes
  and the hooks of the VR presentation, all marked `TARGET_PC`.
  `git diff petari-base -- decomp` shows them against the original. Left
  out of this repository: the few pieces of game data Petari keeps from
  the game's executable (the error screens' archive and two tables), which
  the converter takes from your own disc instead.
- `platform/` replaces the Wii: memory laid out as on the console, threads,
  the disc and saves, a graphics processor that turns the game's GX
  commands into OpenGL ES, the DSP that mixes the sound, controllers, and
  the OpenXR app with the VR presentation (`platform/src/xr/`).
- `tools/cook/` converts the game's files to the layout the port reads.

[docs/TECHNICAL.md](docs/TECHNICAL.md) goes through it all in detail, with
the development tools (the headless test runner and its switches).

## Status

The game plays from the prologue on, in the diorama and on the giant
screen, and all 44 galaxies load and play (checked with an automated tour
of them). Known gaps:

- Miis are not available (there is no console Mii database): you pick an
  icon for a save file instead.
- The HOME menu is not implemented; the Meta button takes its place.
- The sun's lens flare doesn't show (it reads the picture back, which the
  port's renderer can't).
- Galaxies with large oceans, many objects or complex effects can run at
  lower frame rates. Lower **Picture > Lowest resolution** or temporarily
  disable **Passthrough** if the reduced smoothness bothers you. Static
  Diorama and its manipulation controls remain available.
- The Japanese and Korean discs (which would run in their own language)
  have not been tested.

Bug reports are welcome in the
[issues](https://github.com/galateainteractive/super-mario-galaxy-diorama-mr/issues), ideally with
the log `tools/app_log.sh` prints after a session.

## Thanks

The Diorama MR concept, product direction and hands-on testing are by
**[Galatea Interactive](https://github.com/galateainteractive)**. Its diorama,
passthrough, interaction and installer work was implemented collaboratively
with **OpenAI Codex** on top of the original
**[GalaxyQuest](https://github.com/bigmak94/GalaxyQuest)** native VR port.

This port stands entirely on the work of the
**[Petari](https://github.com/SMGCommunity/Petari) team** and the
**SMGCommunity**, who spent years decompiling Super Mario Galaxy back into
readable source code and gave it to everyone under CC0. Without their
patient work none of this would exist: thank you!

Thanks as well to:

- the [Dolphin](https://dolphin-emu.org/) team, whose documentation of the
  Wii's graphics and audio hardware guided the platform layer, and whose
  tools extract the disc;
- AMD for [FidelityFX CAS](https://github.com/GPUOpen-Effects/FidelityFX-CAS),
  the Inter Project for the [Inter](https://github.com/rsms/inter) typeface
  of the VR panels, and the Khronos Group for the OpenXR loader (their
  licenses are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md));
- Nintendo, for Super Mario Galaxy.

Super Mario Galaxy, Mario and their logos are trademarks of Nintendo. Super
Mario Galaxy Diorama MR is an unofficial fan project, not affiliated with or
endorsed by Nintendo, and it includes no Nintendo game data.

## License

Super Mario Galaxy Diorama MR is open source and free for everyone: its code,
tools and documentation, including the Galatea Diorama MR additions, are
released into the public domain under [The Unlicense](LICENSE). Copy them,
change them, use them, share them or sell them as you please, for any purpose,
without asking anyone.

The decompilation in `decomp/` is the Petari team's work, dedicated to the
public domain under CC0 1.0 ([decomp/LICENSE-Petari.txt](decomp/LICENSE-Petari.txt));
the port's changes to it are under the Unlicense like the rest. The few
third-party parts keep their own licenses: see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
