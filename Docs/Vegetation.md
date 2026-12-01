# Vegetation: generated trees and bushes

The **Vegetation Component** grows a tree or bush from a few settings and a seed. Everything about it is generated:
the trunk and three levels of branches, leaf or needle cards, bark and leaf textures, three levels of detail and an
impostor for the far distance. Trees bend in the scene's wind and take rain and snow.

## Quick start

1. Create an object, add a **Vegetation Component**. It is an oak.
2. Pick a **Preset**: Oak, Birch, Spruce, Pine, Bush, Dead Tree. **New** (next to Seed) grows another tree of the
   same kind.
3. Change the shape under Trunk, Crown and Branches, Leaves, Bark. The tree rebuilds while you drag (a few times a
   second, the textures only when a texture setting changes).
4. **Save Tree Asset** writes `Vegetation/Trees/<Name>/`: `<Name>.model` (LOD 0-2 + impostor), three materials and the
   textures (TGA). The component draws the saved asset from then on (until a setting changes).
5. **Add To Terrain Details** saves the tree if needed and puts it into every terrain's detail list, with spacing,
   density and draw distance to start from. Paint it with the terrain editor's Details brush.

**Save All Presets As Assets** writes one of each preset to `Vegetation/Trees/<Preset>`, ready for the brush.

## Settings

| Section | |
|---|---|
| Trunk | Height (m), radius, taper (top radius share), root flare, wobble, lean. Stems > 1 makes a bush: stems from the ground leaning out by Stem Spread. |
| Crown and Branches | Crown shape (conical, rounded, columnar, spreading = crown on top), where it starts, how much branches turn to the light. Up to 3 levels, each: count, length, angle, thickness, gravity (droop, negative curves up), wobble, start along the parent. |
| Leaves | Broadleaf (lobed), round (birch), needles, small (shrub). Card size, density, color, color variation, autumn share, translucency. |
| Bark | Furrowed (oak), plated (pine, spruce), birch, smooth. Color, tiling around the trunk, moss on the upward side. |
| Your Own Textures | Drop textures to replace the generated ones, see below. |
| Wind | Meters at wind strength 1: how far the top leans, branch tips swing, leaves flutter. |
| Optimization | LOD distances, impostor, texture size. |

## Your own textures (Fab, Megascans, scans)

The generated textures are a starting point. Drop textures from the asset browser into **Your Own Textures**:

- **Bark Albedo / Bark Normal**: any tileable bark (png, jpg, tga). Normal maps DirectX style (Unreal and Megascans
  are). The bark normal's alpha is used as cavity occlusion when it has one.
- **Leaf Albedo**: leaf clusters or needle sprays with the stem at the bottom middle of each cell, growing up.
  **Clusters Per Side** = how the texture is split (1 = one cluster, 2 = 2x2 atlas...). The cut out is the albedo's
  alpha, or the red channel of **Leaf Opacity** (Fab and Megascans ship it as its own file).
- **Leaf Normal**: optional. Its alpha is how much light shines through (white when it has none).

The impostor is baked from these textures too. DDS files can't be read by the generator, convert them to png or tga.

## Optimization

- **LODs**: LOD 0 is the full tree. LOD 1 and LOD 2 have fewer sides per branch, skip thin twigs and keep a share of
  the leaf cards, made bigger so the crown stays as dense (roughly 25% and 8% of LOD 0's triangles). The **LOD
  Distances** are where LOD 0, 1, 2 and the impostor end, for the tree at scale 1; bigger copies switch later.
  `Model::LodBias` scales every model's distances.
- **Cross fade**: LODs don't pop. Within 12% of a switch distance both neighbouring LODs are drawn, each as a screen
  door pattern of pixels, and the patterns complement each other, so one tree dissolves into the other. Shadows fade
  the same way. Trees saved before the fade existed need **Save Tree Asset** again (their materials have no LOD
  distances, so both LODs would show near the switch).
- **Impostor**: the tree photographed from 8 sides (baked on the CPU when the asset is saved) on one camera facing
  quad, 2 triangles. The two nearest sides are blended. It sways with the wind and casts shadows. A tree in the scene
  that was never saved ends at LOD 2.
- Identical trees share one model, so copies draw instanced.
- **Shadows**: the nearest sun cascade gets the next LOD's geometry, the second one the coarsest, the far cascades and
  point / spot lights the impostor (turned to the light, so its outline is the tree's as the light sees it). The
  shadow passes run only the alpha cut of the leaves (the shaders' `SPECTRAL_SHADOW` variant).
- **Terrain details**: painted trees are batched per 32 m. Each batch draws the LOD for the camera's distance to its
  nearest tree, so nearby trees never lose detail. Chunks far enough that every tree is an impostor draw as one batch.
  **Draw Distance** (the detail type) ends the last LOD. **Draw Distance From Model** sets it to the model's own.
- Models with LODs also switch LODs on a **Mesh Component** (drag the saved `.model` into the scene).

## Wind and weather

**Scene Settings > Wind and Weather**: wind direction, strength (0 calm, 1 breeze, 2 strong, 3 storm), gustiness,
wetness (rain: darker, glossier) and snow (on upward facing parts, trunks only in heavy snow, leaves hold less).
Trunks bend by height, branches swing on their own phase, leaves flutter, gusts roll over the landscape. Shadows move
with the trees. The terrain's grass follows the same wind (terrain Settings > Use Scene Wind).

The values are saved with the scene and reverted when play mode stops.

## Felling and cutting trees

Generated trees can be cut while the game plays, from Lua (`CutTree`, `CanCutTree`, LuaScripting.md "Cutting
trees"). It works on trees painted on a terrain and on Mesh components that show a saved tree model; nothing has to be
set up, the branches are read from the model's LOD 0 (every branch is one tube of rings, every leaf card goes with
the branch nearest to it). Trees shown by a Vegetation component have no collision and can't be hit.

- **Felling**: a ray that hits a standing tree's trunk cuts it at the hit's height. A static stump stays, the trunk
  above becomes a simulated body (wood density 700 kg/m3, so an oak's trunk weighs a ton or more) and gets a small push
  along the ray (the top of the crown is dropped: main branches thinner than TopBranchCull, 35%, of the thickest one,
  with their twigs and leaves, and the trunk above them), and every main branch is its own body on a joint: a spring (the branch bends and swings back) inside
  a 35 degree cone, which breaks at a multiple of the branch's weight (force, and torque at its center of mass;
  some branches are weaker than others). A hard landing snaps some branches off, the rest keep the trunk propped up.
  Painted trees are taken off the terrain (their collision is rebuilt), a Mesh component's object is switched off.
- **Cutting**: a fallen log can be cut again, square to its length where the ray hits. The pieces keep their velocity
  and mass; branches on a cut trunk stay on the half they grow out of. Cutting a branch that is still on the tree takes the whole branch off (loose ones,
  snapped off on landing, can't be cut)
  (its joint lets go; a branch that is part of a log comes off at its base): it falls, collides only with static
  geometry (nothing moving bumps into it, game ray casts pass through) and after 8 s fades out over 2 s (dithered
  alpha on the bark, the leaves' cut out raised) and is removed. Cut faces get a
  light wood cap (the bark material brightened), and each piece ends half of CutGap (4 cm) short of the cut, drawn and
  collision alike, so the halves lie a little apart and every cut shows. Pieces shorter than 0.3 m aren't cut off, stumps aren't cut.
- Every piece is a spawned GameObject (`<model> Stump` / `Log` / `Branch`) with a Mesh component (LOD 0 geometry
  without wind or LOD fade) and a Tree Piece component that owns the PhysX body (leaves only weigh). Logs collide as
  prisms with an uneven seven sided outline and get rolling resistance (a torque against turning about their length,
  `RollingResistance` 0.4 of their weight at their radius): a round log rolled 24 m down a 15 degree ramp in 5 s, these
  settle within a few centimeters and only keep rolling on slopes steeper than about 22 degrees. Branches are capsules. Logs (trunk pieces, not stumps or branches) also get a Grabbable component: a Grabber Component carries
  the ones under its Max Mass, and a carried log that is cut is let go first. Logs are heavy: the 0.73 m piece next to
  the root of a scale 1.1 oak weighs 285 kg, too heavy for a player (Huge's grabber lifts 80 kg).
  `GrabberComponent:CanGrab(object)` tells a prompt whether it can, `CanCutTree` returns why a log can't be cut there. They are removed when the game stops, and every cut tree is back where it was.
- Settings (Lua `SetTreeCutSettings`): wood density, branch strength / stiffness / damping / swing, the thinnest main
  branch that gets its own body, the shortest piece, the felling push and how far off the bark a hit may be.

## Shaders

The materials use three project shaders the engine writes to `Vegetation/Shaders/` (`SpectralTreeBark.hlsl`,
`SpectralTreeLeaves.hlsl`, `SpectralTreeImpostor.hlsl`). A newer engine replaces them, unless the first line was
changed: edit that line to keep your own version. They are built on the Vegetation helpers in `Spectral.hlsli`
(`VegetationWind`, `ApplyWeather`, `SnowCover`, `WriteFoliageSurface`, Docs/Shaders.md), which any project shader
can use. Vertex colors of generated trees: r = ambient occlusion, g = branch sway, b = leaf flutter, a = phase.

## For engine developers

`Engine/TreeGenerator.*` (settings, presets, skeleton, meshes, LODs), `Engine/TreeTextures.cpp` (procedural
textures, impostor bake, shader sources, assets), `Engine/VegetationComponent.*`. `Model::m_lods` /
`m_lodDistances` are saved in the model file's optional `LODS` section. `-vegetationtest` (Editor/VegetationSelfTest.cpp)
grows every preset, saves assets, paints a forest and saves `vegetationtest_*.bmp` next to the executable.
Tree cutting: `Engine/TreeCutting.*` (`TreeCutting::Cut`, `TreePieceComponent`, runtime only), `-treecuttest`
(Editor/TreeCutSelfTest.cpp: fells a painted and a Mesh component tree, cuts the log, checks the reset, saves
`treecut_*.bmp`; run it on a scratch project, it uses `Oak_3.model` when the project has it).
