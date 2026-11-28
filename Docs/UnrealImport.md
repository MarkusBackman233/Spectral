# Importing Unreal Engine assets (Fab / Marketplace packs)

Packs bought on Fab that only download "for Unreal Engine" are uncooked `.uasset` files. Spectral doesn't read
`.uasset` (Unreal's own versioned serialization): **Unreal reads them**. `Tools/UnrealImport/unreal_import.py`
drives an installed Unreal Editor headless to export them, then converts the result into a Spectral project:
static meshes, textures, materials, and the pack's map as a scene.

Licensing: content bought under Fab's Standard License may be used in other engines. Epic's own samples (Paragon,
City Sample, free Megascans "UE only") may not, ask the user where the pack comes from if it isn't clear.

## Running it

Needs: an Unreal Engine 5 install (found through the Epic launcher, or `--ue`), Python with Pillow and numpy, and
a built Spectral (`x64/Debug/Application.exe`, or `--spectral`).

```sh
cd Tools/UnrealImport
python unreal_import.py --pack "C:/ProgramData/Epic/EpicGamesLauncher/VaultCache/<Pack>/data/Content/<PackName>" \
    --project "C:/Projects/Spectral/<NewProject>"
```

- `--pack` is the folder that holds the pack's `.uasset` files. Packages refer to each other by their content path
  (`/Game/VFX/Realistic_Starter_VFX_Pack_Vol2/...`), so the junction is made at the path the pack was built at, read
  from the package names inside its files (`detect_mount`), even when the folder was renamed on disk since. `--mount`
  overrides it. Launcher downloads ("Add to project" never needed)
  sit in `C:\ProgramData\Epic\EpicGamesLauncher\VaultCache\<id>\data\Content\<PackName>`. It is only read: a
  directory junction links it into a throwaway Unreal project, and the junction is removed at the end, also after
  an error (`os.rmdir`, never `shutil.rmtree` or `Remove-Item -Recurse` on the link, those follow it into the pack).
- `--project` is a Spectral project folder, created with an empty scene if it doesn't exist. Assets go to `Meshes/`,
  `Textures/`, `Materials/`, the map to `Scenes/<MapName>.json` (made the start scene).
- Try it first with `--limit 4` (four meshes, their textures and materials, a scene with what they cover), on a
  scratch project.
- `--steps setup,inventory,meshes,textures,materials,import,map` reruns parts. Work files (exports, logs,
  `inventory.json`, `map.json`) stay in `--work` (default `%TEMP%/SpectralUnrealImport/<PackName>`), so a later
  step can be rerun without exporting again. `--map none` skips the scene, `--max-size 4096` keeps 4K textures.
- Long: Unreal builds every mesh before exporting it (seconds for big ones), a 300 mesh / 200 texture pack takes
  about 30 minutes. Run it in the background and check the printed progress.
- Disk: textures are exported as 4K PNGs (~30 MB each) in batches of 40 and deleted after conversion. The result is
  small (2K BC compressed: a 170 texture pack is ~550 MB).
- Never run two Unreal instances on the same work folder at once.

## What it does

1. **inventory** (`ue_inventory.py` in Unreal): every mesh's material slots, every material's texture / scalar /
   vector parameters (instances report their effective values), blend mode and two-sidedness, every texture's
   settings, the maps.
2. **map** (`ue_map_export.py`): world matrices of every static mesh component (instanced ones per instance) with
   per object material overrides, and the point / spot lights. Done before the textures, the overrides decide which
   extra materials are needed.
3. **meshes** (`ue_export.py`): FBX without collision and LODs.
4. **textures**: only the ones the used materials need (base color, normal, ORM; detail, blend and mask textures are
   skipped), exported as PNG (Unreal's source art), converted to DDS with all mips:
   - base color BC1, BC3 when a masked or translucent material uses it and the texture has alpha;
   - normal maps BC5 (x and y). `GBuffer_PS` rebuilds z when blue reads 0. Unreal normal maps are DirectX style
     (green down) and look right in Spectral unchanged;
   - Unreal ORM(H) (R occlusion, G roughness, B metallic, H height in alpha) becomes Spectral's combined texture
     (R metallic, G roughness, B AO): R and B swapped, used with `CombinedMaterialTexture`.
   Formats are UNORM, not SRGB, like Spectral's PNG path (albedo is linearized in `PBR_PS`).
5. **materials**: one `.material` per used Unreal material, named like it (the FBX material names are the Unreal
   material names, and the importer reuses an existing `.material` of that name). Tints are converted from linear
   to gamma. Translucent materials get `DitheredAlpha`, without an alpha texture (glass, fog) a fixed alpha
   (0.12 to 0.5). Two-sided turns backface culling off.
6. **import**: the Spectral editor imports every FBX (`-editorscript` with `importfolder` / `import`), then the
   `.model` files are turned upright. Assimp brings Unreal's FBX in as Spectral (x, y, z) = Unreal (x, -y, -z)
   (lying on its side, cm converted to m), the tool rotates positions, normals and tangents to Spectral (x, y, z) =
   Unreal (x, z, -y). Both engines are left handed, so this is a rotation and nothing is mirrored (check a sign with
   text). A model is rotated once (list in the work folder), re-importing it resets that.
7. **scene**: placements become objects grouped by the pack's mesh folders. Everything gets static collision
   (Collision Shape Auto = the model's triangles) except the `Decals` and `Effects` folders and thin clutter
   (`NO_COLLISION`: wires, cables, rebar, chains...). View > Physics Shapes (Ctrl+Shift+P) shows the result, Unreal world matrices `M` become `A^-1 * M * A` (row vectors, translation / 100). Lights: lumens to
   candela, Spectral `Attenuation` = 0.2 x candela, at most `0.005 * (3 * radius)^2` so the range (Spectral derives it
   from the attenuation) stays within 3x Unreal's attenuation radius. Without that cap a few bright spots lit the
   whole level red. Spot lights are turned to shine along z.

## Checking the result (do this, the conversion is heuristic)

- The tool warns when a converted texture is all black. That was the worst bug of the first import: Pillow
  premultiplies RGBA by alpha when resizing, and Unreal exports alpha 0 for textures that don't use it, so color
  went black (walls rendered black and mirror-like through a black ORM). Every resize is per channel now.
- Screenshots of the scene with an editor script (`ini`, `layout`, `camera`, `shot`, see `Editor/EditorScript.h`).
  Good camera spots are next to the lights of `map.json`. Look for black or mirror-like surfaces (ORM), pink or
  colored casts (lights too strong), objects lying on their side or floating (axes), mirrored text.
- Material parameter names differ between packs. `BASE_PARAMS`, `NORMAL_PARAMS`, `ORM_PARAMS` and `TINT_PARAMS` at
  the top of `unreal_import.py` list the names it looks for. Look at a few materials in `inventory.json` of a new
  pack and add its names when textures are missing. Packs with separate roughness / metallic / AO textures instead
  of ORM aren't handled yet (they would go to the material's Roughness / Metallic / AmbientOcclusion slots).

## Particle systems (Cascade)

Step `particles` (in the default steps, a no-op for packs without particle systems). For a pack that is only effects:

```sh
python unreal_import.py --pack "<...>/Content/VFX/Particles" --project "C:/Projects/Spectral/StarterVFX" \
    --steps setup,particles --map none
```

- `ue_particles.py` writes every `ParticleSystem` as T3D text (Unreal's generic object exporter: the system with
  its emitters, LOD levels, modules and distributions, every property that differs from its archetype; Cascade's
  emitter list isn't visible to Python), the materials they use as T3D too (the graph), and `materials.json`
  (blend mode, shading model, texture parameters, mesh emitters' meshes with their bounds).
- `cascade.py` parses T3D (`parse_t3d`, `parse_value`), evaluates distributions (`Distribution`: constants, uniform
  ranges, constant / uniform curves, linear between keys; fields equal to the archetype are missing from the text,
  the raw property's baked `MinValue` / `MaxValue` fill them in) and follows a material's graph from its outputs
  (`analyze_material`, outputs are on the `MaterialEditorOnlyData` subobject in UE5) to the texture and channel that
  give the color and the opacity. ParticleSubUV samples (the flip book) win over plain samples, normal maps are never
  the color, UV inputs are not followed.
- Each material is baked into one RGBA flip book, `Textures/Particles/<Material>_Particle.dds` (BC3 with mips), by
  `material_bake.py`: it evaluates the material's graph numerically over every pixel of its textures (numpy;
  Multiply / Add / Power / Clamp / Lerp / masks / parameters / texture samples with their UV inputs...), with the
  particle color white, the time at 0, Particle Random 0.5 and Dynamic Parameters at the emitters' averages. rgb is the
  color output (emissive for unlit, base color for lit materials) divided by its 99.5th percentile, which becomes the
  material's HDR multiplier (`emissive_scale`: the sparks' x1000 parameter, explosions x10000), alpha the opacity
  output. Lit materials whose emissive outshines the base color (explosions) are drawn unlit. Flip books with a
  large range (bright core 30x the median) are stored with a steeper curve (`TextureCurve` 2: color^(1/4.4), the
  particle shader decodes color^(2.2 x curve)), otherwise dark smoke rounded to black. Unknown nodes evaluate to 1
  and are printed. Every texture a graph samples is exported; float sources have no PNG exporter, `ue_export.py`
  falls back to EXR (read with OpenCV, `OPENCV_IO_ENABLE_OPENEXR`).
- Each system becomes an effect, `Effects/Particles/<System>.vfx` (`cascade_vfx.py`), and a prefab
  `Prefabs/Particles/<System>.prefab` with an Effect Component playing it (and a point light for looping systems with
  a Light module). Every Cascade emitter (LOD 0) is an emitter of the effect, every module the matching Spectral
  module, every distribution a Value: constants, uniform ranges (`Random`, per component unless the axes are locked),
  constant curves (`Curve`) and uniform curves (`RandomCurve`) with Unreal's interpolation modes (Linear, Auto =
  Smooth, User / Break = Cubic with their tangents, Constant = Step). Spawn-time curves run on the emitter's time in
  seconds (`EmitterAge` with `Range` [0, 1 / duration]), over-life curves on the particle's age. Positions and
  velocities go from Unreal (x, y, z) cm to Spectral (x, z, -y) m, sizes from cm, rotations from turns to degrees,
  colors stay linear HDR. `Scenes/Particles.json` puts every prefab on a 10 m grid over a dark ground (the start
  scene with `--map none`). Notes per system (what wasn't converted) are printed and saved in
  `<work>/particles_report.json`.

How modules map:

| Cascade | Spectral module |
|---|---|
| Required: duration (and its range), loops, delay (range, first loop only), local space, sort mode | Emitter properties |
| Required: material, screen alignment, SubUV grid and interpolation | Sprite Renderer (texture baked by material_bake, Blend, Facing, Columns / Rows, Frames From Module or Random, Blend Frames) |
| Spawn rate x rate scale, each burst (time = fraction of the duration), spawn per unit | Spawn Rate, Spawn Burst per burst, Spawn Per Meter |
| Lifetime, Size, Size Scale, Size Multiply Life, Size Scale By Speed | Lifetime, Initial Size (width, length), Size Over Life (Multiply), Size By Speed |
| Velocity (+ radial), Velocity Cone, Inherit Parent Velocity | Velocity, Cone Velocity, Inherit Velocity |
| Location, Location Sphere / Cylinder | Shape Location (Point with an offset value, Sphere / Hemisphere / Cylinder, outward speed) |
| Rotation, Rotation Rate, Rotation Rate Multiply Life, mesh rotation | Initial Rotation, Rotation Rate Over Life |
| Color + alpha, Color Over Life, Color Scale Over Life | Initial Color, Color Over Life (Set), Color Over Life (Multiply) |
| Acceleration (constant, range), Drag | Acceleration, Drag |
| Vector fields | Curl Noise (tightness = Pull) |
| Orbit, Collision (CPU / GPU), SubUV index, Parameter Dynamic | Orbit, Collision, Sub UV, Dynamic Parameters |
| The material's baked multiplier (x HDR_SCALE 0.5 for unlit) | a last Color Over Life (Multiply) |
| Light module (looping systems) | a point light in the prefab, attenuation = brightness x 0.1 (1 to 10) |
| Mesh emitters | opaque tumbling cards about the mesh's size (until mesh renderers) |

Not converted yet (they wait for the effect system's next parts): ribbon / beam / trail emitters, refraction /
distortion emitters without an opacity texture (heat haze), events (generator / receiver: the spawned splashes
don't happen), Location Emitter (spawning from another emitter's particles), Pivot Offset, lower LODs. Mesh particles have no mesh. The bake is one still texture: per particle randomness, time (panning,
flicker), depth and Fresnel effects in the graph are averaged or dropped, and a material shared by emitters with
different dynamic parameters uses the first emitter's.

What maps onto what (`cascade_vfx.py`): every Cascade module with a counterpart becomes that module with its
distributions as Values (curves keep their keys and tangents). Ribbon / trail type data becomes a **Ribbon Renderer**
(a `TrailSource` of another emitter's particles becomes Spawn From Emitter, Per Second, Trail), mesh type data a
**Mesh Renderer** (the meshes are exported from Unreal and imported into `Meshes/`, turned upright), the Light module
a **Light Renderer** (Unreal brightness x 0.01, radius capped at 15 m), unlit materials that don't glow (emitter
colors up to 4, not named like fire / glow / sparks) are drawn **Lit** so they darken at night, Location Emitter **Location From Emitter**, event
generators and event receivers **Spawn From Emitter** with the event's type, and the Dynamic Parameter module keeps
each parameter's curve.

Materials (`material_hlsl.py`): a material whose graph moves (Time, Panner, Sine, rotators, particle random, dynamic
parameters, depth, Fresnel) or refracts is translated node for node into a particle shader,
`Materials/Particles/<material>_Particle.hlsl` + `.material` (instances keep their parameter values as the
material's parameters), sampling the pack's own textures copied to `Textures/Particles/Source` (EXR as half float `_Float.dds` with alpha).
Everything else is baked into one flip book by `material_bake.py` as before. Refraction (M_Distortion,
M_Heat_Distortion) becomes `Refract` on the scene behind. Unknown nodes evaluate to 1 and are listed in the log.

### Comparing with Unreal

`compare_particles.py` renders reference pictures in Unreal and the conversion in Spectral from the same camera and
puts them side by side in `<work>/compare/<name>.png` (the shot list `SHOTS` is at its top):

```sh
python compare_particles.py --pack "<...>/Content/VFX/Particles" --project "C:/Projects/Spectral/StarterVFX"
python compare_particles.py ... --skip-unreal      # after changing the converter: Spectral side only
python unreal_import.py ... --steps particles --map none --reuse-export   # convert again without Unreal
```

- Unreal: `ue_capture.py` runs in a full editor window (a few minutes the first time, the materials compile). It is
  started through `<ueproject>/Content/Python/init_unreal.py` (only with `SPECTRAL_UE_CAPTURE` set):
  `-ExecutePythonScript` quits the editor as soon as the script returns, before its tick callback runs. Each system
  is an Emitter actor in a Template_Default level (the realtime viewport simulates it; spawning into Simulate's world
  from Python returned nothing, a SceneCapture2D made in the editor world isn't in Simulate's), the viewport is saved
  with `AutomationLibrary.take_high_res_screenshot` (the console's HighResShot doesn't reach the editor viewport from
  Python). The file is written a few frames late, so one shot effects are compared a second or so into their life.
- Spectral: a copy of the project with only the compared prefabs (300 m apart), fullscreen play at the same size
  (the Viewport panel shows a part of a window sized render, its middle isn't the camera's), `waitseconds` for the
  moment. Spectral's camera is 90 degrees vertical, Unreal's viewport 90 degrees horizontal: the middle of Spectral's
  picture is cropped to Unreal's view.
- `HDR_SCALE` and the vector field factors in `cascade.py` were tuned with these pictures (fires, sparks). The
  remaining differences: Unreal's ACES whitens bright orange more than Spectral's AgX, its bloom is wider, and
  Unreal's particle lights fade smoothly to their radius while Spectral's fall off with 1 / d^2 (lit smoke right next
  to a fire's light gets brighter than in Unreal; the light renderers' brightness is tuned on P_Fire_Big).

First pack converted this way: Realistic Starter VFX Pack Vol 2 (Unreal Marketplace), 58 systems, in
`C:\Projects\Spectral\StarterVFX`.

## Not converted

Material graph features (detail textures, dust, wetness, parallax, the second layer of layered materials, emissive),
Unreal's projected decals (only decal meshes come over), skeletal meshes and animations (Unreal can export them as
FBX too, Spectral imports skinned FBX, not wired up), Niagara systems (Cascade systems are, see above), blueprints, landscape, foliage, baked lighting. A
converted level has no GI or reflection probes: add a GI volume and Tools > Place Reflection Probes.

The first pack done this way: `C:\Projects\Spectral\UndergroundTunnel` ("Underground Tunnel", Fab, UE 5.8).
