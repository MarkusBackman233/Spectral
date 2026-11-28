# Particles

Particle effects are files (`.vfx`, in `Effects/`) played by an **Effect Component**. An effect is a list of
**emitters** (flames, smoke, sparks, a flash...), each built from **modules** that spawn particles, give them their
starting values and change them every frame, and **renderers** that draw them. Every numeric setting can be a
constant, a random range, a curve, a random value between two curves, or one of the effect's parameters, so anything
can change over a particle's life, over the emitter's loop, with speed, size, distance to the camera or a value a
script sets. Unreal Cascade effects import into exactly this structure (`Tools/UnrealImport`, see
[UnrealImport.md](UnrealImport.md)).

## Getting started

1. **Create > Effect** adds an object with an Effect Component.
2. **New Effect** in its inspector writes `Effects/<object name>.vfx` with one emitter (soft puffs) and plays it, or
   drop an existing `.vfx` from the asset browser on the **Effect** button.
3. **Edit** (or double click the `.vfx` in the asset browser) opens the effect in the Effect Editor.

The editor previews effects while you edit (**Preview In Editor**). The one shot emitters of an effect play again
together a second after the last of them finished. **Play On Start** starts the effect when the game starts,
**Auto Destroy** removes objects spawned while playing once their effect has finished.

## Effect Editor

A tab in the second OS window (the one prefabs open in), with its own preview world: a ground, a light and the
effect playing on an object.

- **Stack** (left): the effect's parameters, then every emitter with its Properties, Spawn, Initialize, Update and
  Render groups. Add modules with the **+** of a group, renderers with **Add Renderer**, emitters with **Add Emitter**
  (templates: Empty, Puffs, Smoke, Fire, Sparks, Explosion Flash, Falling Leaves). Right click a row to delete,
  duplicate, move or switch it off. The checkbox of an emitter switches the emitter off.
- **Details** (right): the selected module's settings. File slots (Texture, Material, Model) open a searchable list
  of the project's files of that kind when clicked (or take a file dropped from the asset browser), **x** clears
  them; Source slots list the effect's emitters. The small chart button next to a value animates it: pick
  Constant, Random, Curve, Random Curve or Parameter. A curve opens in the **curve editor** below the preview: drag
  keys, double click to add one, right click a key for its interpolation (Linear, Smooth, Step, Cubic with tangent
  handles) or to delete it, mouse wheel zooms, middle drag pans, **Fit** frames the keys. Colors get a **gradient
  editor** instead (one bar, not a curve per channel): stops under the bar, click one to pick its color (HDR, values
  above 1 glow) and time, drag it along the bar, double click the bar to add a stop with the color it has there, right
  click or Delete removes one. Colors blend linearly between stops; imported curves with smooth or cubic stops get a
  **Make Linear** button.
- **Toolbar**: Save, Undo (snapshots of the effect), Play / Pause, Restart, speed, and a scrub bar that jumps the
  preview to a time.
- **Motion** (toolbar combo): moves the preview emitter along a path (Circle, Figure 8, Back And Forth, Vertical
  Circle) with a Radius, Speed and Height (above the effect's position, default 1 m: a path along the preview's floor
  sinks thin ribbons into it), so ribbons, Spawn Per Meter trails and inherited velocity show. Effects with a ribbon
  renderer open with Circle selected, at a speed that leaves about 2 m of trail (2 m / the ribbon particles' lifetime,
  3 to 150 m/s: a tracer whose particles live 45 ms gets ~44 m/s). Preview only: it is not saved and does nothing in
  the scene or while playing.

Saved effects are picked up by every Effect Component that plays them (they rebuild when the asset changes).

## Emitters

**Emitter** (properties): **Duration** of one loop (spawn rates and bursts run on it, a random range picks one per
loop), **Loops** (0 = forever), **Delay** before it starts (optionally the first loop only), **Local Space**
(particles move with the object), **Max Particles**, **Draw Order** without depth sorting, **Prewarm**.

## Modules

They run in their order in the emitter. Spawn:

| Module | |
|---|---|
| Spawn Rate | Particles per second (`Rate` x `Scale`), a curve over the emitter's loop changes it over time. |
| Spawn Burst | `Count` particles at `Time` seconds into each loop. Several modules for several bursts. |
| Spawn Per Meter | Particles per meter the emitter moves (trails), optionally instead of the rate while moving. The trail starts exactly where the object was when the effect started playing (a tracer spawned at the muzzle and moved with its bullet starts at the muzzle) and, when `Stop()` is called right after moving the object (to a bullet's hit point), still reaches that point before it stops. |
| Spawn From Emitter | Particles where another emitter's particles are (`Source` = that emitter's name). `Event`: **Per Second** (continuously from every living source particle, `Trail` gives each source particle its own ribbon), **On Spawn**, **On Death**, **On Collision** (`Count` per event). `Inherit Velocity` takes a share of the source particle's velocity. Sparks from rockets, splashes where drops hit, debris when a chunk dies. |

Starting values (evaluated once per particle, curves here run over the emitter's loop):

| Module | |
|---|---|
| Lifetime | Seconds. |
| Shape Location | Point, Box, Sphere, Hemisphere, Cylinder, Cone, Ring: inside or on the surface, an `Offset`, an `Outward Speed` away from the center. Several add up. |
| Velocity | A velocity (random per axis for a box of directions), `Radial` speed away from the origin, object or world space. |
| Cone Velocity | A random direction within `Angle` degrees of `Direction`, at `Speed`. |
| Inherit Velocity | A share of the emitter's own motion. |
| Initial Size | Width and length of the card in meters (`Uniform`: length = width). |
| Initial Rotation | `Angle` (degrees, 0..360 random turns every card differently) and `Rotation Rate` (degrees per second). |
| Initial Color | Linear color, above 1 glows through bloom, alpha above 1 strengthens faint textures. |
| Location From Emitter | Starts at a random living particle of another emitter (`Source`), optionally with a share of its velocity. |

Every frame (curves here usually run over the particle's age):

| Module | |
|---|---|
| Acceleration | m/s^2 in world or object space, plus a share of gravity. |
| Drag | Share of the speed lost per second. |
| Velocity Over Life | Multiplies, replaces or adds to the velocity. |
| Color Over Life | Multiplies (or replaces) the color: fades, heat glows, flicker. |
| Size Over Life | Multiplies (or replaces) width and length. |
| Size By Speed | Faster particles get wider / longer (streaks), up to `Max Scale`. |
| Rotation Rate Over Life | Multiplies the spin. |
| Curl Noise | Swirling motion: `Strength` (m/s^2), `Scale` (meters per swirl), `Pull` (velocity pulled to the flow per second, Unreal's vector field tightness), `Speed`. |
| Orbit | Particles circle around their path (`Offset`, `Rate` in turns per second). |
| Point Attractor | Pulls towards (or pushes from) a point within a radius. |
| Collision | Physics ray casts while playing (world space emitters): bounce, friction, stop or kill, a limit of hits, life lost per hit. |
| Sub UV | The flip book frame (a curve over the age animates it). |
| Dynamic Parameters | Four values handed to a particle shader (`p.Dynamic`), usually a curve over the age. |

## Values

Every numeric setting has a mode:

- **Constant**
- **Random**: between A and B, per particle (per loop for emitter settings). `Uniform` uses one random number for
  every component (a random grey stays grey), off picks each component on its own.
- **Curve**: keys over an input: the particle's age (0..1), the emitter's loop (0..1), the time since the effect started (s, `EffectTime`, keeps counting through loops), speed (m/s), size (m),
  distance to the camera (m), a random number per particle, or a parameter of the effect. `Range` maps the input's
  span onto the curve's 0..1. Keys are Linear, Smooth (automatic tangents), Step or Cubic (their own tangents, like
  Unreal's user tangents).
- **Random Curve**: a random value between two curves per particle (Unreal's uniform curves).
- **Parameter**: one of the effect's parameters (scripts set them: `SetFloat`, `SetColor`, see LuaScripting.md).

## Sprite renderer

| Setting | |
|---|---|
| Texture | The card's image, its alpha is the shape. None = the **Shape** setting. |
| Blend | **Transparent** covers by its alpha (smoke), **Additive** adds light (fire, sparks), **Opaque** is alpha cut (`Alpha Cutoff`), drawn into the G-buffer like meshes: lit, with shadows (leaves, debris; `Roughness`, `Translucency` above 0 shades it like foliage). |
| Facing | **Camera** (in the camera's plane), **Camera Position** (facing the camera's position, upright), **Velocity** (length along the motion: streaks, sparks, rain), **Horizontal** (flat on the ground), **Tumble** (turning in 3D about each card's own random axis: leaves, paper). |
| Columns / Rows / Frames | A flip book. **Frames From**: the Sub UV module, **Over Lifetime** (`Cycles` times), or **Random** (one frame per particle). **Blend Frames** cross fades each frame into the next. |
| Lit / Translucency | Transparent cards shaded by the sun, lights and sky, with light shining through. Lit per vertex (every corner at the particle's center with its own rounded normal, interpolated over the card); a particle shader material is lit per pixel. |
| Soft Distance | Cards fade where they cut into geometry. |
| Texture Curve | The texture's color is raised to 2.2 x this (2 for HDR flip books baked from Unreal). |
| Sort Back To Front | Transparent: far particles first. Off: the emitter's Draw Order. |
| Material | A `.material` whose shader is a particle shader (below): draws the cards instead of the texture. |
| Shape | Without a texture: **Soft Circle** (default, fades towards the edge), **Square** (solid card), **Soft Left / Right** (fades only towards the left and right edges: a soft vertical bar), **Soft Top / Bottom** (fades only towards the top and bottom: a soft horizontal band). |

An effect sorts as one among the other transparent surfaces (at its object). Inside it, the effect's **Sorting**
(the combo at the top of the effect editor's stack, "Sorting" in the file) decides the order:

- **Particles** (default): every blended sprite particle of the effect by its own distance to the camera, whichever
  emitter it belongs to. Smoke and flames interleave, the fire glows through thin smoke and is covered by thick smoke
  above it, and nothing pops while the camera moves. Ribbons and refracting materials draw after the particles.
- **Particle Spheres**: the same by the front of a sphere as wide as each card, so big puffs come forward of small
  sparks inside them.
- **Per Emitter**: each emitter as one block in list order, like Cascade and Niagara (later emitters on top), unless
  an earlier one is clearly (1 m) nearer. Cheapest (one draw per emitter), but whole emitters switch in front of
  each other at some camera angles.

## Ribbon renderer

Connects an emitter's particles into a strip in spawn order (trails, ribbons, swooshes). With **Spawn From Emitter**
(`Per Second`, `Trail` on) every source particle gets its own ribbon. `Width` multiplies the particles' width,
**UV** `Stretch` puts the texture once over the ribbon, `Tile` repeats it every `Tile Length` meters. Blend, Lit,
Translucency, Soft Distance, Texture Curve and Material work like the sprite renderer's (a Lit ribbon is lit per
pixel; an Opaque ribbon is alpha cut into the G-buffer, lit like meshes and casts shadows). **Min Pixel Width** (default 2) keeps the ribbon at least that many pixels wide on screen and makes it fainter
by as much as it widened it: a thin trail far away (a bullet tracer) stays a continuous line instead of breaking into
dashes. 0 draws the real width. **Shape** (without a texture) works like the sprite's over the strip, left / right
being its ends and top / bottom its edges: Soft Circle (default) fades towards both, Square is solid, Soft Left / Right
fades only the ends, Soft Top / Bottom only the edges (a trail with soft sides that doesn't fade out along its length).

## Mesh renderer

Draws a model per particle (debris, rocks, shells) through the mesh pipeline: lit, casting shadows, culled per
instance. `Model` is a `.model` file, `Material` replaces its materials (none = the model's own). **Facing**:
`Tumble` (turning about each particle's random axis at its rotation rate), `Velocity` (the model's up axis along
the motion), `Fixed` (the object's orientation turned by the particle's angle). The particle's width times `Scale`
is the model's scale.

## Light renderer

Point lights on particles (a fire's glow, sparks lighting the ground). The light takes the particle's hue times
`Color`, `Intensity` is its brightness at 1 m (falling off with the distance squared, times the particle's alpha),
`Radius` is where it ends in particle widths, `Fraction` the share of particles that get a light, `Max Lights` caps
them per emitter. The scene draws up to 50 lights in all; particle lights don't cast
shadows.

## Particle shaders

A sprite or ribbon renderer's **Material** can be a `.material` whose shader includes `SpectralParticle.hlsli`
(the material's shader slot in the material editor, the file is an `.hlsl` in the project like other shaders, see
Shaders.md). The file writes `ParticleMain`; the header turns it into the pixel stage for each pass (transparent,
opaque G-buffer, shadow maps), so one file works with every Blend mode. Textures and `cbuffer Material` values
become the material's slots and parameters, and the file reloads when it is saved.

```hlsl
#include "SpectralParticle.hlsli"
Texture2D Flames : register(t0);
Texture2D Noise : register(t1);
cbuffer Material : register(b2) { float Glow = 4.0; float Pan = 0.3; }

ParticleSurface ParticleMain(ParticleInput p)
{
    ParticleSurface s = DefaultParticleSurface(p);
    float noise = Noise.Sample(ParticleSampler, p.QuadUV + float2(0, p.Time * Pan)).r;
    float4 t = LinearTexel(SampleSheet(Flames, p));
    s.Color = 0.0;
    s.Emission = t.rgb * p.Color.rgb * Glow * (0.6 + noise * p.Dynamic.x);
    s.Opacity = t.a * p.Color.a * DepthFadeFactor(p, 0.5);
    return s;
}
```

`ParticleInput`: `WorldPosition`, `UV` / `UVNext` / `FrameBlend` (the flip book frame of the renderer's Columns /
Rows and the next one), `QuadUV` (0..1 over the card; ribbons: along, across), `Color` (the particle's color and
alpha), `Normal`, `Dynamic` (the Dynamic Parameters module), `Age` (0..1), `Random` (0..1 per particle), `Pixel`,
`Time`. `ParticleSurface`: `Color` (albedo when the renderer is Lit or Opaque, else light), `Emission` (added after
lighting), `Opacity` (alpha, or cut by the Alpha Cutoff when Opaque), `Normal`, `Roughness`.

Helpers: `SampleSheet(tex, p)` (flip book with frame blending), `LinearTexel` / `Linear` (8 bit color textures are
gamma encoded), `DecodeNormalMap`, `DepthFadeFactor(p, meters)` (fades where the card meets the scene),
`SceneBehind(pixel)` (the lit scene behind, for refraction; the effect gets a fresh copy with the transparent
surfaces drawn before it), `Refract(p, s, tangentNormal, indexOfRefraction)` (heat haze, shock waves),
`ScreenSize()`, and Unreal's node functions `SphereMask`, `SphereGradient2D`, `RadialGradientExponential`,
`RotateUV`, `FresnelFactor`. Unreal particle materials are translated into such files by the importer.

## File format

```json
{
  "Version": 1,
  "Parameters": [ { "Name": "Heat", "Value": [1, 1, 1, 1] } ],
  "Emitters": [ {
    "Name": "flames",
    "Properties": { "Type": "Emitter", "Duration": 2.0, "Loops": 0 },
    "Modules": [
      { "Type": "Spawn Rate", "Rate": { "Mode": "Curve", "Input": "EmitterAge", "Keys": [ {"T": 0, "V": 20}, {"T": 0.5, "V": 60, "I": "Smooth"}, {"T": 1, "V": 20} ] } },
      { "Type": "Lifetime", "Lifetime": { "Mode": "Random", "A": 0.6, "B": 1.2 } },
      { "Type": "Initial Color", "Color": { "Mode": "Parameter", "Parameter": "Heat" } },
      { "Type": "Color Over Life", "Mode": "Multiply", "Color": { "Mode": "Curve", "Keys": [ {"T": 0, "V": [8, 6, 3, 0]}, {"T": 0.15, "V": [6, 2.5, 0.6, 1]}, {"T": 1, "V": [0.1, 0.05, 0.02, 0]} ] } }
    ],
    "Renderers": [ { "Type": "Sprite Renderer", "Blend": "Additive", "Soft Distance": 0.2 } ]
  } ]
}
```

A constant is a number or an array (1 to 4 components). Modules and settings are named as in the tables above;
anything left out has its default.

## Performance

Particles are simulated on the CPU, every sprite and ribbon renderer of an emitter is one draw call (mesh renderers
are instanced like meshes). Tens of thousands of
particles are fine. What costs on the GPU is how much of the screen they cover several times over, which is worst
with the camera inside a big effect. Soft particles and particle shader materials cost more per pixel. Lit sprites
are lit per vertex, so they cost about as much per pixel as unlit ones (lit per pixel, a big fire with lit smoke took
3.8 ms of a 1060 x 760 view with the camera inside it, lit per vertex 0.9 ms). Emitters out of view are not drawn but keep simulating. Opaque particles also draw into
the sun's and point / spot lights' shadow maps; blended ones don't cast shadows. No particles in reflection probes or
baked GI.
