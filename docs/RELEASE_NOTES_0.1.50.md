# Super Mario Galaxy Diorama MR v0.1.50

This release keeps more of Super Mario Galaxy inside the immersive diorama,
extends tabletop placement to every presentation mode, and adds a complete
optional left-handed control layout. It was tested on Meta Quest 3S before
publication.

The Android package remains
`com.galateainteractive.galaxyquest.tabletopmr`, separate from upstream
GalaxyQuest, so both apps can remain installed. Each app keeps its own game
files, settings and saves.

## Highlights

- **Immersive cutscenes are enabled by default.** Real-time scripted scenes,
  galaxy arrivals and other events remain in the diorama whenever valid 3D
  geometry and a game camera are available. File selection, actual menus,
  pre-rendered movies and unsupported special views still use the virtual
  screen.
- **Stereoscopic 3D is enabled by default** for real-time 3D scenes that do
  use the virtual screen. Pre-rendered 2D movies remain 2D.
- **Diorama placement now works with passthrough off.** Either grip can move
  the world in Static Diorama or the original moving presentation; both grips
  resize and rotate it. The optional **Keep view on new level** setting
  preserves the chosen position, size and angle across level transitions.
- **Narrative hand HUD layout is clearer.** Opening captions and other wide
  narrative cards stay together above the left hand and remain there briefly
  after a scripted camera hint ends. Normal gameplay counters continue to use
  the compact two-hand layout.
- **Left-handed controls are optional on the Motion tab.** They move Wii
  Remote pointing, tilt and shake to the left controller, make its trigger
  shoot star bits, move Z to the right trigger, and use X to confirm pointer
  menus. A remains jump and talk during gameplay, and all other controls keep
  their normal sides.
- **Meta recording recovery now refreshes the OpenXR session after returning
  from the gameplay overlay.** This prevents the doubled image that could
  appear only while moving the head after stopping a system recording.

## Defaults for a clean installation

- Mixed-reality Diorama with Passthrough: on
- Static Diorama: on
- Immersive cutscenes: on
- Stereoscopic 3D for virtual-screen 3D scenes: on
- Room color tint: on; rendered Sky background: off
- Keep view on new level: off
- Mario gloves: on; Hand HUD: on
- Spatial game audio: on
- Left-handed controls: off
- Effect quality: Adaptive
- Lowest resolution: 0.70; highest resolution: 1.60
- Smooth motion/Application SpaceWarp: on at 120 Hz

Existing installations keep values already saved in `petari_vr.ini`. New
settings use the defaults above until the player changes them.

## Install

Use `Super-Mario-Galaxy-Diorama-MR-Installer-windows-x86_64.exe` with your own
Super Mario Galaxy ISO, RVZ, WBFS, NKit ISO or extracted disc folder. The
release contains no Nintendo game data. Updating an existing installation
preserves that app's converted game files, settings and saves. Installing
beside upstream GalaxyQuest creates a separate copy because Android isolates
the two package data directories.

## Credits and licenses

The Diorama MR concept, direction and testing are by Galatea Interactive and
the implementation was developed in collaboration with OpenAI Codex, on top
of bigmak94's GalaxyQuest native VR port and the Petari decompilation by
SMGCommunity. See `LICENSE`, `decomp/LICENSE-Petari.txt` and
`THIRD_PARTY_NOTICES.md` for the project and bundled component notices.
