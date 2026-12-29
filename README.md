![MesaRadiant](resources/bitmaps/splash.png)

# MesaRadiant

A local fork of [CRadiant / WifeRadiant](https://github.com/erysdren/WifeRadiant), the open-source,
cross-platform level editor for idTech, Source Engine, and GoldSrc based games, extended for
**Black Mesa** (Source) VMF maps.

> **About this fork:** the changes listed under [MesaRadiant additions](#mesaradiant-additions) are not
> from upstream and were written with an AI assistant (Claude). Upstream does not accept AI code (see below),
> so do not submit them there. This copy is local-only.

The rest of this file, from the Patreon line on, is upstream's README with its lists updated where this fork
closes an item, and its screenshots replaced by Black Mesa ones (`docs/screenshots`).

Nightly, weekly, and monthly builds can be found [on my Patreon](https://www.patreon.com/c/erysdren).

# NO AI CODE OR CODE CONTRIBUTIONS WILL BE USED, ACCEPTED OR CONSIDERED FOR THIS PROJECT.

## THIS PROJECT IS STILL IN AN EARLY ALPHA STATE!<br/>DO NOT OVERWRITE HAMMER-MADE VMFS WITH THIS!<br/>MAKE BACKUPS!

![bm_c1a0a in MesaRadiant: Game View with dynamic lights; a security guard selected, its keys in the property grid](docs/screenshots/main_window.png)

*Black Mesa's `bm_c1a0a` in Game View with dynamic lights; the selected security guard's keys in the property grid.*

Upstream's screenshots (Half-Life 2, Quake 3, Doom 3, Portal) are in [`.github/`](.github).

## FAQ

- Q: How do I load an FGD in the editor?
	- A: FGDs must be placed inside the CRadiant gamepack directory, like so: `CRadiant/gamepacks/hl2.game/hl2/halflife2.fgd`
- Q: How do I load WADs for GoldSrc/Quake games?
	- A: Unfortunately there is currently no way to manage WADs, CRadiant will automatically load any WADs it finds in the game directory, i.e. `Half-Life/valve/halflife.wad`
- Q: How do I make CRadiant a "local" installation?
	- A: Create an empty folder called "settings" in the CRadiant directory and the editor will save settings into there instead.

## MesaRadiant additions

### Black Mesa setup

- Gamepack `bms.game` (`gamepacks/bms.game/bms/*.fgd`). Point the game path at the Black Mesa install.
- Mods: *Preferences → Game → Select mod*: Black Mesa, or **Custom** with any `fs_game` folder (for example `opfor`).
  The mod's `gameinfo.txt` decides what is mounted.
- `gameinfo.txt`: SearchPaths are mounted as the game does (`custom/*`, VPKs inside mounted folders), plus `InstancePath`.
  *Misc → Game Info* edits the file with syntax highlighting.
- File → Open / Save start in the mod's `mapsrc` folder when it has one, else `maps`.
- Build menu: compilers run directly, without writing a temporary shell script; the console is shown while building.

### VMF maps

- **Displacements:** loaded, drawn, saved, and edited with tools modelled on Hammer's (paint geometry/alpha, raise/lower, smooth, carve, sew, subdivide, invert alpha).
- **Visgroups:** become layers, nested; hidden visgroups load hidden; written back as visgroups.
- **Instances:** `func_instance` maps are drawn in place (with `InstancePath`).
- **Cordons, cameras, version info** and data the editor does not edit (smoothing groups, other `editor{}` keys) are kept on save.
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
  camera, angles from a point clicked in 2D; targetname "fix" button (`<classname>_<n>`).
- Entity I/O: Outputs/Inputs tabs, *Add Output* dialog with output, target (picker), input and delay.
- Class picker with model thumbnails you can turn with the mouse.

### Windows and browsers

- **Model Browser**, **Material Browser** (texture-panel style grid, preview), **Particle Browser**, **Sound Browser**
  (play with timer, edit soundscripts as properties or raw), **Skybox Browser** (cubemap preview).
- **Material editor:** create/edit VMTs with preview; image (TGA, PNG, JPG, PSD...) → VTF conversion. Right-click in Textures: new material.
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

### Fixes

- Brush drag snapping on HiDPI / external displays (moved two grid steps).
- Ctrl+Tab switches 2D views; typing in the entity class list no longer triggers shortcuts; panel shortcuts (N, O, T, L)
  focus an open panel instead of closing it.
- Several crashes (selection callbacks, instances referencing themselves).

## Compiling

On Linux, building requires the `libxml2-devel`, `qt6-qtbase-devel` and `qt6-svg-dev` packages
(note that package names vary by distro).

```bash
cmake -Bbuild -S.
cmake --build build
```

A fully prepared copy of the editor will be placed under the `install`
directory (`install/MesaRadiant.<arch>`). sourcepp is pinned at v2026.11.1.

## Credits

- [sourcepp](https://github.com/craftablescience/sourcepp)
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

## Supported games

| Game | Overall Support | Notes |
|---|---|---|
| Quake | Good | WAD support needs work. |
| Quake II | Great | |
| Quake III Arena | Excellent | |
| DOOM 3 | Good | Occasional crashes when using patch meshes. |
| Half-Life | Good | WAD and MDL support both need work. |
| Half-Life 2 | Okay | No displacements, visgroups, and many other limitations. See below. |
| Vampire: The Masquerade - Bloodlines | Bad | No MDL support. |
| Portal 2 | Bad | No instances. |
| Black Mesa | Good (MesaRadiant) | Displacements, visgroups, instances, I/O, decals/overlays, particles, choreo. |

## Features

### Can Do

- Load VMF maps
	- ~~FIXME: Discards Displacements.~~ (MesaRadiant)
	- ~~FIXME: Discards Visgroups.~~ (MesaRadiant)
	- FIXME: Discards some metadata, like `viewsettings` and `mapversion`.
	- ~~FIXME: Discards Cordons.~~ (MesaRadiant: kept as read)
	- ~~FIXME: Discards Cameras.~~ (MesaRadiant: kept as read)
	- FIXME: Discards VMF object IDs
- Save VMF maps
	- ~~FIXME: Sometimes solids are saved incorrectly and then the map won't compile.~~
- Load VMT materials
	- ~~FIXME: Doesn't prioritize loading the `%tooltexture` VTF before `$basetexture`.~~
- Load VTF textures
	- ~~FIXME: something's wrong with the code somewhere and it can't load **loose** VTFs. need to fix.~~
- Load files from VPKs, GMAs and GCFs
	- FIXME: Doesn't support "old style" VPK layouts, like from Source SDK 2006.
	- ~~TODO: Support VTMB VPKs. They can already be loaded by sourcepp, but my code assumes that the filenames end with `_dir.vpk`, which the VTMB ones don't.~~
	- ~~TODO: Support Garry's Mod GMAs. They can already be loaded by sourcepp, but my code needs some adjustments for it to work right.~~
- Load MDL models
	- ~~FIXME: Only loads the first MDL surface, so some models are missing chunks.~~
- Compile Maps
- Load FGDs
	- FIXME: Only loads them from gamepacks directory.
	- ~~FIXME: Doesn't load choice/list keyvalues.~~
	- ~~FIXME: Doesn't write default keyvalues to the saved map, like Hammer does.~~
	- ~~FIXME: Discards Source Entity I/O keys.~~
	- FIXME: Duplicates keys and choices in some cases.
- Hotspot Texturing (like Hammer++ and Source 2 Hammer)
- Optionally parse Source Engine format `gameinfo.txt`
	- Any gamepack type can use it for mounting directories into the editor, not just Source
	- Supports `custom/*` recursive directory mounting, like Source does

### Can't Do (yet):

(MesaRadiant does all five below; see [MesaRadiant additions](#mesaradiant-additions).)

- Displacements
	- Might be a tough challenge to modify Patch support into Displacement support. I was told that [FTEQW](https://github.com/fte-team/fteqw) has code for converting Displacements into Q3-style bezier curves.
- Source Entity I/O
	- Mostly a UI issue. In the short term it will be better to just document the plaintext format of I/O strings, and make sure they don't get merged in the saved VMF.
	- **NOTE**: All Source Entity I/O strings have the following format: `target,inputName,dataString,delayinSeconds,numUses`, so you could enter them manually as entity keys.
- Visgroups
	- May require some restructuring of Radiant internals to achieve. Radiant's "layers" system doesn't seem to be the same.
- Decals
	- Probably should look at [TrenchBroom](https://github.com/TrenchBroom/TrenchBroom/)'s implementation for reference.
- Instances
	- Could be done similarly to TrenchBroom's linked groups, but allowing them to be loaded from external files.
	- For non-Source gamepacks, will require a "map export" feature to merge all the groups/instances.

### To Do:

- Improve WAD handling for GoldSrc gamepacks
	- Allow you to choose which WADs get mounted instead of mounting all the ones it can find
	- Write `wad` keyvalue in the `worldspawn` entity so GoldSrc compile tools can work properly
- Allow you to pick which texture directories to load (like TrenchBroom)
- Add read/write support of [J.A.C.K.](https://store.steampowered.com/app/496450/JACK/) map files for better GoldSrc developer interop
- Add read-only support of Worldcraft map files for loading legacy GoldSrc maps
- Simple prefab system
	- Support Worldcraft `.ol` prefab libraries
	- Support general prefabs loaded from a folder
- Parse TrenchBroom-specific map keys
	- Convert TrenchBroom map layers into Radiant map layers
- ~~Replace the external PNG and JPG loaders with `stb_image` for less dependencies~~
- Replace `libxml2` with [`pugixml`](https://pugixml.org/)
- See if a web-based version (with Emscripten and WASM) is possible
- Use Qt resource system to pack essential files into the executable so they arent sitting around loose
- Add system-wide search paths for additional gamepacks on all platforms
- Remove the version checking stuff with the `RADIANT_MAJOR`/ `RADIANT_MINOR` files
- Move asset loading to a thread so it doesn't lock up the whole program when loading a big map
- Project manager window
- Gamepack editor window
- Embed Surface Dialog window in Textures group panel
- Quake 4 support / improved idTech 4 support
	- ~~Fix entity definitions not loading~~
	- ~~Add realtime lighting preview~~
	- Fix crash when entering vertex editing mode on patches in idTech4 maps
- Nuclide support
	- Support patchDef2WS and patchDef3/patchDef3WS in q3map2
- ~~Support Ghoul 2 models (GLA/GLM)~~
- Add physics sim bakes with [Box3D](https://github.com/erincatto/box3d)
- ~~Add `func_breakable_surf` hack (also, investigate other entity-specific Hammer hacks)~~
- ~~Add filter/search to model browser~~ (MesaRadiant)
- ~~Show model skins~~ (MesaRadiant)
- Import tb2pov.py tool I made and add a POV-Ray gamepack (why not?)
- ~~Investigate inverted angles for stuff like `light_spot` and `light_environment`~~ (MesaRadiant)
- ~~Investigate inverted angles for certain types of Source MDLs (sourcepp issue?)~~ (MesaRadiant)
- ~~Support `pitch` keyvalue seperate from `angle` and `angles`~~ (MesaRadiant)
- ~~Support rendering images and `.spr` files as sprites in-editor~~ (MesaRadiant)
- ~~Add shader directory exclusion stuff to hide `models` directory~~
	- ~~Respect `@MaterialExclusion` in FGDs~~
- ~~Hotspot texturing~~
	- ~~[https://developer.valvesoftware.com/wiki/Hotspot_texturing](https://developer.valvesoftware.com/wiki/Hotspot_texturing)~~
	- ~~[https://github.com/koerismo/Hammer-Hotspots](https://github.com/koerismo/Hammer-Hotspots)~~
	- ~~[https://wiki.stratasource.org/modding/formats/vtf-hotspot-resource](https://wiki.stratasource.org/modding/formats/vtf-hotspot-resource)~~
	- ~~[https://wiki.stratasource.org/modding/formats/vtf-hotspot-text-format](https://wiki.stratasource.org/modding/formats/vtf-hotspot-text-format)~~
	- ~~sourcepp supports `.hot` files and VTF hotspot resources~~
- ~~Optionally parse Source Engine `gameinfo.txt`~~
- make `q3map2`/`wrmap` a library with a thin CLI wrapper for easier embedding into other applications
- Drop `assimp` dependency (it uses AI code)

### Random feature highlights

(Note that this feature list is copied entirely from [NetRadiant-custom](https://github.com/Garux/netradiant-custom))

* WASD camera binds
* Fully supported editing in 3D view (brush and entity creation, all manipulating tools)
* Uniform merge algorithm, merging selected brushes, components and clipper points
* Free and robust vertex editing, also providing abilities to remove and insert vertices
* UV Tool (edits texture alignment of selected face or patch)
* Autocaulk
* Model browser
* Brush faces extrusion
* Left mouse button click tunnel selector, paint selector
* Numerous mouse shortcuts (see help->General->Mouse Shortcuts)
* Focus camera on selected (Tab)
* Snapped modes of manipulators
* Draggable renderable transform origin for manipulators
* Quick vertices drag / brush faces shear shortcut
* Simple shader editor
* Texture painting by drag
* Seamless brush face<->face, patch<->face texture paste
* Customizable keyboard shortcuts
* Customizable GUI themes, fonts
* MeshTex plugin
* Patch thicken
* All patch prefabs are created aligned to active projection
* Filters toolbar with extra functions on right mouse button click
* Viewports zoom in to mouse pointer
* \'all Supported formats\' default option in open dialogs
* Opening *.map, sent via cmd line (can assign *.map files in OS to be opened with radiant)
* Texture browser: show alpha transparency option
* Texture browser: search in directories and tags trees
* Texture browser: search in currently shown textures
* CSG Tool (aka shell modifier)
* Working region compilations (build a map with region enabled = compile regioned part only)
* QE tool in a component mode: perform drag w/o hitting any handle too
* Map info dialog: + Total patches, Ingame entities, Group entities, Ingame group entities counts
* Connected entities selector/walker
* Build->customize: list available build variables
* 50x faster light radius rendering
* Light power is adjustable by mouse drag
* Anisotropic textures filtering
* Optional MSAA in viewports
* New very fast entity names rendering system
* Support \'stupid quake bug\'
* Arbitrary texture projections for brushes and curves
* Fully working texture lock, supporting any affine transformation
* Texture locking during vertex and edge manipulations
* Brush resize (QE tool): reduce selected faces amount to most wanted ones
* Support brush formats, as toggleable preference: Axial projection, Brush primitives, Valve 220
* Autodetect brush type on map opening
* Automatic AP, BP and Valve220 brush types conversion on map Import and Paste
* New bbox styled manipulator, allowing any affine transform (move, rotate, scale, skew)
* rendering of Q3 shader based skyboxes
* Incredible number of fixes and options
