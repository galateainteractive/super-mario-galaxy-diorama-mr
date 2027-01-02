# Super Mario Galaxy Diorama MR

This fork opens Super Mario Galaxy as a transparent mixed-reality tabletop on
Meta Quest 3 and Quest 3S. The marked galaxy sky is omitted while passthrough
is active, leaving the level, characters and effects floating in the real
room. Real-time scripted scenes stay immersive by default; actual menus,
pre-rendered movies and unsupported special views use the virtual screen.

## Diorama controls

- Hold either controller's grip and move the controller to drag the diorama.
- Hold both grips and move both controllers to translate it.
- With both grips held, spread or close the controllers to resize it.
- With both grips held, turn the line between the controllers to rotate it.
- The same placement gestures work with passthrough off, in Static Diorama
  and the original moving presentation.
- The existing right-stick camera/turn controls, gameplay buttons and laser
  pointer remain available. A manipulating hand is temporarily withheld from
  the game's grip/shake actions so placement does not trigger gameplay input.

Passthrough and diorama mode are enabled by default in this fork. They can
still be changed in the in-headset settings panel. Placement is bounded to the
room in front of the player so the scene cannot disappear through an
accidental gesture.

## Diorama settings

The pause menu opens the VR settings panel in front of the current headset
position. Its Diorama MR additions include:

- **Recenter diorama** puts Mario in front of the player at the widest zoom.
  Holding the Meta button does the same in Static Diorama and preserves the
  selected zoom in the moving Diorama mode.
- **Static diorama** is enabled by default and stops automatic world
  translation and gravity rotation. In this mode two grips can rotate the
  miniature freely around Mario. The model does not correct itself when Mario
  runs around a planet, so the player can deliberately see and control him on
  a wall or upside down. **Align static world** is the optional one-shot action
  that puts Mario upright again. Sudden pipe and zone warps recenter
  automatically; the normal Mario-following presentation remains available by
  turning this option off.
- **Keep view on new level** optionally preserves the chosen position, scale
  and angle across transitions instead of applying the automatic placement.
- Movement remains headset-relative, including while Mario is underneath a
  planet in static mode.
- **Spatial game audio** in the **Game** tab uses the headset as Galaxy's 3D
  sound listener while retaining a quiet floor for distant Mario and world sounds.
- **Mario gloves** places the game's own glove meshes over the player's hands
  at a fixed real-world size. **Hand HUD** moves the small gameplay counters
  to cards above the hands. Dialogue, character text and menus continue to use
  the full panel so text is not cropped. Both options are enabled by default
  and can be changed independently on the **Game** tab.
- **Star Bit Vacuum** is an optional accessory, disabled by default in the
  **Game** tab. With it enabled, grab the collector at your hip using your
  pointing hand, aim to collect bits and use that hand's trigger to shoot.
  Release the grip to holster it. Its glass reservoir holds up to 18 visible
  Star Bits, reflecting their collected colors and removing one when fired.
  The display limit does not limit the game's Star Bit balance. Shaking the
  held collector moves the bits and produces directional glass taps.
- **Sky background** softly restores the level's rendered sky behind the
  miniature. It is optional and off by default because it replaces part of the
  real-room look and costs an additional small sky pass per eye.
- **Room color tint** keeps the real passthrough image and applies a native
  Quest colour LUT derived from the current world's scene palette. It is the
  lighter of the two colour treatments, and the two options are independent.
  The room tint is enabled by default; the rendered sky background is not.
- The **Level** tab selects a galaxy and mission and enters it directly from
  gameplay. It is intended for testing and does not alter save progress.
- **Immersive cutscenes** keeps real-time scripted scenes and galaxy arrivals
  in the diorama and is enabled by default. **Stereoscopic 3D** is also enabled
  by default for real-time 3D scenes shown on the virtual screen.
- **Left-handed controls** moves Wii Remote pointing, tilt and shake to the
  left hand, swaps the B/Z trigger roles and uses X to confirm pointer menus.
  It is available in the **Game** tab.

## Camera and dialogue options

The **Camera** tab brings the turning and comfort controls together:

- **Vertical camera orbit** (off by default) lets the right stick orbit up
  and down around Mario in moving immersive VR. Press the stick to open
  first-person look when needed.
- **Smooth camera turning** (off by default) controls both horizontal turning
  and optional vertical orbit. With it off, turns happen in steps; with it on,
  the **Turn speed** adjusts the smooth rotation.
- **Auto camera fading** (off by default) restores comfort blinks on automatic
  camera cuts in GalaxyQuest VR. Manual snap turns keep their comfort blink.
- **Mission intro fade** (off by default) restores the dark visual transition
  during immersive mission arrivals independently of the automatic camera fade.
  Some brief transition imagery can become visible with this option off.
- **Fixed view on gravity change** stays enabled by default in the supported
  GalaxyQuest VR gravity-arrow and honeycomb sections.
- Space Junk Galaxy's first mission, **Pull Star Path**, also uses smoother
  automatic camera realignment and player tracking during normal GalaxyQuest
  VR gameplay.
- When aiming a cannon in either Diorama or GalaxyQuest VR, the game opens
  its aiming view on the virtual screen. The controller points at the sight,
  and the previous immersive view resumes when aiming ends.

The **Game** tab also offers **Live world during dialogue** (experimental,
off by default), which lets scenery and enemies continue moving while Mario
is talking during an immersive NPC conversation. **See through scenery** is
now in **Picture**. All options keep their previous saved values when updated.

Rendering uses dynamic resolution. **Lowest resolution** is the quality floor;
the renderer raises resolution again when GPU time permits. Some galaxies,
particularly those with large oceans, many objects or complex effects, can
run at lower frame rates. Comfort and sensitivity to reduced smoothness vary
between players. A clean installation starts at `0.70`. If a demanding area
feels uneven, open the **Picture** tab and try `0.65`, or `0.50` when smoothness
matters more than image sharpness. Lighter scenes can still render above this
floor. You can also turn **Passthrough** off temporarily to reduce GPU load.
Static Diorama, grab controls, rotation and zoom remain available with the
game's background. Further optimization of demanding stages is planned.

## Installing beside standalone GalaxyQuest

The package is
`com.galateainteractive.galaxyquest.tabletopmr`, separate from the upstream
`com.galaxy.quest`, so both APKs can remain installed. The self-contained
Windows installer accepts a user-owned ISO, RVZ, WBFS or an already extracted
disc folder, converts it, installs the APK and copies the result to the Quest:

```text
Super-Mario-Galaxy-Diorama-MR-Installer-windows-x86_64.exe
```

For a manual installation, install the APK and then copy converted game data
with:

```text
python tools/push_data.py PATH_TO_CONVERTED_GAME
```

The data goes to
`/sdcard/Android/data/com.galateainteractive.galaxyquest.tabletopmr/files/game`.
The setup panel can also locate a converted folder in shared headset storage
after storage access is granted.

## Test limitations

GalaxyQuest's existing renderer supplies the geometry, and the MR cutout is
reconstructed from its color alpha and depth. A level or effect that draws an
unmarked full-screen backdrop may still leave an opaque patch and will need a
targeted renderer rule after headset testing. Transparent particles can also
expose edge halos that are not obvious in the desktop simulator. The native
passthrough colour LUT is available on Quest 3 and Quest 3S; unsupported
headsets simply keep ordinary passthrough.

Game data, converted disc files, saves, APKs, logs and local build directories
are deliberately excluded from the repository.
