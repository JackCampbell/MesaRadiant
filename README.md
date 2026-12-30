![MesaRadiant](resources/bitmaps/splash.png)

# MesaRadiant

A level editor for **Black Mesa** (Source engine) VMF maps: a fork of [WifeRadiant / CRadiant](https://github.com/erysdren/WifeRadiant),
the open-source Radiant editor for idTech, Source and GoldSrc games, which itself comes from
[NetRadiant-custom](https://github.com/Garux/netradiant-custom).

> **About this fork:** everything listed under [Features](#features) was added in this fork, written with an AI assistant
> (Claude). Upstream does not accept AI-written code, so do not send these changes there.
> The brush, patch and general editing tools come from upstream.

> **Branch `source-library`:** this branch does not use [sourcepp](https://github.com/craftablescience/sourcepp).
> VPKs are read through Black Mesa's own `bin/filesystem_stdio.so`, soundscripts through its `soundemittersystem.so`
> (as the game loads them, `$gender` filled in for the speaking actor), compiled scenes (`scenes.image`) through its
> `scenefilecache.so`,
> *Entity → Physics* simulates with its `vphysics.so`, *Compiled Lighting* and *Compiled Map* read a compiled map with
> its `vrad_dll.so`, and *Game Renderer* draws brush faces with its `materialsystem.so` (on `shaderapimetal.so`), so the editor needs a Black Mesa install to read game files. The game's libraries export only `CreateInterface`,
> so VTF, KeyValues (VMF, VMT, gameinfo), FGD, binary DMX (`.pcf`) and MDL/VVD/VTX are read by the editor's own code,
> written from the layouts in the engine's headers. The q3map2 tools are not built: Black Mesa maps are compiled with
> `vbsp`, `vvis` and `vrad`. The game bridge (`radiant/bmsgame.cpp`) is built for macOS on Apple Silicon only.

> **Alpha.** Back up Hammer-made VMFs before saving them with MesaRadiant. Developed and tested on **macOS (Apple Silicon)**
> with Black Mesa and its `opfor` mod; Windows and Linux builds are not tested.

![bm_c1a0a in MesaRadiant: Game View with dynamic lights; a security guard selected, its keys in the property grid](docs/screenshots/main_window.png)

*Black Mesa's `bm_c1a0a` in Game View with dynamic lights; the selected security guard's keys in the property grid.*

## Getting started

1. Build (see [Compiling](#compiling)) and run `install/MesaRadiant.<arch>`.
2. Pick **Black Mesa** in the game dialog and set **Engine Path** (*Preferences → Game*) to the Black Mesa install folder,
   the one holding `bms/` and `bin/`.
3. For a mod, *Preferences → Game → Select mod*: Black Mesa, or **Custom** with its `fs_game` folder (for example `opfor`).
   The mod's `gameinfo.txt` decides what is mounted.
4. Set the paths of `vbsp`, `vvis`, `vrad`, `studiomdl` and `vtex` in Preferences if they are not in `<engine>/bin/`.

The FGDs are read from the gamepack: `gamepacks/bms.game/bms/bms.fgd` (with `base.fgd` and `halflife2.fgd`).
To keep the settings next to the editor (a portable copy), create an empty `settings` folder in the `install` directory.

## Features

### Game setup

- Gamepack `bms.game`. File → Open / Save start in the mod's `mapsrc` folder when it has one, else `maps`.
- `gameinfo.txt`: SearchPaths are mounted as the game does (`custom/*`, VPKs inside mounted folders), plus `InstancePath`.
  *Misc → Game Info* edits the file with syntax highlighting; *Misc → File System* shows what is mounted.
- Build menu: the compilers run directly (no temporary shell script); their output goes to the console, which is shown
  while building.

### VMF maps

- **Displacements:** loaded, drawn, saved, and edited with tools modelled on Hammer's (paint geometry/alpha, raise/lower, smooth, carve, sew, subdivide, invert alpha).
- **Visgroups:** become layers, nested; hidden visgroups load hidden; written back as visgroups.
- **Instances:** `func_instance` maps are drawn in place (with `InstancePath`).
- **Cordons**, the map version and data the editor does not edit (`dispinfo`, smoothing groups, other `editor{}` keys,
  colors, comments) are kept on save.
- `lightmapscale` is editable in the Surface Inspector.
- **Groups:** Hammer's groups (`groupid`, world `group{}` blocks) are kept and made: *Edit → Group / Ungroup*
  (Cmd+Option+G / Cmd+Option+U, Group toolbar), undoable. Clicking a member selects its group;
  *Edit → Ignore Groups* (Cmd+Option+W) picks single objects.

### Entities in the views

- `angles` rotates every entity; `pitch` and the light_spot / light_environment conventions; Source MDLs drawn with the engine's
  90° yaw; children follow `parentname`.
- Sprites for point entities from the FGD (`iconsprite`, `sprite`, env_cubemap, env_sprite, env_lensflare, ...), with alpha.
- Decals (`infodecal`) and overlays (`info_overlay`) projected on brushes and displacements; overlay corners (uv0–uv3)
  editable with **V**; outlines when selected.
- Editor drawings: light_spot inner/outer cones, prop_door_rotating swing, func_useableladder points, path_track / path_corner
  paths, env_soundscape positions, target lines. Cones, door swing and ladder points are editable with **V** (Escape or V leaves).
- Models: skins, body groups, `rendercolor`, `modelscale`, NPC `additionalequipment` weapons, the entity's sequence pose
  (`DefaultAnim` / `sequence`); animation playback (all, or near the camera).
- prop_ragdoll: lies as in the game from its `angleOverride` (the pose `wc_update_entity` saved, joints from the `.phy`);
  without one, the model's idle.
- npc_maker / env_xen_portal: a copy of the NPC it spawns, with its squad name.
- scripted_sequence: the actor waits in the idle pose; selected, it plays idle → entry → play.
- logic_choreographed_scene: selected, its SceneFile plays on its actors in the map (poses, faces, look-at, lines heard).
- Effects: particle systems (`.pcf`, info_particle_system and effect keys), move_rope / keyframe_rope (sag, material),
  env_beam (incl. lightning), env_steam, env_smokestack, env_fire, env_spritetrail, func_conveyor_bms scrolling.
  Effects of entities that start on also show in Game View.
- Materials: `$translucent`, `$alphatest`, `$additive`, `$color`, texture transforms, animated textures, water (refraction, fog, sky reflection; no planar scene mirror), `%tooltexture`.
- Sky (`skyname`), fog (env_fog_controller) and dynamic light rendering in the 3D view, with shadows (preference, toolbar).

### Entity inspector

- Properties as a list or a property grid (preference); spawnflags on their own tab; key descriptions.
- Pickers inside the value fields (icons): model, material, sound, particle effect, scene (.vcd), skybox, entity from the
  3D view (a targetname is made when it has none), angles that look at a point clicked in the 2D or 3D view; targetname "fix" button (`<classname>_<n>`).
- Entity I/O: Outputs/Inputs tabs, *Add Output* dialog with output, target (picker), input and delay.
- Class picker with model thumbnails you can turn with the mouse.

### Windows and browsers

- **Model Browser** and **Material Browser**: the Models and Textures panels as pickers (folder tree, thumbnail grid),
  opened from the model and material fields. **Particle Browser** (live preview), **Sound Browser** (play with a timer,
  edit soundscripts as properties or raw), **Skybox Browser** (cubemap preview).
- **Material Editor:** create and edit VMTs with highlighting and a texture preview; images (TGA, PNG, JPG, BMP, PSD, HDR, GIF)
  are copied to `materialsrc` and converted to VTF with `vtex`; without vtex the editor writes an uncompressed VTF
  itself (BGRA8888 or BGR888, from the image formats Qt reads: PSD and HDR need vtex). Right-click in Textures:
  *Create Material* / *Edit Material*.
- **Model Properties:** skin, body groups, animation with frame number, attachments (axes), collision model, rendercolor,
  modelscale, with a live preview.
- **Choreo Scene:** scene list, preview on the map's actors (or a stand-in), Faceposer-style **timeline** (drag events, change
  their times, double-click a channel to add), event form listing the actor model's sequences for gestures, save to `.vcd`.
- **Character Manifest:** skins, body groups, bone merge, flex (face) tab, raw text; live preview.
- **Response Context:** the response system's contexts as one searchable checklist, with the lines they trigger (playable).
- **Fog settings**, **Filters** (custom filters), **Game Info**, **File System** (*Misc*: what gameinfo.txt mounts, browsable).
- Export selected brushes to **SMD / QC**, and to **MDL** through `studiomdl` (*Brush → Export Selected to MDL*): QC editor,
  material and model preview. Paths of vtex, studiomdl, vbsp, vvis and vrad are set in Preferences; their output goes to the console.
- **Surface Inspector:** UV map preview beside the controls: drag, scale and rotate the texture by its edges and corners,
  fit edges to the face, wheel zoom, right-drag pan, snap; Escape closes it.

| Choreo Scene: timeline and preview | Character Manifest: skins, body groups, live preview |
|---|---|
| ![Choreo Scene](docs/screenshots/choreo_scene.png) | ![Character Manifest](docs/screenshots/character_manifest.png) |

| Model Properties (collision model shown) | Particle Browser | Surface Inspector: UV preview |
|---|---|---|
| ![Model Properties](docs/screenshots/model_properties.png) | ![Particle Browser](docs/screenshots/particle_browser.png) | ![Surface Inspector](docs/screenshots/surface_inspector.png) |

| Model Browser: folders and turning model thumbnails | Material Editor: VMT with highlighting, texture preview, vtex import |
|---|---|
| ![Model Browser](docs/screenshots/model_browser.png) | ![Material Editor](docs/screenshots/material_editor.png) |

### Tools and views

- Toolbar tools: place decal / overlay / entity on the surface under the camera ray (**Shift+E** for entities, Escape ends),
  rope track (move_rope then keyframe_rope, chained), path track (path_corner, chained), drop to floor, paint selection with
  the trigger / nodraw material (set in Preferences).
- Filters: nodraw, hint, invisible; **Game View** (hides editor-only entities, sprites, helpers and tool brushes).
- Render toggles (toolbar and *View → Camera*): sky, water, fog, lights, materials, animated models; ranges for light and
  animation; FPS counter with 30 s average/min/max.
- *Compiled Lighting* (toolbar and *View → Camera*, `source-library` branch): the lightmaps `vrad` baked into the
  map's last compile (the `.bsp` beside the `.vmf`, else in `<game>/maps`), read by the game's `vrad_dll.so`, laid
  over the 3D view's world brushes and displacements; read again after each compile. Brush entities and static props
  are not lit by it; faces moved since the compile show the old light.
- *Compiled Map* (*View → Camera → Compiled Map* and the Compiled Map toolbar, `source-library` branch): more of the
  last compile's `.bsp`, read by `vrad_dll.so`:
  - **Lights**: `vrad`'s world lights where the compile put them, in their colour; spot lights with their direction.
  - **Ambient Samples**: each leaf's ambient cube as a small six-coloured cube.
  - **Ambient in Render Light**: *Render Light* takes its ambient from the nearest compiled ambient cubes instead of `_ambient`.
  - **Visibility (PVS, Occluders)**: hides what the camera's visibility cluster cannot see and what a `func_occluder` hides.
  - **Occluders**: the `func_occluder` polygons.
- *Game Renderer* (*View → Camera*, `source-library` branch): brush faces drawn by the game's own `materialsystem.so`
  behind the editor's drawing, with the compile's cubemaps (`env_cubemap`) on each face; selection, handles, models and
  entities are still the editor's.
- *Render Light* and *Render Shadows* include the lights, sun and shadow casters inside `func_instance` maps.
- A map's materials, decals, sprites and particle systems load with the map (the camera's first frame draws everything once),
  so turning the camera does not stop to load textures; a large map takes a few seconds longer to open.
- Q3Radiant camera controls (preference): mouse look, A/Z/D/C, Ctrl+right drag, adjustable move/turn speed;
  Shift+click selects (whole func_ group), Shift+Alt+click cycles, Ctrl+Alt+click picks one brush; Alt+U ungroups;
  Shift+Ctrl+middle click pastes the face's surface (with material); Shift+Ctrl+click selects a face and its material in Textures.
- Far clip with slider, cubic clip in/out; 2D depth clip around the camera (the selection is always drawn); lock 2D views to the camera.
- **Physics** (*Entity → Physics*, Physics toolbar): the selected props **Drop** and settle, are **Thrown** where the camera
  looks, or get a **Push** there; they collide with world and func_detail brushes, displacements and other props, using the
  model's `.phy` hulls, mass and surface friction. A `prop_ragdoll` falls limp from the pose it shows: a body per `.phy` solid,
  held at its joints within the joints' angle limits, and lies as its `angleOverride`. Undoable. **Show Collision** (a toggle)
  draws the selected models' `.phy` hulls, what the props collide with.

  ![Physics: two ragdolls and props after Drop; right, the same with Show Collision](docs/screenshots/physics_ragdoll.png)

  *Left: two `prop_ragdoll`s and props after **Drop**. Right: the same selected, with **Show Collision**.*
- Show targetnames in 2D; Surface Inspector preview you can drag (with snap).
- On map load the camera starts 72 units above `info_player_start`, facing its angles.
- Black Mesa theme, splash, icon and About box. The Edit menu has no macOS dictation, emoji or AutoFill items.

### Fixes over upstream

- Brush drag snapping on HiDPI / external displays (moved two grid steps).
- Control+Tab switches 2D views; typing in the entity class list no longer triggers shortcuts; panel shortcuts (N, O, T, L)
  focus an open panel instead of closing it.
- Several crashes (selection callbacks, instances referencing themselves).

## Known limitations

- VMF: `viewsettings` and the `cameras` block are not kept; entity and solid ids are renumbered on save (side ids are kept, so overlays keep their faces).
- FGDs are only read from the gamepack folder.
- Water has refraction, fog and sky reflection, but no reflection of the scene.
- Particles, beams and other effects are previews written for the editor, not the game's renderer; some look different.
- *Compiled Map* and *Compiled Lighting* show the last compile: things moved or added since are not in it, and
  *Visibility* also hides what was built outside the compiled map. *Compiled Lighting* with *Render Light* lights twice
  (too dark); use one of them.
- *Game Renderer* draws brush faces only: displacements, models, sprites and overlays are the editor's, and the faces
  have no lightmaps.
- Physics runs in the game's own `vphysics.so` (IVP), set up as the game does; world brushes use the "default" surface
  property, a .phy's `collisionrules` block is not read, and unselected ragdolls are not obstacles.
- Choreo preview: *face* events (turning the body) are not shown; actors on the stand-in model do not look at targets.

## Compiling

Requires CMake, Qt 6 (Core, Gui, Widgets, Svg, OpenGL, OpenGLWidgets) and the `lzma.h` header (xz). The other
dependencies (libxml2, zlib-ng, pugixml, stb, assimp, ...) are fetched by CMake on the first configure, which needs a
network connection.

`radiant/bmsgame.cpp` talks to the game's file system interface and is compiled against the headers of a Black Mesa
source tree whose `public/` matches the game's `bin/` libraries. That tree is not part of this repository: point
`MESARADIANT_SOURCE_SDK` at it (the folder holding `public/filesystem.h`).

macOS (Homebrew):

```bash
brew install cmake qt xz
cmake -B build -S . -DCMAKE_PREFIX_PATH=/opt/homebrew -DMESARADIANT_SOURCE_SDK=/path/to/blackmesa-source
cmake --build build -j8
```

Linux: install your distro's Qt 6 development packages (base and svg), then the same `cmake` commands without the prefix path.

The editor is placed with its data under `install/` (`install/MesaRadiant.<arch>`).

## Credits

- [erysdren](https://github.com/erysdren) and the [WifeRadiant / CRadiant](https://github.com/erysdren/WifeRadiant) contributors
- [sourcepp](https://github.com/craftablescience/sourcepp) (used by the `main` branch)
- [NetRadiant](https://netradiant.gitlab.io/)
- [NetRadiant-custom](https://github.com/Garux/netradiant-custom)
- [MRVN-Radiant](https://github.com/MRVN-Radiant/MRVN-Radiant)
- [GtkRadiant](https://icculus.org/gtkradiant/)
- [FTEQW](https://github.com/fte-team/fteqw)
- [Sean Barrett](https://github.com/nothings/stb)
- [Hammer-Hotspots](https://github.com/koerismo/Hammer-Hotspots)
- [vmap](https://code.idtech.space/vera/vmap)
- [midna w.](https://superhell.org)
- [pandoc-ext/include-files](https://github.com/pandoc-ext/include-files)
- [Paril](https://github.com/Paril/)

