# Terrain

A terrain is a height field with up to 8 paint layers, holes, up to 4 grass types and scattered meshes (rocks,
bushes, trees). It is drawn with continuous LOD patches (CDLOD: no cracks, no popping between detail levels), casts
sun shadows, collides through PhysX height fields, is part of the GI bake, and can use your own HLSL shader.

- **Create**: `Create > Terrain`, then pick the size in the inspector and press **Create Terrain** (flat, generated
  from noise, or from a height map).
- **Edit**: inspector > **Edit Terrain** opens the terrain editor. The rest of the editor is hidden until you close it.
- **Save**: the terrain's heights, paint, holes, grass and meshes are saved to `Terrain/<name>.terrain` in the project
  whenever the scene is saved (Ctrl+S). The scene keeps the settings and the file name.

The terrain sits at its object's position and turns with it. Scale is not used: set the cell size instead.

## Creating a terrain

| Setting | |
|---|---|
| Cells | 256 to 4096 cells per side. Heights are stored at every cell corner, paint, holes and grass per cell. |
| Cell Size | Meters per cell. 1 m is a good default, 0.5 m for small detailed maps, 2-4 m for huge ones. |
| Start From | **Flat** at a height, **Generated** (noise mountains, see Generate below) or **Height Map**: a texture (16 bit PNG/DDS/EXR keep their precision, 8 bit ones are smoothed) or a raw 16 bit file (`.r16` / `.raw` from World Machine, Gaea, Unity...), stretched over the whole terrain to the height range you give. |

Inspector > **Size / Height Map** changes the number of cells later (**Resize** resamples every map, the terrain
keeps its size), imports and exports height maps, and **Start Over** goes back to the creation settings. All of them
can be undone.

A terrain from before the rewrite (`Models/UserTerrain.terrain`) is converted when its scene opens, and saved in the
new format with the scene.

## The terrain editor

The tools are on top (keys **1**-**7**). Left mouse paints, right mouse + WASD moves the camera.

| Key | |
|---|---|
| Mouse wheel, `[` / `]` | Brush size |
| Shift + wheel, `-` / `=` | Brush strength |
| Ctrl + wheel | Brush hardness |
| Ctrl (held) | The opposite: lower, erase the layer, fill holes, remove grass or meshes |
| Shift (held) | Sculpt > Raise: smooths instead. Set Height: Shift + click picks the height |
| Ctrl+Z | Undo. Every stroke is one step |

The brush is drawn on the ground: the soft part shows the falloff, the inner ring the **Hardness** (the share of the
radius at full strength).

### Sculpt

| Mode | |
|---|---|
| Raise / Lower | Lifts the ground, Ctrl lowers it, Shift smooths. |
| Smooth | Evens out bumps. |
| Flatten | Levels to the height where the stroke started. Only Raise / Only Lower keep it from cutting or filling. |
| Set Height | Levels to a set height (terrain space, Shift + click on the ground picks it). |
| Noise | Adds rough bumps of a given size. |
| Terrace | Cuts slopes into steps of a given height, Sharpness makes the steps flatter with steeper risers. |
| Erode | Water erosion under the brush: gullies on slopes, sediment in valleys. Hold it on mountainsides. |
| Ramp | Drag from the bottom to the top: a straight ramp, as wide as the brush, Hardness = the flat part. |

Painted meshes follow the ground you sculpt under them, the collision is rebuilt when the stroke ends.

### Paint

Up to 8 layers. Drop a material on a layer: its base color, normal map, roughness and ambient occlusion textures are used (or a combined
metallic/roughness/AO texture when the material has **Combined Material Texture** on), with its color as a tint and its
roughness and metallic when it has no texture for them. The paint of all layers adds up to 100%, painting one takes
from the others.

| Layer setting | |
|---|---|
| Tile Size | Meters per texture repeat. |
| Height Blend | How much the texture's bright parts (stones, tufts) push through the neighbouring layers. With it, gravel shows between rocks instead of fading over them. 0 = plain fades. |
| Height Offset | Lifts or sinks the layer for the height blend. |
| Normal / AO Strength | How strongly the normal map and the AO map (or the combined texture's AO) apply. AO also darkens sky reflections in the cracks. |
| Triplanar on Slopes | Cliffs get the texture projected from the sides instead of stretched. Costs three times the texture samples, only where the ground is steeper than **From Steepness**. |
| Auto Paint Rules | Height and slope ranges for Generate > Auto Paint and the Rule Brush. |

**Rule Brush** paints what the rules give (by height and slope) instead of the selected layer, to auto paint a part.

### Holes

Cuts the ground out: drawing, collision (PhysX), grass, painted meshes and the GI bake skip holes. Put a mesh (a cave
mouth, a tunnel entrance) over the opening. Ctrl fills holes again, **Fill All Holes** clears them.

### Grass

Up to 4 grass types. Paint where each grows (Target Density), or let a type grow on a paint layer by itself (**Grows On
Layer**): paint a meadow layer and the grass comes with it. The blades are made on the GPU from the density map around
the camera, thinning out with distance (the remaining blades get wider so the field keeps its coverage), and the
ground under grass takes on its color (**Ground Tint**), so far fields stay green where blades are no longer drawn.

| Grass setting | |
|---|---|
| Root / Tip Color, Dry Patches, Variation | The blade's gradient, slow noise patches of the dry color, random brightness and hue per blade. The roots fade into the ground's color. |
| Field Variation | Slow color patches over the field, from lush deep green to yellowed, tens of meters across. |
| Translucency | Sunlight shining through the blades: the field glows when you look towards the sun. Grass is lit as foliage (soft wrapped sunlight plus a sheen). |
| Cast Shadows | Blades shadow each other and the ground, in the sun cascades with texels up to 12 cm (the near ones). Dense grass also darkens the ground under it and its own roots. |
| Height, Width, Bend | Meters, and how far blades lean over. |
| Clumping, Clump Size | Share of the blades growing in tufts, the rest are scattered between them. Each blade joins the nearest tuft center and is pulled towards it, so there are gaps between tufts; tufts differ in tightness, height and brightness, are taller in the middle, and their blades fan outwards. Clump Size is roughly the distance between tufts. |
| Soft Normals | Blends the blades' normals towards the ground's: softer, less noisy fields. |
| Roundness | Tilts the normals outwards across each blade, so a flat blade shades like a curved one (one half lit, one in shade), on both faces. 1 = the edges face 70 degrees outwards, Soft Normals and distance take up to half of it away. Shows most with a low sun or light from the side. |
| Blade Texture | Optional small texture over every blade: u across the blade, v from the tip (top of the image) to the root. Its pattern is applied around the blade colors, its average color counts as unchanged, so a grey or green texture both work. Its alpha is how much light passes through the blade (white = all of Translucency): paint veins darker and they stay dark when the sun is behind the grass. Textures without alpha let it all through. |
| Blade Detail | Without a blade texture: a built-in lighter midrib, darker edges, fine veins and slightly dry tips; the midrib and veins also let less light through. Fades out where a blade is only a pixel or two wide. |
| Segments | Curve segments per blade up close. Blades from 15 m use about half, from 40 m a quarter (at least 1), they are only a few pixels tall there. Blades seen edge-on are widened on screen, so they keep some width without turning towards the camera. |
| Density, Draw Distance | Blades per square meter at full density, and how far they are drawn. |
| Wind Strength / Speed | Gusts rolling over the field (bent blades turn brighter, so the waves show), smaller faster ripples and some sway across the wind, plus a flutter per blade. The direction is in Settings. |

Blades seen edge-on turn part of the way towards the camera, so they don't thin out to flickering lines.

Characters (objects with a Character Controller) push the grass aside (Settings > Characters Push Grass).

### Details

Scattered meshes. Drop models into the list, check the ones the brush paints (picked at random, weighted by density).

| Detail setting | |
|---|---|
| Density | Per 100 square meters, the brush fills up to it and no further. |
| Spacing | Smallest distance to any other painted mesh. |
| Scale, Random Rotation, Align To Ground, Sink | |
| Max Slope | Steeper ground gets none. |
| Draw Distance | How far they are drawn. Models with LODs (saved trees, Docs/Vegetation.md) switch LODs by distance and their impostor ends here; **Draw Distance From Model** uses the model's own distance. |

They are drawn instanced, in batches per 128 cell chunk. Ctrl erases (only the checked meshes, unless **Erase Only
Checked** is off).

Painted details collide while the game plays, per detail type (**Collision**: Auto = a trunk capsule for generated
trees, nothing for generated plants under 3 m, the convex hull for other models).

### Ground details

Tiny meshes (pebbles, twigs, leaves) that come with a **material**, not painted one by one: open a material in the asset
browser, **Ground Details > Add Ground Detail**, drop a model and set it up. Every terrain layer painted with that
material gets them, thinning out where the layer blends into another. A grass material gets twigs and leaves, a rock
material small stones.

| Ground detail setting | |
|---|---|
| Density | Copies per square meter where the layer is fully painted. |
| Scale | Random between the two. |
| Align To Ground | 0 = upright, 1 = follows the slope. |
| Sink | Meters into the ground, at scale 1. |
| Cast Shadows | Off by default, tiny meshes in the shadow maps cost more than they show. |

They are only visual: no collision, not in the navmesh or the GI bake. They are only drawn around the camera: the
terrain keeps a pool of 4 m cells within **Ground Detail Distance** (Settings, default 30 m). A cell is filled when it
comes within reach, from its own random seed (the same pebbles are back in the same places when you return), and given
up when it leaves; the copies shrink away over the last quarter of the distance. All copies go to the GPU in one buffer
per frame and are culled one by one. **Ground Detail Density** scales every material's density on that terrain, and
**Ground Details** turns them off. Painting, sculpting or changing a material's list refills the cells.

Ground detail models get distance LODs by themselves: the engine simplifies each mesh in memory (up to three levels,
nothing is saved) and draws every copy with the coarsest level whose error stays under about a pixel on screen, so a
1000 triangle scanned pebble 10 m away costs a few hundred. Uv / normal seams and open edges are kept as they are, so
meshes made of separate cards (leaf litter) can't be simplified and always draw in full.

### Segments

Grow the terrain in any direction. The terrain is made of squares of 128 cells (128 m at 1 m cells); the tool shows
their outlines and a **+** square next to every open side. Click a + square to add it: it continues the height and
paint of the squares next to it, so there is no seam, and you sculpt it like the rest. **Ctrl + click** a square
to remove it (the painted meshes on it go too, the last square stays). Each click is one undo step.

The terrain stays one square grid: squares the terrain doesn't have are holes, which aren't drawn and don't collide.
Growing towards -x or -z moves the terrain object's position by one square so the rest stays where it was in the
world. Removing squares at the border shrinks the grid again. The grid can grow to 8192 cells per side; empty squares
inside it still take the maps' memory.

### Generate

Whole terrain operations, each one undo step:

- **Generate Heights**: fractal noise with ridges (sharp mountain crests), domain warping (bent, less noise-like
  shapes), valleys (flattens low ground, sharpens peaks), terraces and island edges. Replace or add to the heights.
- **Erosion**: hydraulic erosion with water droplets over the whole terrain. A few seconds per million droplets.
- **Smooth / Flatten** the whole terrain.
- **Auto Paint**: applies the layers' rules. **Set Up Rules** gives the first three layers a start: everything,
  rock on slopes over 32 degrees, snow on the top quarter.

### Settings

| Setting | |
|---|---|
| Height Blend | Height difference layers blend over. Small = crisp edges along stones. |
| Macro Variation | Slow brightness noise that hides the layer textures' repeat from far away. |
| Far Texture Start / Range / Scale | Far away the layer textures are drawn larger, so they don't tile visibly. |
| Color Map | A texture over the whole terrain (a satellite photo, a baked color), faded in with distance. |
| LOD Distance | How far the finest patches reach, in patch sizes. Higher = more triangles, less morphing in view. |
| Cast Shadows, Collision | |
| Use Scene Wind | The grass blows with Scene Settings > Wind and Weather (direction, and its strength scales each grass type's wind), like the trees. Off: Wind Direction. |
| Wind Direction, Characters Push Grass, Grass Distance Scale | |
| Shader | A project terrain shader, see below. |

**View** (bottom of the terrain editor) shows the paint layers in colors, the slope, the LOD patches or a 10 m / 1 m
grid.

## Terrain shaders

A terrain shader replaces the standard terrain pixel shader. Create one in the Asset Browser with **Edit > New Terrain
Shader** (or right click > Create > Terrain Shader), drop it into Settings > Shader (or the inspector's Shader
section). It is recompiled whenever you save it. Like other project shaders (see `Shaders.md`) its own textures and
`cbuffer Material : register(b2)` values show up under it in the inspector.

```hlsl
#include "SpectralTerrain.hlsli"

Texture2D SnowTexture;

cbuffer Material : register(b2)
{
    float SnowHeight = 40.0;
    float SnowFade = 8.0;
    float3 SnowColor = float3(0.95, 0.97, 1.0);
};

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    Surface s = TerrainSurface(input);          // the standard layer blending
    float3 position = TerrainPosition(input);   // terrain space, meters
    float3 ground = TerrainSurfaceNormal(input);
    float snow = saturate((position.y - SnowHeight) / SnowFade) * saturate((ground.y - 0.7) * 5.0);
    s.Albedo = lerp(s.Albedo, SnowColor * SnowTexture.Sample(TerrainSampler, position.xz * 0.25).rgb, snow);
    return WriteSurface(input, s);              // holes and the editor's brush are handled here
}
```

`SpectralTerrain.hlsli` includes `Spectral.hlsli`, so everything from `Shaders.md` works (noise, triplanar, Surface,
WriteSurface...). The terrain shader has no vertex stage of its own. The engine's standard terrain shader is
`return WriteSurface(input, TerrainSurface(input));`, compiled from the same header, which VS Code shows in
`<project>/.vscode/hlsl/SpectralTerrain.hlsli`: read `TerrainSurface` there to start your own blending.

What the pixel gets (`PSInput`): `worldPos`, `normal` (the patch's, use `TerrainSurfaceNormal` for the smooth one),
`objectPos` = terrain space position, `texcoord` = 0..1 over the terrain, `color.x` = LOD level.

| Function | |
|---|---|
| `TerrainSurface(input)` | The standard surface: layers sampled where they are painted, height blended, far tiling hidden, grass tint, color map. Layers that can't win the height blend aren't read, and past the far range only the far texture scale is read (in between, the far scale adds base color and normal only). |
| `TerrainPosition(input)` | Terrain space position (meters from the terrain's corner, y = height). |
| `TerrainUV(input)` | 0..1 over the whole terrain. |
| `TerrainCell(position)` | Terrain space position to cell coordinates (what the functions below take). |
| `TerrainHeightAtCell(cell)` / `TerrainNormalAtCell(cell)` | The height field's height and smooth normal (terrain space). |
| `TerrainSurfaceNormal(input)` | The smooth normal under the pixel. |
| `TerrainSteepness(normal)` | 0 = flat, 1 = vertical. |
| `TerrainLayerWeights(cell, out weights[8])` / `TerrainLayerWeight(input, layer)` | Paint weights (layer from 0). |
| `TerrainGrassDensity(cell, type)` / `TerrainGrassDensities(cell, weights)` | Grass density, painted or grown on a layer. |
| `TerrainPaintCell(cell)` | The noise-moved cell (up to 1.5 cells away) that `TerrainLayerWeights`, `TerrainGrassDensities` and `TerrainGrassDensity` read the maps at, so a small hard brush paints an irregular outline instead of cell squares and grass follows the layer's outline exactly. Pass plain cell coordinates to those functions, they apply it themselves. |
| `TerrainIsHole(cell)` | |
| `TerrainSampleLayer(TerrainAlbedo[i], TerrainNormal[i], TerrainMask[i], TerrainAO[i], i, position, normal, far)` | One layer's material (`TerrainLayer`: Albedo, Normal in terrain space, Roughness, Metallic, AO, Height). The older form without `TerrainAO[i]` still works, but ignores the material's AO map. |
| `TerrainDirectionToWorld(direction)` / `WorldDirectionToTerrain(direction)` | Terrain space normals to world space and back. |

| Resource / constant | |
|---|---|
| `TerrainAlbedo[8]`, `TerrainNormal[8]`, `TerrainMask[8]`, `TerrainAO[8]` | The layers' textures (white / flat when a material has none). |
| `TerrainSplat0`, `TerrainSplat1`, `TerrainHoleMap`, `TerrainGrassMap`, `TerrainColorMap`, `TerrainHeightMap`, `TerrainNormalMap` | The terrain's maps. |
| `TerrainSampler` | Anisotropic (8x), wrapping. `ClampSampler` / `DefaultSampler` from Spectral.hlsli too. |
| `TerrainDetailSampler` | 2x anisotropic, wrapping: what `TerrainSampleLayer` reads the normal, mask and AO maps with (blur at grazing angles shows on the base color, not on those, and 8x on every map was the terrain's largest cost). |
| `TerrainResolution`, `TerrainCellSize`, `TerrainLayerCount`, `TerrainCameraPosition` (terrain space), `TerrainToWorld`, `WorldToTerrain` | |
| `TerrainLayerParams[i]` (x = repeats per meter, y = height blend, z = normal strength, w = flags), `TerrainLayerColor[i]` (tint, a = height offset), `TerrainLayerSurface[i]` (roughness, metallic, triplanar steepness, AO strength) | Per layer settings. |

Texture registers t64 and up belong to the engine, your textures get the ones below.

## Navigation

A **Navigation Bounds** component's Bake includes the terrains with Collision on: their triangles inside the bounds
box, holes and missing squares left out. Bake again after sculpting.

## Lua

`object:GetTerrainComponent()` gives `GetHeight`, `GetNormal`, `GetLayer` (number and name, for footstep sounds),
`GetLayerWeight`, `IsHole`, `Raycast` and more, and the global `GetTerrainHeight(position)` asks every terrain. See
`LuaScripting.md`.

## Under the hood

- `Engine/TerrainComponent.*`: `TerrainData` (the maps, change tracking, GPU upload, LOD bounds, grass tile maxima,
  the `.terrain` file), the component (settings, PhysX height fields per 128 cell chunk with holes as
  `PxHeightFieldMaterial::eHOLE`, detail batches, queries). Inspector: `TerrainComponentEditor.cpp`.
- `Engine/TerrainRenderer.*`: CDLOD selection (32 quad patches, quarter patches where a node's children are out of
  range, morph ranges per LOD), terrain, grass and sun shadow draws. `Engine/TerrainShaderSource.cpp`: the HLSL.
- `Engine/TerrainTools.*`: noise generator, erosion, auto paint, height map import/export, paint weight math.
- `Editor/TerrainEditor.*` (tools), `Editor/UndoTerrain.*` (rectangles of the maps a stroke touched),
  `Editor/TerrainSelfTest.cpp` (`-terraintest`).
