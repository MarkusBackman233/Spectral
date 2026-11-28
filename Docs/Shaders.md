# Custom HLSL shaders

A project can have its own shaders, written in HLSL. One `.hlsl` file holds both stages: the vertex shader `VSMain` and
the pixel shader `PSMain`. A material that picks the shader draws its meshes with it instead of the standard PBR shaders. The shader's textures become texture slots on the material, and its parameters
become values you can edit on the material.

Terrains take their own kind of shader (`#include "SpectralTerrain.hlsli"`, pixel stage only, picked on the terrain):
see `Terrain.md`.

Shaders are compiled while the engine runs and are **hot reloaded**: save the `.hlsl` file in any text editor and every
material using it updates within a quarter second, in the editor and while playing. A shader that fails to compile
keeps the last version that worked. The error goes to the log and to the Edit Asset panel.

## Workflow

1. Asset browser: right click > **Create > HLSL Shader** and name it. This creates a minimal shader (one texture, a tint
   color and `PSMain`) and opens it in VS Code (or your default text editor when VS Code isn't installed).
2. Right click the shader > **Create Material** (or the button in Edit Asset). You can also pick the shader in any
   material's **Shader** combo or drag the shader onto it. "Standard" switches back to the engine's shader.
3. Drop textures on the material's slots and tweak the parameters. Edits can be undone, and the material saves like any
   other.
4. Edit the `.hlsl` file. Each save recompiles the shader. Slots and parameters follow what the shader declares.

## Editing in VS Code

Install the **HLSL Tools** extension (`TimGJones.hlsltools`, VS Code recommends it when you open the project folder).
It gives completion, go to definition, hover info and live errors for `.hlsl` and `.hlsli` files.

Every time the editor opens a project it writes what the extension needs:

- `.vscode/hlsl/Spectral.hlsli`: a copy of the built-in header, so `PSInput`, `Surface`, `WriteSurface`, `Time` and the
  rest resolve. The engine keeps compiling with its own copy, edits to this file do nothing (it is rewritten).
- `shadertoolsconfig.json` in the project folder: that folder and the engine's shader headers (`Lighting.hlsli`, for code
  under `#ifdef SPECTRAL_TRANSPARENT`) as include directories. Paths are absolute, so it is rewritten for each machine.
  Entries you add yourself (more include directories, `"hlsl.preprocessorDefinitions"`) are kept.
- `.vscode/extensions.json`: HLSL Tools added to the recommended extensions.

To see the transparent variant's code paths highlighted, add `"SPECTRAL_TRANSPARENT": 1` to
`"hlsl.preprocessorDefinitions"` while you work on them. HLSL Tools caches the config, so reopen open shader files after
changing it.

## Writing a shader

```hlsl
#include "Spectral.hlsli"

// Every Texture2D either stage uses becomes a texture slot (any register t0..t127)
Texture2D BaseColor : register(t0);
Texture2D NormalMap : register(t1);
Texture2D Mask      : register(t2);
Texture2D Height    : register(t3);

// Material parameters: float, float2, float3 or float4. Initializers are the defaults.
// Names containing "Color" get a color picker. Both stages can read them.
cbuffer Material : register(b2)
{
    float4 TintColor = float4(1, 1, 1, 1);
    float ScrollSpeed = 0.5;
    float Displacement = 0.1;
};

// Vertex shader, once per vertex
PSInput VSMain(VSInput input)
{
    PSInput output = DefaultVertex(input);   // what the engine's vertex shader does
    float h = Height.SampleLevel(DefaultSampler, output.texcoord, 0).r;   // vertex stage: SampleLevel
    output.worldPos += output.normal * h * Displacement;
    output.position = WorldToClip(output.worldPos);   // again after moving worldPos
    return output;
}

// Pixel shader, once per pixel
SurfaceOutput PSMain(PSInput input) : SV_Target
{
    float2 uv = MaterialUV(input);
    uv.x += Time * ScrollSpeed;

    Surface s = DefaultSurface(input);
    float4 albedo = BaseColor.Sample(DefaultSampler, uv) * MaterialColor * TintColor;
    s.Albedo = albedo.rgb;
    s.Alpha = albedo.a;
    s.Normal = SampleNormalMap(NormalMap, input, uv);
    s.Roughness = lerp(0.2, 0.9, Mask.Sample(DefaultSampler, uv).r);
    return WriteSurface(input, s);
}
```

The entry points are `VSMain` (`vs_5_0`) and `PSMain` (`ps_5_0`). `VSMain` takes a `VSInput` (the mesh vertex and its
object to world matrix) and returns the `PSInput` that `PSMain` receives. It is optional: without it the file gets
`DefaultVertex` as its vertex stage. `PSMain` writes the deferred G-buffer, so the engine's lights, shadows, GI and reflections light the result.
Return `WriteSurface(input, s)` and declare the return type as `SurfaceOutput`, so the same shader works on opaque, transparent and additive materials (see below). An error in either stage keeps the last version that compiled for both.

### What Spectral.hlsli provides

| Name | What it is |
| --- | --- |
| `VSInput` | `position` (object space), `color`, `textureUV`, `normal`, `tangent`, `transform` (object to world) |
| `PSInput` | `position` (clip space in VSMain, pixel in xy in PSMain), `color`, `worldPos`, `normal`, `tangent`, `binormal`, `texcoord` (world space), `objectPos`, `objectNormal` (object space, before the transform), `objectOrigin` (world position of the pivot), `objectScale` |
| `DefaultVertex(input)` | The engine's vertex shader: world position, normal, tangent, binormal, UV, clip position, object space data |
| `MeshBoundsMin`, `MeshBoundsMax` | The drawn mesh's bounding box in object space (the same space as `objectPos`) |
| `WorldToClip(worldPos)` | World position to `SV_POSITION` |
| `DefaultSampler` | Wrapping linear sampler (point when the material turns Linear Filtering off), `ClampSampler`, `PointSampler` |
| `MaterialColor`, `MaterialRoughness`, `MaterialMetallic` | The material's standard Color, Roughness and Metallic fields |
| `TexelDensity`, `UVOffset`, `WorldSpaceUV`, `DitheredAlpha` | The material's UV and alpha settings |
| `Time` | Seconds since the engine started |
| `WindParams`, `WeatherParams` | The scene's Wind and Weather: xy = wind direction (world xz), z = strength, w = gustiness; x = wetness, y = snow, z = wind time (faster in strong wind), w = the LOD bias (`Model::LodBias`). See Vegetation below |
| `CameraPosition`, `ViewProjection` | The camera drawing the mesh (`ViewDirection(input)` gives the direction to it) |
| `Surface` | `Albedo`, `Alpha`, `Normal` (world), `Roughness`, `Metallic`, `AO` |
| `DefaultSurface(input)` | Surface from the material's settings and the mesh normal |
| `MaterialUV(input)` | `texcoord` with Texel Density, World Space UV and UV Offset applied |
| `UnpackNormal(sample)`, `TangentToWorld(input, n)`, `SampleNormalMap(tex, input, uv)` | Normal map helpers (BC5 maps get z rebuilt) |
| `DepthBelow`, `DistanceToSceneBehind`, `SceneBehindPosition` | The opaque scene behind a transparent surface, see Transparency |
| `SceneBehindColor(input, offset, out position)` | The lit scene behind, moved by `offset` pixels (refraction), see Transparency |
| `ScreenSpaceReflection(input, normal, maxDistance)` | Reflection of what is on screen, for `Surface.Reflection` |
| `ScreenSize()` | The view's size in pixels |
| `Surface.Emission` / `.Reflection` / `.ReflectionAmount` | Transparent materials only: light added on top, a screen space reflection, your own Fresnel weight (-1 = the engine's) |
| `WriteSurface(input, s)` | Opaque: alpha cutout (under 0.1) or dither, then packs the G-buffer. Transparent: lights the surface and blends it by `s.Alpha` |
| `SurfaceOutput` | PSMain's return type: `uint4` (G-buffer) on opaque materials, `float4` (lit color) on transparent ones |

The helper library below is part of the same file.

Registers `b0`, `b1`, `s0`, `s3` and `s4` belong to the engine. Use `b2` for `cbuffer Material`. Keep your textures in
`t0`..`t31`, and leave `t32`+, `s5`+ and `b3`+ alone: the transparent pass binds the lighting there.
### Library

Spectral.hlsli also has a library of helpers for common shader work. Your own functions can't use the same name and
argument types. Functions marked *PS* use screen derivatives (`ddx`, `fwidth`) and only work in `PSMain`.

**Object space and the mesh's bounding box.** `input.objectPos` / `objectNormal` are the vertex data before the object's
transform, so patterns made from them stay on the object when it moves, turns or scales. `MeshBoundsMin/Max` is the
box of the mesh being drawn in that space (each mesh of a model made of several meshes has its own box).

| Name | What it does |
| --- | --- |
| `BoundsUVW(input)` / `BoundsUVW(objectPos)` | 0..1 inside the mesh's box on each axis (0 = min corner): a 3D UV of the mesh |
| `BoundsHeight(input)` | 0 at the mesh's bottom, 1 at its top: gradients, snow on top, dirt at the base |
| `BoundsBoxUV(input)` | 0..1 UV across the side of the box the surface faces most (box mapping, follows the object) |
| `BoundsDistance(objectPos)` | Signed distance to the box's surface (negative inside) |
| `MeshBoundsSize()`, `MeshBoundsCenter()` | Size and center of the box |
| `BoxProjectUV(position, normal, scale)` | Planar UV along the main axis of the normal, world or object space |
| `ObjectRandom(input)` | A random 0..1 value per object (from its pivot), to vary copies |
| `ObjectOrigin`, `ObjectScale`, `ObjectToWorldPosition`, `ObjectToWorldDirection` | `VSInput` helpers for `VSMain` |

**Math and random**

| Name | What it does |
| --- | --- |
| `PI`, `TAU` | 3.14159..., 6.28318... |
| `Remap(v, inMin, inMax, outMin, outMax)` | float / float2 / float3 |
| `InverseLerp(a, b, v)`, `Smootherstep(e0, e1, x)` | Where v lies between a and b; smoothstep with flat ends |
| `Rotate2D(p, angle)`, `RotateAroundAxis(p, axis, angle)` | Rotations in radians |
| `Hash11`, `Hash12`, `Hash13`, `Hash22`, `Hash33` | Random 0..1: `HashNM` gives N values from M inputs, the same inputs always give the same values |

**Noise** (about 0..1; scale the position for the size, add `Time` to animate; 2D or 3D input)

| Name | What it does |
| --- | --- |
| `ValueNoise(p)` | Smooth random blobs |
| `GradientNoise(p)` | Perlin style noise, less grid-like |
| `FractalNoise(p, octaves)` | fBm: layers of gradient noise (clouds, dirt, terrain) |
| `RidgedNoise(p, octaves)` | Sharp ridge lines (mountains, veins, caustics) |
| `Voronoi(p)` / `Voronoi(p, out cell, out edge)` | Cellular noise: distance to the closest cell point, a random value per cell, `edge` = 0 on cell borders (cracks, tiles, scales) |

**UV**

| Name | What it does |
| --- | --- |
| `TilingOffset(uv, tiling, offset)`, `PannerUV(uv, speed)`, `RotateUV(uv, angle, center)` | Basic UV transforms (`PannerUV` scrolls with `Time`) |
| `PolarUV(uv, center)` | x = distance from center, y = angle 0..1 |
| `TwirlUV(uv, center, strength)` | Swirl around a point |
| `FlipbookUV(uv, columns, rows, frame)` | One frame of a sprite sheet (`Time * fps` plays it) |
| `SphericalUV(direction)`, `CylindricalUV(position)` | Equirectangular and cylinder mapping |
| `UVGradients(input, uv, out gradU, out gradV)` *PS* | World directions in which uv grows, for any mesh and UV layout |
| `ParallaxUV(input, uv, height, depth)` *PS* | Simple parallax offset, depth in meters |
| `ParallaxOcclusionUV(input, heightMap, uv, depth, steps)` *PS* | Parallax occlusion mapping: ray marches the height map (red, white = top) |

**Triplanar mapping** (no UVs needed, no stretching on steep faces; pass `worldPos`/`normal`, or `objectPos`/`objectNormal` so it sticks to the object)

| Name | What it does |
| --- | --- |
| `SampleTriplanar(tex, position, normal, scale, sharpness)` | Texture projected along x, y and z and blended by the normal |
| `SampleTriplanarNormal(normalMap, position, normal, scale, sharpness, strength)` | Triplanar normal map, returns a world normal (world space only) |
| `TriplanarWeights(normal, sharpness)` | The blend weights, for your own triplanar sampling |

**Normals**

| Name | What it does |
| --- | --- |
| `NormalStrength(n, strength)` | Scales a tangent space normal's bumps |
| `BlendNormals(base, detail)` | Detail normal map on top of a base one (reoriented normal mapping) |
| `HeightToNormal(input, height, strength)` *PS* | World normal bumped by any height you compute (noise, patterns) |
| `HeightMapNormal(input, heightMap, uv, strength)` *PS* | World normal from a height texture, bump mapping without a normal map |

**Color** (albedo and material colors are sRGB)

| Name | What it does |
| --- | --- |
| `Luminance`, `SRGBToLinear`, `LinearToSRGB` | Brightness and gamma 2.2 conversions |
| `RGBToHSV`, `HSVToRGB`, `HueShift(color, amount)` | Hue / saturation / value |
| `AdjustSaturation`, `AdjustContrast` | 1 = unchanged |
| `BlendOverlay`, `BlendScreen`, `BlendSoftLight` | Photoshop style blend modes |
| `ColorRamp(t, a, b, c)`, `CosinePalette(t, a, b, c, d)` | Gradients |

**Effects and patterns**

| Name | What it does |
| --- | --- |
| `FresnelEffect(input, normal, power)` | 0 facing the camera, 1 at grazing angles: rim light, force fields, holograms |
| `CameraDistance(input)`, `DistanceFade(input, start, end)` | Distance to the camera, 0..1 fade between two distances |
| `ScreenUV(input)`, `ScreenDither(input)` | 0..1 screen position; ordered dither threshold for fading opaque materials |
| `Checker(p)`, `GridLines(p, width)` *PS* | Checkerboard; anti-aliased grid lines (width in pixels) |
| `SdCircle`, `SdBox`, `SdRoundedBox`, `SdLine` | 2D signed distances for shapes in UV space |
| `SdFill(d)` *PS*, `SdOutline(d, thickness)` *PS* | Anti-aliased fill / outline from a signed distance |

**Vertex stage**

| Name | What it does |
| --- | --- |
| `WindOffset(worldPos, weight, direction, strength, speed)` | Sway for foliage and flags: `output.worldPos += ...`, then `WorldToClip` again |
| `BillboardVertex(input, corner, upright)` | A quad that faces the camera (use with Backface Culling off) |

**Vegetation, wind and weather** (Scene Settings > Wind and Weather, used by the tree generator's shaders, Docs/Vegetation.md)

| Name | What it does |
| --- | --- |
| `VegetationWind(worldPos, normal, origin, weights, height, trunkBend, branchSway, leafFlutter)` | World offset for a plant's vertex in the scene's wind. weights: x = trunk bend (0 at the root, 1 at the top), y = branch sway, z = leaf flutter, w = phase (0..1). The amounts are meters at strength 1 |
| `SceneWindDirection()`, `WindGust(worldPos)` | The wind's direction (y = 0), and the gust factor rolling over the landscape (about 1 on average) |
| `SnowCover(normal, worldPos, exposure)` | 0..1 snow on a surface facing `normal` (world), broken up by noise. exposure 0 = sheltered |
| `ApplyWeather(s, worldPos, exposure)` | Rain (darker, glossier) and snow on a `Surface`, call it before WriteSurface |
| `WriteFoliageSurface(input, s, translucency)` | WriteSurface with the grass's foliage lighting: wrapped sunlight and light through the leaf |

Project shaders with a `VSMain` draw their shadows with their own stages (opaque materials), so vertex animation
moves the shadow too and alpha cut outs cast their shape.

Example: a plant that sways more toward its top, with a color gradient from base to tip and per-copy color variation.

```hlsl
#include "Spectral.hlsli"

Texture2D BaseColor : register(t0);

cbuffer Material : register(b2)
{
    float4 TipColor = float4(1.0, 0.9, 0.4, 1.0);
    float Wind = 0.15;
};

PSInput VSMain(VSInput input)
{
    PSInput output = DefaultVertex(input);
    output.worldPos += WindOffset(output.worldPos, BoundsUVW(input.position).y, float2(1.0, 0.3), Wind, 1.5);
    output.position = WorldToClip(output.worldPos);
    return output;
}

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    Surface s = DefaultSurface(input);
    float4 albedo = BaseColor.Sample(DefaultSampler, MaterialUV(input)) * MaterialColor;
    s.Albedo = lerp(albedo.rgb, albedo.rgb * TipColor.rgb, BoundsHeight(input));
    s.Albedo = HueShift(s.Albedo, (ObjectRandom(input) - 0.5) * 0.05);
    s.Alpha = albedo.a;
    return WriteSurface(input, s);
}
```

## Data from Lua

Scripts can set the shader's `cbuffer Material` values and textures while the game runs, for one object
(`mesh:SetShaderValue("Glow", 2.0)`, `mesh:SetShaderTexture("Mask", "Noise.png")`) or for every object with a material
(`GetMaterial("Water.material"):SetShaderValue("Wind", Vector3(1, 0, 0))`). See "Material: shader data" in
`LuaScripting.md`. Everything is undone when the game stops.

## Transparency

Every material has a **Blend Mode** (material editor, saved as `BlendMode`):

| Mode | What it does |
| --- | --- |
| Opaque | Into the G-buffer. Alpha under 0.1 is cut out, or dithered with Dithered Alpha |
| Transparent | Blended over what's behind it by alpha (base color texture alpha × Color alpha, or `s.Alpha`). Lit like opaque surfaces (lights, shadows, GI, reflection probes, sky, fog). Reflections stay at full strength however clear it is, so glass keeps its shine. Casts a dithered shadow as dense as its alpha |
| Additive | Added to what's behind it (glow, fire, light beams). Lit the same way, casts no shadow |

Transparent and additive surfaces are drawn after the lighting, sorted back to front by each object's center. They are
depth tested against opaque geometry but don't write depth.

### The scene behind a transparent surface (water)

Transparent and additive materials can read the depth of the opaque scene behind them, for water depth, shore foam,
soft edges on fog planes or particles:

| Function | Returns |
| --- | --- |
| `DepthBelow(input)` | How far the opaque surface behind this pixel is below it, straight down (water depth, meters) |
| `DistanceToSceneBehind(input)` | Distance to that surface along the view ray (how much water you look through) |
| `SceneBehindPosition(input)` | Its world position |

Where nothing opaque is behind (sky) they are `SCENE_FAR` (100000) away. On an opaque material the depth is still being
drawn, so they always say `SCENE_FAR`: the shader still compiles, it just looks deep everywhere.

```hlsl
#include "Spectral.hlsli"

cbuffer Material : register(b2)
{
    float3 ShallowColor = float3(0.1, 0.9, 0.8);
    float3 DeepColor = float3(0.0, 0.1, 0.4);
    float MaxDepth = 1.5;   // meters until the water is fully deep colored
    float FoamWidth = 0.25; // meters of foam where the water meets the ground
};

SurfaceOutput PSMain(PSInput input) : SV_Target
{
    Surface s = DefaultSurface(input);
    float t = saturate(DepthBelow(input) / MaxDepth);
    float foam = 1.0 - saturate(DistanceToSceneBehind(input) / FoamWidth);
    s.Albedo = lerp(lerp(ShallowColor, DeepColor, t), float3(1, 1, 1), foam);
    s.Alpha = saturate(lerp(0.25, 0.95, t) + foam);
    s.Roughness = 0.05;
    return WriteSurface(input, s);
}
```

Only opaque surfaces are in the depth: other transparent surfaces behind the water don't count.

### Refraction and reflections

Transparent project shaders can also read the **lit opaque scene** behind them and trace **screen space reflections**:

- `SceneBehindColor(input, offsetPixels, out position)`: the scene's color behind the pixel, shifted for refraction
  (where the shifted point is in front of the surface, e.g. a rock sticking out of the water, the unshifted one is used).
  `position` is that point's world position. Put it in `s.Emission` and set `s.Alpha = 1` to replace the background
  with your own version of it (absorbed by depth, tinted, with caustics...).
- `ScreenSpaceReflection(input, normal, maxDistance)`: marches the mirrored view ray through the scene's depth and
  returns `rgb = color * confidence, a = confidence`. Put it in `s.Reflection`; the reflection probes and sky fill in
  where it finds nothing.
- `s.ReflectionAmount`: how much reflected light the surface shows. Leave it at -1 for the engine's Fresnel, or set your
  own Fresnel term (water, glass) and multiply the transmitted light by `1 - fresnel` yourself.

The scene copy is only made in frames with a transparent project shader on screen.

### Example: the water shader

`Huge/Materials/Water.hlsl` (with `WaterNormal.png` and `WaterNoise.png`, tileable Perlin noise) uses all of this:
two flowing layers of ripple normals, refraction, light absorbed per color channel along the path through the water,
the water's own color scattering in with depth, animated caustics on the ground below, noisy foam rolling onto the
shore, screen space reflections with a Fresnel term, and optional Gerstner waves in `VSMain` (`WaveHeight`, for meshes
with enough vertices). Every value is a `cbuffer Material` parameter, so it can be tuned per material in the editor.

For project shaders the engine compiles `PSMain` a second time with `SPECTRAL_TRANSPARENT` defined, the first time a
transparent material uses the shader (and again on every reload after that). In that variant `SurfaceOutput` is `float4`
and `WriteSurface` does the lighting, so the same code works. Use `#ifdef SPECTRAL_TRANSPARENT` for code that should only
run on one of them. A shader whose `PSMain` returns `uint4` can't be transparent: the Edit Asset panel says so and the
material falls back to the standard transparent shader with its Color.

### Notes

- Textures the shader doesn't use are compiled away and get no slot until they are used.
- An empty slot reads white, or a flat normal when its name contains "normal".
- `#include "Other.hlsli"` looks next to the shader, in the project root, then anywhere in the project. Saving an included
  file reloads the shaders that include it.
- Values for slots and parameters are stored by name in the `.material` file (`Shader`, `ShaderTextures`,
  `ShaderParameters`). Renaming a parameter in the shader starts it from its default.
- Limits of transparency: objects are sorted by their centers, not per triangle, so two transparent objects that
  pass through each other (or a large one around a small one) can draw in the wrong order. Faces of one mesh aren't
  sorted against each other either. Transparent surfaces don't block GI light, don't show in reflection probe captures
  or screen space reflections, and get no SSAO.
- Not covered by custom shaders: shadows, physics and GI use the mesh's real shape (a vertex shader that moves vertices
  doesn't move their shadow, and `clip`/`discard` doesn't cut holes in shadows), material thumbnails and GI color still use the standard settings, and billboards keep their own
  shaders. Terrains have terrain shaders (`Terrain.md`).
- Shipped games compile shaders at startup too (`d3dcompiler_47.dll` ships with Windows 10 and later).
