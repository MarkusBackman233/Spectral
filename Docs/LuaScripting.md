# Lua scripting

Gameplay in Spectral is written in Lua. Every game object can run scripts through a **Script component**, and scripts
can move objects, read input, use physics, play sounds, spawn prefabs and draw a HUD. A ready made [game UI library](#game-ui)
(fades, popups, counters, waypoints, dialogs, menus...) makes prototyping fast.

Scripts run on [LuaJIT](https://luajit.org/), so the language is **Lua 5.1** (with LuaJIT extensions such as `goto`).
Lua 5.3+ features like the `//` operator or native integers are not available.

- [Quick start](#quick-start)
- [How scripts run](#how-scripts-run)
- [Callbacks](#callbacks)
- [API reference](#api-reference)
  - [Game objects](#game-objects) · [Vector3 / Vector2](#vector3--vector2) · [Transform](#transform)
  - [Components](#components) · [Input](#input) · [Physics](#physics) · [Navigation](#navigation)
  - [Messages & globals](#messages-and-globals) · [Audio](#audio) · [Drawing & HUD](#drawing-and-hud) · [Game UI](#game-ui) · [Utilities](#utilities) · [Mathf and Util](#mathf-and-util)
- [Recipes](#recipes)
- [Gotchas](#gotchas)
- [Properties: values set per object in the editor](#properties-values-set-per-object-in-the-editor)

---

## Quick start

1. Right click in the asset browser and pick **Create > Lua Script** (or **Edit > New Lua Script**), for example `Spinner`.
   You get a file with every callback ready to fill in. Script names must be unique in the whole project.
2. Select a game object, add a **Script component** and press **Select Script** to pick the file.
3. Press play.

```lua
-- Spinner.lua: spins the object and bobs it up and down

local SPEED = 1.5      -- radians per second
local HEIGHT = 0.25    -- meters

local startPosition

function Start()
    startPosition = This:GetPosition()
end

function Update(dt)
    This:Rotate(Vector3(0, SPEED * dt, 0))

    local offset = math.sin(GetTime() * 2.0) * HEIGHT
    This:SetPosition(startPosition + Vector3(0, offset, 0))
end
```

Double clicking a `.lua` file in the asset browser opens it in your default text editor, and the **Edit Asset** window
shows a live preview of it.

**Autocomplete in VS Code.** Install the **Lua** extension (`sumneko.lua`). `Docs/LuaDefinitions/Spectral.lua` describes
the whole API with types, so `This:`, `Vector3(...)`, `UI.` and the rest get completion, hover docs and type checks.
A project picks it up through a `.luarc.json` in its folder (see the one in `FPS game`):

```json
{
    "runtime.version": "LuaJIT",
    "workspace.library": ["../Spectral/Docs/LuaDefinitions"],
    "diagnostics.globals": ["Start", "Update", "OnContact", "OnMessage", "OnTriggerEnter", "OnTriggerStay", "OnTriggerLeave"]
}
```

Use `---@type` / `---@param` comments on your own variables when the server can't guess the type, e.g.
`---@type GameObject?` above `local target`.

---

## How scripts run

| | |
|---|---|
| **One state per component** | Every Script component runs its own copy of the script in its own Lua state. Two objects using `Enemy.lua` do not share variables. Use [messages or globals](#messages-and-globals) to talk between scripts. |
| **Loaded on play** | The file is read when the simulation starts (or when a prefab is spawned). Edit your script while stopped, the change is picked up the next time you press play. |
| **`This`** | A global that holds the game object the script is attached to. |
| **`Input`, `Navigation`** | Globals for the [input](#input) and [navigation](#navigation) systems. |
| **Top level code** | Runs once when the file is loaded, before `Start`. All bindings are already available there. |
| **Errors** | A Lua error is written to the log with the file and function name, and stops the simulation in the editor. |
| **Standard libraries** | All Lua libraries are opened (`math`, `string`, `table`, `os`, `io`, ...). |

Prefer `local` for your variables. A plain `x = 1` creates a global in the script's own state. That's harmless, but
`local` is faster and clearer.

---

## Callbacks

Define any of these functions and the engine calls them. All of them are optional.

```lua
function Start()
    -- Called once when the simulation starts or the object is spawned
end

function Update(dt)
    -- Called every frame, dt is the frame time in seconds
end

function LateUpdate(dt)
    -- Called every frame after the physics steps: a camera following a physics body (vehicle, ragdoll) goes here,
    -- in Update it trails the body by a frame's movement that changes with the frame time and looks jittery
end

function OnContact(other, impulse, position)
    -- Physics contact. other is the GameObject that was hit (can be nil, e.g. a character controller),
    -- impulse is the strength of the hit and position is a Vector3 in world space
end

function OnTriggerEnter(other)
    -- other started overlapping a trigger volume, see "Trigger volumes"
end

function OnTriggerStay(other)
    -- Every frame while other is still overlapping (starting the frame after OnTriggerEnter)
end

function OnTriggerLeave(other)
    -- other stopped overlapping (it moved out, or was deactivated)
end

function OnMessage(name, value, sender)
    -- Another script called SendMessage on this object, see "Messages and globals".
    -- Return anything to answer the sender: a number, string, table, Vector3, GameObject...
    -- (returning nothing counts as 0)
    return 0
end
```

---

## API reference

Methods on objects are called with a colon: `This:GetPosition()`, `Input:GetKeyHeld("W")`.
Free functions are called directly: `SpawnPrefab("Crate")`.

All angles are in **radians** unless the name says degrees. Use `math.rad(degrees)` to convert.

### Game objects

#### Finding and creating

| Function | Returns | Description |
|---|---|---|
| `GetGameObjectWithName(name)` | `GameObject` or `nil` | First object with the exact name. An enabled one if there is one, otherwise a disabled one (so a switched off group can be found and switched on). |
| `FindGameObjectsWithPrefix(prefix)` | table of `GameObject` | Every object whose name starts with `prefix`. |
| `CreateObject(name)` | `GameObject` | Creates an empty object. It is removed when the simulation stops. |
| `AddComponentToGameObject(object, name)` | | Adds `"Mesh"` (a default cube), `"Light"`, `"Rigidbody"` (makes an existing Mesh dynamic) or `"Rope"` (a rope tied to the object, laid out along its down axis, simulated from the next frame). |
| `SpawnPrefab(name)` | `GameObject` or `nil` | Spawns the prefab `Prefabs/<name>.prefab` and starts its scripts. |
| `SpawnPrefabAt(name, position [, yaw])` | `GameObject` or `nil` | Same, placed at `position` and rotated `yaw` radians around Y. Use this for physics objects so they spawn in the right place. |
| `Destroy(object)` | | Destroys the object and its children at the end of the frame. |
| `IsAlive(object)` | `bool` | `false` once the object was destroyed, deactivated or disabled (`SetEnabled(false)`, or inside a disabled group). |

#### GameObject methods

| Method | Description |
|---|---|
| `GetName()` / `SetName(name)` | Object name. |
| `GetId()` | Unique id as a number. |
| `GetPosition()` / `SetPosition(vector3)` | World position. |
| `GetRotation()` / `SetRotation(vector3)` | Euler rotation in radians (X, then Y, then Z). |
| `Rotate(vector3)` | Adds to the current rotation. |
| `GetScale()` / `SetScale(vector3)` | Scale. |
| `GetFront()` / `GetLeft()` / `GetUp()` | Direction vectors (normalized). |
| `GetTransform()` / `SetTransform(transform)` | The full world [Transform](#transform). `GetTransform` returns a copy, so call `SetTransform` after you change it. |
| `GetParent()` / `GetRoot()` | Parent object (`nil` for roots) and the top of the hierarchy. |
| `SetParent(parent [, keepWorldPosition])` | Makes the object a child of `parent` (`nil` unparents) and returns `true`. It stays where it is in the world, then moves with the parent. With `keepWorldPosition` = `false` it keeps its local transform instead, so `SetLocalPosition(Vector3())` first puts it exactly on the parent. Returns `false` (and changes nothing) when `parent` is the object itself or one of its children. |
| `Unparent()` | Makes the object a root again, it stays where it is in the world. |
| `GetChildren()` | Table of child objects. |
| `SetEnabled(bool)` / `IsEnabled()` | Turns the object and everything under it on or off. Off: not drawn, not updated (scripts pause, `Update` isn't called), no collisions or triggers. This is how a [group](#groups-and-load-zones) switches a whole area. A script on an object that starts disabled runs its `Start` the first frame the object is enabled. Changes are undone when the game stops. |
| `IsEnabledInHierarchy()` | `true` when the object and all its parents are enabled, i.e. it is really on. |
| `IsGroup()` | `true` for a group (a folder of the hierarchy, made with Create Group). |
| `FindChild(name)` | Direct child with the name, or `nil`. |
| `FindChildRecursive(name)` | Child, grandchild... with the name, or `nil`. Searches level by level, so the match closest to the object wins (`gun:FindChildRecursive("Muzzle")`). |
| `GetMeshComponent()`, `GetRigidbodyComponent()`, `GetLightComponent()`, `GetAudioSourceComponent()`, `GetCharacterControllerComponent()`, `GetNavmeshActorComponent()`, `GetAnimatorComponent()`, `GetRagdollComponent()`, `GetArmIKComponent()`, `GetVehicleComponent()`, `GetGrabberComponent()`, `GetGrabbableComponent()`, `GetCompoundBodyComponent()`, `GetRopeComponent()`, `GetTerrainComponent()`, `GetEffectComponent()` (also `GetParticleComponent()`) | The [component](#components), or `nil` if the object doesn't have one. |

### Vector3 / Vector2

```lua
local a = Vector3(1, 2, 3)
local b = Vector3()            -- (0, 0, 0)
local flat = Vector2(4, 5)

print(a.x, a.y, a.z)
local c = a + b * 2.0          -- +, -, * and / work with vectors and numbers
local d = -a
Log(tostring(a))               -- "(1.00, 2.00, 3.00)"
```

| Vector3 method | Returns | Description |
|---|---|---|
| `Length()` / `LengthSquared()` | number | Length of the vector. `LengthSquared` is cheaper for comparisons. |
| `Normalize()` | Vector3 | A **new** unit length vector, the original is not changed. |
| `Dot(other)` | number | Dot product. |
| `Cross(other)` | Vector3 | Cross product. |
| `Distance(other)` | number | Distance between two points. |
| `Lerp(other, t)` | Vector3 | Linear interpolation, `t` from 0 to 1. |
| `Copy()` | Vector3 | An independent copy, see [Gotchas](#gotchas). |

`Vector2` has `x`, `y`, the same operators, `Length()`, `Normalize()`, `Dot()` and `Cross()`.

Operations with a number apply to every component: `Vector3(1, 2, 3) + 1` is `(2, 3, 4)`, and `a * b` with two
vectors multiplies component by component.

### Transform

A 4x4 world matrix. Get one from `object:GetTransform()`, `Transform()` (identity) or `MakeTransform`.

| Function / method | Description |
|---|---|
| `Transform()` | Identity matrix. |
| `MakeTransform(position, rotation)` | Matrix from a position and an euler rotation in radians. |
| `GetPosition()` / `SetPosition(vector3)` | Translation. |
| `GetFront()` / `GetLeft()` / `GetUp()` | Direction vectors. |
| `GetScale()` / `GetRotation()` | Scale and euler rotation (radians). |
| `TransformPoint(point)` | Local point to world space. |
| `TransformDirection(direction)` | Rotates a direction, ignores translation. |
| `Inverse()` | Inverted matrix, turns world space into local space. |
| `LookAt(position, target [, up])` | Turns the matrix into a **view** matrix looking from `position` to `target`. For an object that should face the target, use `:Inverse()` on the result. |
| `a * b` | Combines two transforms. |

### Components

#### MeshComponent: rendering and the physics body

Physics actors live on the mesh component, so this is where you push things around.

| Method | Description |
|---|---|
| `SetVisible(bool)` / `IsVisible()` | Show or hide the mesh. |
| `SetMaterial(name)` | Swap the material, e.g. `"Red.material"`. |
| `IsDynamic()` / `IsKinematic()` / `SetKinematic(bool)` | Body type. A kinematic body is moved by code and not by forces. |
| `AddForce(vector3)` | Continuous force, call it every frame. |
| `AddImpulse(vector3)` | Instant push, e.g. an explosion or a kick. |
| `AddImpulseAtPosition(impulse, position)` | Push at a world position, this also makes the body spin. |
| `AddTorqueImpulse(vector3)` | Instant spin. |
| `GetVelocity()` / `SetVelocity(vector3)` | Linear velocity. `GetVelocity` works on every mesh: a simulated body's physics velocity, otherwise how fast the object moved during the last frame (static, kinematic, trigger and No Collision meshes moved by scripts, animation or navigation; `(0, 0, 0)` when it stands still). `SetVelocity` only affects dynamic bodies that aren't kinematic. |
| `GetAngularVelocity()` / `SetAngularVelocity(vector3)` | Angular velocity. |
| `GetMass()` / `SetMass(number)` | Mass in kg. |
| `SetGravityEnabled(bool)` | Turn gravity off for floating objects. |
| `SetLinearDamping(number)` / `SetAngularDamping(number)` | Drag. |
| `WakeUp()` | Wakes a sleeping body, e.g. after its support was removed. |
| `SetShaderValue(name, value [, slot])` | Sets a value of the material's HLSL shader (a `cbuffer Material` parameter) for **this object only**. `value` is a number, a `Vector3` or a table (`{1, 0, 0, 1}`, `{ r = 1, g = 0.2, b = 0 }`, `{ x = .., y = .., z = .., w = .. }`). `slot` (1 = first material) limits it to one material slot, otherwise every slot. |
| `SetShaderTexture(name, texture [, slot])` | Puts a texture file (e.g. `"Noise.png"`) in one of the shader's texture slots for this object only, `nil` clears it. |
| `GetShaderValue(name [, slot])` | The value the object draws with: a number for `float`, a `Vector3` for `float2`/`float3`, a table `{x, y, z, w}` for `float4`, `nil` if unknown. |
| `GetMaterial([slot])` / `GetMaterialCount()` | The [Material](#material-shader-data) the object draws with in a slot (1 = first). |

#### Material: shader data

Scripts can feed the [HLSL shaders](Shaders.md) of materials with data: values of their `cbuffer Material` and textures.
There are two ways:

- **One object:** `mesh:SetShaderValue(...)` on a mesh component. From the first call the object draws with its own
  copy of its materials, so other objects using the same material don't change. The copy only holds what you set on
  it, everything else still comes from the material asset.
- **Every object with a material:** `GetMaterial("Water.material")` returns the material asset. Values set on it show
  on every object using it (also on objects with their own copy, for the values they didn't set themselves).

Both are undone when the game stops: copies are dropped and material assets get their values back, nothing is saved.

| Function / method | Description |
|---|---|
| `GetMaterial(name)` | Global: the material asset with that file name, `nil` if there is none. |
| `material:SetShaderValue(name, value)` | Same values as on the mesh component. |
| `material:SetShaderTexture(name, texture)` | A texture file name, `nil` clears the slot. |
| `material:GetShaderValue(name)` | The current value, shaped like the parameter (see above). |
| `material:GetName()` / `material:GetShaderName()` | File names of the material and its shader (`""` without one). |
| `material:IsInstance()` | `true` for an object's own copy. |

A name the shader doesn't declare is kept (a shader edit may add it) and logged once as a warning.

```lua
-- Pulse.lua: makes this object's shader glow with the time, and puts wind into every grass material
local mesh

function Start()
    mesh = This:GetMeshComponent()
    mesh:SetShaderTexture("Mask", "Cracks.png")
end

function Update(dt)
    mesh:SetShaderValue("GlowStrength", 0.5 + 0.5 * math.sin(GetTime() * 4.0))
    mesh:SetShaderValue("GlowColor", { r = 1.0, g = 0.4, b = 0.1 })
    GetMaterial("Grass.material"):SetShaderValue("Wind", Vector3(1.0, 0.0, 0.3))
end
```

Matching shader (`cbuffer Material : register(b2) { float GlowStrength; float3 GlowColor; float3 Wind; };`). Set values
every frame freely, they are uploaded when the object is drawn. An object with its own copy is drawn on its own (not
instanced with the other objects using the material), so per object values on thousands of objects cost more than
one shared value.

#### RigidbodyComponent

| Method | Description |
|---|---|
| `AddForce(vector3)` / `AddImpulse(vector3)` | Same as on the mesh component, for objects with a separate Rigidbody component. |

#### CharacterControllerComponent: player style movement

| Method | Description |
|---|---|
| `Move(displacement)` | Moves the capsule by `displacement` meters in the next physics update, sliding along walls and up steps. **There is no built in gravity** and the last call in a frame wins. Build the whole frame's movement (including gravity) and call `Move` once with `velocity * dt`. |
| `IsOnGround()` / `HitCeiling()` | Collision results of the last move. |
| `Teleport(position)` | Moves the capsule instantly, without collisions. |
| `SetPushStrength(number)` | How hard the character pushes dynamic objects it walks into. |
| `GetVelocity()` | How fast the capsule actually moved in the last update, in meters per second (after sliding along walls and stopping at them), not the requested move. |
| `SetCollisionEnabled(bool)` / `IsCollisionEnabled()` | Off: the capsule neither collides nor is hit by rays, and `Move` does nothing (`Teleport` still works). For a character riding in a vehicle. On again when the game restarts. |

#### LightComponent

| Method | Description |
|---|---|
| `SetColor(r, g, b)` | Color, 0 to 255 per channel. |
| `SetAttenuation(number)` / `GetAttenuation()` | Brightness of point and spot lights. Intensity falls off with distance², higher reaches further. |
| `SetEnabled(bool)` / `IsEnabled()` | Turn the light on and off. |
| `SetConeAngles(inner, outer)` / `GetInnerConeAngle()` / `GetOuterConeAngle()` | Spot lights: cone half angles in degrees. Full brightness inside `inner`, fading to nothing at `outer`. `outer` is clamped to 1..89, `inner` to 0..`outer`. A spot light shines along the object's forward axis. |
| `SetCastShadows(bool)` / `GetCastShadows()` | Point and spot lights: shadows, which also keep the light from shining through walls. On by default. The 16 closest shadowed point lights and 8 closest spot lights to the camera get shadows, the rest light without them. A light stops at its range (about `sqrt(attenuation * 200)`), so raising the attenuation makes it reach further. |

#### EffectComponent: particle effects

Fire, smoke, sparks, explosions and so on: an effect file (`.vfx`, see [Particles.md](Particles.md)) played on the
object. Scripts start and stop it and drive it through the effect's **parameters**: values the effect declares and
uses in its modules (a color multiplied in, a spawn rate, a curve's input). Parameters set here go back to the
editor's values when the game stops.

| Method | Description |
|---|---|
| `Play()` / `Stop()` / `IsPlaying()` | Start every emitter (restarts their loops, bursts fire again) / stop spawning: particles already out finish their life. |
| `Restart()` / `Clear()` | `Clear` removes every particle at once, `Restart` is `Clear` + `Play`. |
| `Emit(count)` | Spawns particles in every emitter right now, playing or not. |
| `IsAlive()` | Playing or still has particles out. |
| `GetParticleCount()` | Particles alive. |
| `SetFloat(name, value)` / `GetFloat(name)` | A parameter as one number (all four components). |
| `SetVector(name, Vector3)` / `SetColor(name, r, g, b, [a])` | A parameter as a vector or a color (linear, above 1 glows). |
| `SetEmitterEnabled(name, bool)` | Turns one emitter of the effect on or off. |
| `SetEffect(file)` / `GetEffect()` | Another effect file (e.g. `"Torch.vfx"`). |

```lua
-- Torch.lua: the flame burns hotter while the player holds F. Torch.vfx has a parameter "Heat"
-- (Spawn Rate's Rate and Initial Color's Color use it)
local flame
function Start()
    flame = This:GetEffectComponent()
end
function Update(dt)
    flame:SetFloat("Heat", Input:GetKeyHeld("F") and 2.0 or 1.0)
end
```

One shot effects are easiest as prefabs: make an object with a non looping particle system and Auto Destroy on, save
it as a prefab and spawn it where something happens (`SpawnPrefabAt("Explosion", position)`). It removes itself
when its particles are gone.

#### AudioSourceComponent

| Method | Description |
|---|---|
| `Play()` / `Stop()` / `IsPlaying()` | Playback of the clip assigned in the editor. |
| `SetVolume(number)` / `GetVolume()` | 0 to 1. |
| `SetPitch(number)` / `GetPitch()` | Playback rate, 1 = as recorded, 2 = an octave up and twice as fast (0.05..8). Can change every frame while it plays: an engine loop pitched by the RPM (Huge's `Vehicle.lua`). |
| `SetLooping(bool)` | Loop the clip. |

For one shot sounds you usually want [`PlaySound`](#audio) instead.

#### AnimatorComponent: skeletal animation

Plays animation clips (`.anim`) on the skinned model of the object's MeshComponent. Importing an FBX with a skeleton adds the component with the file's animations. Clips are named by their file name, with or without `.anim`; a clip that is not in the component's list is loaded from the project and added.

Each clip has its own **Speed** and **Looping**, saved in the `.anim` file (select it in the asset browser to edit them in the inspector). A clip that doesn't loop is a one shot: it stops on its last pose and `IsFinished()` becomes `true`. The component's speed multiplies the speed of every clip.

| Method | Description |
|---|---|
| `Play(name [, restart])` | Switch to the clip immediately. Returns `false` if the clip doesn't exist. Calling it with the clip that is already playing does nothing, so it is safe to call every frame; a one shot that has finished starts again. Pass `restart = true` to start the clip over even while it is still running. |
| `CrossFade(name, seconds [, restart])` | Blend from the current clip to the new one. |
| `Restart()` | Play the current clip again from the start. |
| `Stop()` / `IsPlaying()` | Stop keeps the current pose. |
| `IsFinished()` | `true` when a clip that doesn't loop reached its end. |
| `GetCurrentAnimation()` | Name of the playing clip, `""` if none. |
| `SetSpeed(number)` / `GetSpeed()` | Multiplier on the clips' own speed, 1 is normal speed. |
| `SetLooping(bool)` / `IsLooping()` | Override looping for the current playback (the next `Play` uses the clip's setting again). |
| `SetTime(seconds)` / `GetTime()` / `GetDuration()` | Position in the current clip. |

```lua
local animator = This:GetAnimatorComponent()
if speed > 0.1 then
    animator:CrossFade("Run", 0.2)
else
    animator:CrossFade("Idle", 0.2)
end

-- A one shot (Looping off on Fire.anim), restarted on every shot
if Input:GetKeyPressed("mouse1") then
    animator:Play("Fire", true)
end
```

##### Blend spaces

A blend space mixes several clips by one value (1D, e.g. speed) or two values (2D, e.g. sideways and forward
speed). Each clip is placed at a position, and the clips around the current value are blended. The clips play
in sync: they share a normalized time, so a walk and a run cycle of different lengths keep their feet together.
Clips at the origin (position 0, or 0, 0) are the exception: an idle or a standing pose plays at its own pace, so a
short pose clip or a long idle doesn't speed up or slow down the walk cycle it is blended with.
Blend spaces are made by scripts (usually in `Start`) and disappear when the game stops.

| Method | Description |
|---|---|
| `AddToBlendSpace(name, clip, x [, y])` | Adds a clip at a position. The first clip decides the dimensions: give `y` for a 2D blend space. Adding the same clip again moves it. Creates the blend space if needed. |
| `SetBlendSpaceValue(name, x [, y])` | The value the clips are blended by. Set it every frame. |
| `PlayBlendSpace(name [, fadeSeconds])` | Play the blend space instead of a clip, cross fading from what was playing. Safe to call every frame. `Play` / `CrossFade` switch back to a clip. |
| `SetBlendSpaceMode(name, mode)` | 2D only. `"directional"` (default) treats the position as direction and speed, which is right for locomotion: a value between forward and right blends those two at a speed between idle and them. `"cartesian"` treats x and y as two independent values. |

While a blend space plays, `GetCurrentAnimation()` returns its name and `GetTime()` / `GetDuration()` are for the
blended cycle.

```lua
-- 2D locomotion: x = sideways speed (right is positive), y = forward speed, in m/s
function Start()
    animator = This:FindChild("Soldier.model"):GetAnimatorComponent()
    animator:AddToBlendSpace("move", "Soldier@Idle", 0, 0)
    animator:AddToBlendSpace("move", "Soldier@Walk", 0, 1.5)
    animator:AddToBlendSpace("move", "Soldier@WalkBackwards", 0, -1.5)
    animator:AddToBlendSpace("move", "Soldier@StrafeWalkLeft", -1.5, 0)
    animator:AddToBlendSpace("move", "Soldier@StrafeWalkRight", 1.5, 0)
    animator:AddToBlendSpace("move", "Soldier@Run", 0, 4)
    animator:PlayBlendSpace("move")
end

function Update(dt)
    -- Velocity in the object's own space
    local velocity = This:GetNavmeshActorComponent():GetVelocity()
    local right = velocity:Dot(-This:GetLeft())
    local forward = velocity:Dot(This:GetFront())
    animator:SetBlendSpaceValue("move", right, forward)
end
```

A 1D blend space is the same with one value: `AddToBlendSpace("speed", "Soldier@WalkBackwards", -1.5)`,
`AddToBlendSpace("speed", "Soldier@Idle", 0)`, `AddToBlendSpace("speed", "Soldier@Walk", 1.5)`, then
`SetBlendSpaceValue("speed", forwardSpeed)`. Values outside the clips' positions play the closest end clip.

##### Hit reactions

`AddHitReaction(position, force)` makes the rig flinch: the bone closest to the world `position` and a few of its
parents bend around their joints so that point moves along `force`, then spring back. The force's length is about how
fast (m/s) the point is knocked, so a bullet's direction times 1 to 3 is a good start. It goes on top of whatever
plays (blend spaces, layers) and hits add up. The pelvis doesn't turn, so the legs stay planted. The Animator
component's **Hit Reactions** section sets Strength, Stiffness (higher = shorter), Damping (1 = no overshoot, lower
wobbles), Spread (parents that bend along), Falloff (how much each parent bends) and Max Angle, and its **Test Hit**
button tries them in the editor.

```lua
function OnMessage(name, damage)
    if name == "Damage" then
        animator:AddHitReaction(damage.position, damage.direction * 2.0)
    end
end
```

##### Layers and aim offsets

Layers play a clip or a blend space on top of the base animation (what `Play`, `CrossFade` and `PlayBlendSpace`
play). They are applied in the order they were first played.

- A normal layer **replaces** the pose by its weight. With `mask` it only affects that bone and everything below
  it, e.g. a reload on the upper body while the legs keep running.
- An **additive** layer adds the difference between its clip and the clip's first frame (or the first frame of
  `reference`). That is how aim offsets work: `Soldier@StandingAimUp` starts aiming straight ahead and ends aiming
  up, so holding it at a fraction of its length bends the soldier up that far, whatever the legs are doing.

| Method | Description |
|---|---|
| `PlayLayer(layer, clipOrBlendSpace [, options])` | Starts or updates a layer. Calling it again with the same clip only changes the options, a different clip cross fades by `fade`. The options table can have `weight` (0 to 1, default 1), `fade` (seconds to fade in, or to cross fade to a new clip), `additive` (default `false`), `reference` (clip whose first frame is the zero pose for an additive layer), `mask` (bone name), `speed` (playback speed, 0 holds the pose), `time` (normalized time to start at) and `restart`. |
| `StopLayer(layer [, fadeSeconds])` | Fades the layer out and removes it. |
| `HasLayer(layer)` | `true` while the layer plays and isn't fading out. |
| `SetLayerWeight(layer, weight [, fadeSeconds])` / `GetLayerWeight(layer)` | How much of the layer is used, 0 to 1. |
| `SetLayerTime(layer, t)` / `GetLayerTime(layer)` | Normalized time, 0 is the clip's start and 1 its end. |
| `SetLayerSpeed(layer, speed)` | Playback speed of the layer, 0 holds the current pose. |

```lua
-- Aim offset: up and down are two clips that start at the straight ahead pose, held still (speed 0)
animator:PlayLayer("aimUp", "Soldier@StandingAimUp", { additive = true, speed = 0 })
animator:PlayLayer("aimDown", "Soldier@StandingAimDown", { additive = true, speed = 0 })

function Update(dt)
    local pitch = Mathf.Clamp(aimPitch / math.rad(60), -1, 1) -- -1 down to 1 up
    animator:SetLayerTime("aimUp", math.max(pitch, 0))
    animator:SetLayerTime("aimDown", math.max(-pitch, 0))
end

-- Upper body reload over whatever the legs play
animator:PlayLayer("upper", "Soldier@StandingReloadM4", { mask = "Spine1", fade = 0.1, restart = true })
-- ...later
animator:StopLayer("upper", 0.2)
```

#### NavmeshActorComponent: AI movement on the navmesh

| Method | Description |
|---|---|
| `SetTarget(position)` / `HasTarget()` / `Stop()` | Walk to a position. A position off the navmesh is moved to the closest point on it, and `HasTarget()` turns `false` when the agent gets there. |
| `GetDistanceToTarget()` | Remaining straight line distance to that point on the navmesh. |
| `SetMaxSpeed(number)` / `GetMaxSpeed()` | Walking speed. |
| `GetVelocity()` | Current velocity. |
| `SetLookTarget(position)` / `ClearLookTarget()` | Face a point instead of the walking direction (e.g. strafing while shooting). |
| `SetEnabled(bool)` / `IsEnabled()` | A disabled actor leaves the crowd and stops moving the object, e.g. on death. |
| `SetTurnRate(number)` / `GetTurnRate()` | How fast it turns to the look target or walking direction, the share of the remaining angle per second (default 2, 6 is a snappy combat turn). |

`SetMaxSpeed` and `SetTurnRate` changes are put back when the game stops.

#### RagdollComponent: hitboxes and ragdoll

Goes on the object with the skinned mesh component. Adding it (or showing it with an empty list) runs **Auto Setup**:
it picks the pelvis, spine, head, upper and lower arms and legs by their names and fits a capsule to the vertices
skinned to each, select the object to see them. Every row can then be tweaked: the bone, Radius and Length (model
units, Length runs along the bone from its joint, 0 = fitted again), and the joint limits Swing and Twist in degrees.
**Fit Sizes** fits every capsule again and keeps the bones and limits, picking another bone fits that row. Mass is the
whole body's. A list that is still empty when the game starts is set up the same way. While the game plays the
capsules follow the animation as hitboxes: raycasts hit them and `hit.gameObject` is the object with the ragdoll (no
collisions until activated). `Activate` turns them into rigid bodies that keep the animation's velocity, from then on
they move the bones.

| Method | Description |
|---|---|
| `Activate([impulse, position])` | Starts the ragdoll. The impulse (kg m/s) pushes the body closest to `position`, e.g. `direction * 40` at the hit. |
| `IsActive()` | `true` once activated. |
| `AddImpulse(impulse, position)` | Pushes the body closest to `position`, only while active (shots into a body). |
| `GetClosestBone(position)` | Name of the listed bone whose capsule is closest to a point, `""` without bodies. For headshots: `string.find(string.lower(ragdoll:GetClosestBone(hit.position)), "head")`. |

```lua
-- On the soldier (the model with the ragdoll is a child)
function Die(hit)
    This:GetNavmeshActorComponent():SetEnabled(false) -- stops moving the object
    This:FindChild("Soldier.model"):GetAnimatorComponent():Stop()
    This:FindChild("Soldier.model"):GetRagdollComponent():Activate(hit.direction * 40, hit.position)
end
```

#### ArmIKComponent: hands on targets

Goes on the object with the skinned mesh component (next to the animator). Every arm in the list is an upper arm,
forearm and hand bone (adding the component finds the left and right arm by bone names, **Auto Setup** does it
again). The hand reaches its target on top of whatever the animation plays, the elbow stays on the side the animation
bends it to, and bones between the three (twist bones) follow. Out of reach the arm points straight at the target.

In the editor an arm's **Target** is a bone of the same model, e.g. the weapon bone for the support hand. Picking it,
or **Capture Hand**, makes the target the place where the animated hand is right now relative to that bone, so play
the animation preview until the hand is right and capture. **Move Target** gives the viewport gizmo to the target
(W / E). **Match Rotation** turns the hand like the target too, **Weight** blends between the animation (0) and the
target (1). Scripts can replace the target with a world position or transform, fade the weight and set an elbow
pole. Everything a script changes is put back when the game stops. An active ragdoll turns the IK off.

| Method | Description |
|---|---|
| `SetTarget(arm, position)` | The hand reaches a world position and keeps its animated rotation, until `ClearTarget`. |
| `SetTargetTransform(arm, transform)` | The hand reaches a world transform (e.g. `door:GetWorldMatrix()`), turned like it if Match Rotation is on. |
| `ClearTarget(arm)` | Back to the bone target from the editor (none = the animation). |
| `SetTargetBone(arm, bone, [offset])` | Another bone of the model as the target, `offset` is the hand's transform in that bone's space (default: on the bone). |
| `SetWeight(arm, weight, [fadeSeconds])` / `GetWeight(arm)` | 0 = animation, 1 = on the target, fades over the given seconds. |
| `SetPole(arm, position)` / `ClearPole(arm)` | The elbow bends toward a world position instead of the animation's side. |

`arm` is the arm's name in the component ("Left" / "Right" after Auto Setup). The functions return `false` for an
unknown arm (and log a warning). World targets are kept where they were set, call `SetTarget` every frame to follow
a moving object.

```lua
-- On the soldier (the model with the arm IK is a child): grab a door handle, then let go
local ik = This:FindChild("Soldier.model"):GetArmIKComponent()
function Update(deltaTime)
    ik:SetTarget("Left", handle:GetWorldPosition())
end
function OpenDoor()
    ik:SetWeight("Left", 1, 0.25)
end
function DoorOpened()
    ik:SetWeight("Left", 0, 0.3)
end
```

#### VehicleComponent: cars and trucks

A wheeled vehicle simulated by PhysX (engine, automatic gearbox, suspension, tires). Setting one up is in
[Vehicles.md](Vehicles.md). Wheel numbers are 1-based, front axle first.

| Method | Description |
|---|---|
| `SetInput(accelerate, steer, handbrake = 0)` | The usual game controls. `accelerate` -1..1: forward drives (brakes first when rolling backwards), backward brakes and then reverses, 0 coasts and holds the vehicle once it is slower than 1 m/s. `steer` -1 left .. 1 right. `handbrake` 0..1 on the wheels marked Handbrake. Call it every frame you drive. Until a script calls it the vehicle stands with the handbrake on. |
| `SetThrottle(0..1)` / `SetBrake(0..1)` / `SetGear(n or "auto")` | Direct control instead of `SetInput` (until `SetInput` is called again): gear -1 reverse, 0 neutral, 1.. forward. `SetSteer` / `SetHandbrake` work in both modes. |
| `GetSpeed()` | m/s along the vehicle's front, negative when reversing. `* 3.6` for km/h. |
| `GetVelocity()` | `Vector3`, m/s. |
| `GetRPM()` / `GetGear()` | Engine speed, and the gear (-1 reverse, 0 neutral, 1.. forward; during a shift the gear it shifts into). |
| `GetWheelCount()` / `IsWheelOnGround(wheel)` / `IsOnGround()` | Wheel contact, `IsOnGround` = any wheel. |
| `Teleport(transform)` / `Teleport(position, yawDegrees)` | Moves the vehicle and stops it, e.g. back on its wheels after a roll. `This:SetTransform` / `SetPosition` on the vehicle do the same. |
| `AddImpulse(impulse, position = center)` | Pushes the body (explosions). |

```lua
local vehicle = This:GetVehicleComponent()
function Update(dt)
    local accelerate = (Input:GetKeyHeld("W") and 1 or 0) - (Input:GetKeyHeld("S") and 1 or 0)
    local steer = (Input:GetKeyHeld("D") and 1 or 0) - (Input:GetKeyHeld("A") and 1 or 0)
    vehicle:SetInput(accelerate, steer, Input:GetKeyHeld("space") and 1 or 0)
    UI.Text(string.format("%d km/h", math.floor(math.abs(vehicle:GetSpeed() * 3.6))), "bottom")
end
```

#### CompoundBodyComponent: one body made of several objects

Put a **Compound Body Component** on a parent object and, while playing, its own mesh and every mesh below it whose
physics type collides (Static or Dynamic) become the parts of one simulated body instead of actors of their own: a
basket of five cubes, a cart of planks, a crate with handles. Each part collides as the convex hull of its model where
it is placed; parts weigh their mesh component's **Mass** (the component's Mass, if set, is the total instead), so
the center of mass is where the weight is. The parent moves with the body and the children with it; when the game
stops it is back where it started. No Collision and Trigger meshes keep their own behaviour, a Vehicle or another
Compound Body below is left to itself. A **Grabbable Component** on the parent picks the whole thing up.

| Settings | |
|---|---|
| Mass | kg, 0 = the parts' masses added up |
| Linear / Angular Damping | |
| Kinematic | moved by scripts (SetPosition / SetTransform) only |

`object:GetCompoundBodyComponent()`: `GetMass()`, `GetPartCount()`, `GetVelocity()` / `SetVelocity(v)`,
`GetAngularVelocity()`, `AddImpulse(impulse)`, `AddImpulseAtPosition(impulse, position)`. `SetPosition` /
`SetTransform` on the parent teleport the body.

#### GrabberComponent and GrabbableComponent: picking things up and carrying them

Two components. A **Grabbable Component** marks an object with a simulated body (mesh physics type Dynamic, not
kinematic, a Rigidbody, a Compound Body, a Vehicle Component's body, a felled tree's log) as something that can be carried; it has no settings, its **mass** (set on the mesh component) decides how it
handles. A **Grabber Component** goes on the object you look through (the player's camera): it reaches from that
object's position along its front and holds all the settings. A held body hangs on a PhysX D6 joint whose springs pull
its center of mass to a point in front of the grabber and keep its rotation relative to the grabber's heading.

How mass shows: **Max Force** (900 N) is shared between holding the weight up and moving the body, so a 10 kg crate
snaps to the hold point while a 40 kg box takes about three times as long, sags a few centimeters and trails a little
when you walk; **Max Torque** does the same for turning, and **Throw Impulse** (120 N s) throws 10 kg at 12 m/s but
40 kg at 3 m/s. Bodies over **Max Mass** (80 kg) can't be picked up; near Max Force / 9.81 kg they barely lift.

**Dragging** (Allow Drag, on by default): grabbing a body over Max Mass hooks a spring to the point the view ray hit
(`Grab(object)` without aiming uses where the view ray meets that object). It pulls that point towards the hold point
with **Drag Stiffness** (3000 N/m) and nothing holds its rotation, so a heavy log swings round behind you by the end you
hold. When moving it takes more than **Drag Break Force** (2500 N) for a quarter second the spring lets go: too heavy.
Sliding takes about friction x weight, so a 285 kg log (about 1400 N) can be dragged and a 1280 kg trunk can't.
Rotate does nothing while dragging. **Lift Speed** / **Drag Speed** are walking speed multipliers for the player
script (`GetMoveSpeedFactor`, global `GetCarrySpeedFactor()`): carrying slows down towards Lift Speed (0.6) as the
load nears Max Mass, dragging walks at Drag Speed (0.45) and slower as the spring strains.

With **Built-In Controls** on (the default) no script is needed while playing:

| Key (Grabber settings) | |
|---|---|
| Grab Key (`e`) | Picks up the grabbable under the crosshair within Reach (3 m), pressed again drops it. **Hold To Carry**: carried only while held. |
| Rotate Key (`r`) held + mouse | Turns it: left / right around the vertical, up / down around the grabber's right axis. Ask `IsRotatingHeldObject()` to stop mouse look meanwhile. |
| Scroll wheel | Nearer / further, Scroll Step (0.15 m) per notch, between Hold Distance min and max (0.9..3 m to its center). |
| Throw Key (`mouse1`, empty = none) | Throws it along the view. |

Also: **Frequency** / **Damping** (how stiffly light things follow), **Break Distance** (dropped when it stays that far
from the hold point, e.g. stuck behind a wall), **Rotate Speed**, **Max Throw Speed**. Selected, the grabber draws its
reach and hold range.

| GrabberComponent | Description |
|---|---|
| `GetAimedObject()` | The grabbable object under the crosshair within Reach, or `nil` (prompts). It can still be too heavy: check `CanGrab`. |
| `CanGrab(object)` | `true` when `Grab(object)` would pick it up: a Grabbable with a simulated body no heavier than Max Mass. |
| `GetMaxMass()` | The heaviest body it picks up, kg. |
| `CanDrag(object)` | `true` when `Grab(object)` would drag it: a grabbable body heavier than Max Mass, Allow Drag on. Whether it moves shows when trying. |
| `IsDragging()` | Holding something too heavy to lift, by the grabbed point. |
| `GetStrain()` | Dragging: the spring's pull / Drag Break Force (it lets go past 1), else 0. |
| `GetTimeSinceDragBreak()` | Seconds since a drag last let go because it was too heavy (show "too heavy" for a moment). |
| `GetMoveSpeedFactor()` | Walking speed multiplier: 1 empty handed, towards Lift Speed carrying Max Mass, Drag Speed (lower as it strains) dragging. |
| `Grab()` / `Grab(object)` | Picks up the aimed object / that object wherever it is (`true` when held). `false` without a Grabbable, for bodies that aren't simulated or are too heavy. |
| `Release()` / `Throw()` | Drops it / throws it along the view. |
| `Rotate(yawDegrees, pitchDegrees)` | Turns the held object (gamepads, scripted controls). |
| `IsHolding()` / `GetHeldObject()` / `IsRotating()` | |
| `GetHoldDistance()` / `SetHoldDistance(m)` | Distance from the grabber, kept inside the range. |
| `GetHoldPoint()` | The point the body is pulled to, `Vector3`. |
| `SetBuiltInControls(on)` / `GetBuiltInControls()` | Off: only scripts pick things up and move them. |

| GrabbableComponent | Description |
|---|---|
| `IsHeld()` / `GetHolder()` | Whether a grabber holds it, and the grabber's object. |
| `GetMass()` | kg. |

Globals: `GetHeldObject()` is the object any grabber carries or `nil`, `IsRotatingHeldObject()` is `true` while it
is being turned, `GetCarrySpeedFactor()` is the lowest `GetMoveSpeedFactor()` of every active grabber: multiply the
player's walking speed with it.

```lua
-- On the camera next to its Grabber: a prompt (Huge's Interaction.lua)
local grabber = This:GetGrabberComponent()
if not grabber:IsHolding() and grabber:GetAimedObject() then
    UI.Text("Pick Up  [E]")
end
-- Weapon: no shooting with full hands
if GetHeldObject() == nil and Input:GetKeyHeld("mouse1") then Fire() end
-- Mouse look
if IsRotatingHeldObject() then return end
```

#### RopeComponent: tying and untying ropes

A rope that holds two things together. In the editor it starts at its object (+ Start Offset) and is laid out along
the object's down axis (so the object's rotation decides how it starts), or reaches to **End Object**. **Attach Start**
holds the start at the object; off, and without an End Object, the rope is loose and falls.

What holds is a physics joint between what the two ends are tied to: they can't get further apart than the rope's
length (**Elastic**: they can, pulled back like a bungee cord, up to **Max Stretch**). An end is tied to the object's
body, or the nearest parent's (an empty object under a vehicle ties to the vehicle), else pinned at the object or a
world point, following the object when a script moves it. The rope you see hangs, swings and lies on the ground and on
static geometry, but it doesn't push anything, and the pull goes straight from end to end (around a tree too).

While playing a script can tie and untie either end. Two ends that can't move can't be pulled further apart than the
rope reaches (the drawn rope stops short of the far one), and the rope lets go of an object that is destroyed or
disabled. Calls made before the rope exists (in `Start`, the rope is built on
its first update) are applied right after it is built.

| Method | Description |
|---|---|
| `AttachStart()` / `AttachEnd()` | Pins that end to the world where it is now. |
| `AttachStart(object)` / `AttachEnd(object)` | Ties it to `object` where the end is now (to its body if it has one, else pinned at the object and following it). |
| `AttachStart(object, point)` / `AttachEnd(object, point)` | Ties it to `object` at the world `point` (a point of the object, it moves with it); the end is pulled there. |
| `AttachStart(point)` / `AttachEnd(point)` | Pins it to the world at `point`. |
| `DetachStart()` / `DetachEnd()` | Lets that end go. Both let go = a loose rope. |
| `IsStartAttached()` / `IsEndAttached()` | Whether the end is tied. |
| `GetStartObject()` / `GetEndObject()` | The object the end is tied to, `nil` for a world point or a loose end. |
| `GetStartPoint()` / `GetEndPoint()` | Where the end is (`Vector3`). |
| `GetPoints()` | Table of the rope's points from start to end (Segments + 1), empty before it is built. |
| `IsSimulated()` | The rope exists (from the first frame of play). |
| `GetLength()` | The rope's length, m. |
| `Rebuild()` | Builds the rope again from its settings on the next frame (tied ends are set from the settings again). |
| `SetLength(m)`, `SetSegments(n)` / `GetSegments()`, `SetRadius(m)` / `GetRadius()`, `SetDamping(d)` | Settings for the next build (`Rebuild()` or the next play). Length 0 with an End Object = the distance between the ends. Segments, Radius and Damping are the drawn rope's: its points, how far it stays off the ground, how quickly it stops swinging. |
| `SetElastic(on)` / `IsElastic()`, `SetStiffness(N/m)`, `SetMaxStretch(share)`, `SetStretchDamping(ratio)` | Elasticity for the next build: the ends can be pulled further apart than the rope's length against a spring. Stiffness is for the whole rope (a 10 kg weight stretches it 98 / Stiffness m), Max Stretch the most it stretches as a share of its length (0.3 = 30%), Stretch Damping 0 = bounces on, 1 = settles without bouncing. |
| `GetStretchedLength()` | The length along its points now: more than `GetLength()` while an elastic rope is stretched. |
| `SetColor(color [, alpha])` | Color of the drawn rope, right away. |

```lua
-- A rope hanging from This: tie its loose end to the crate the player brings over, cut it with a key
local rope = This:GetRopeComponent()
function Update(dt)
    local crate = GetGameObjectWithName("Crate")
    if rope == nil or crate == nil then return end
    if not rope:IsEndAttached() and (crate:GetPosition() - rope:GetEndPoint()):Length() < 0.5 then
        rope:AttachEnd(crate)            -- where the end touches it
    end
    if Input:GetKeyPressed("x") then
        rope:DetachStart()               -- falls with the crate
    end
end
```

#### TerrainComponent: ground height, layers and holes

The terrain made with the terrain editor (see `Docs/Terrain.md`). Positions are world space. Layers are numbered from 1
like Lua tables, in the order of the terrain's layer list. Points off the terrain or over a hole give `nil`.

| Method | Description |
|---|---|
| `GetHeight(position)` | Height of the ground under `position` (its x and z), or `nil`. |
| `GetNormal(position)` | The ground's normal there as a `Vector3`. |
| `GetLayer(position)` | The most painted layer there: its number and name (`local layer, name = terrain:GetLayer(p)`), or `nil`. |
| `GetLayerWeight(position, layer)` | 0..1, how much of the layer is painted there. |
| `GetLayerName(layer)` / `GetLayerCount()` | The layer's material name / how many layers there are. |
| `IsHole(position)` | `true` over a hole cut with the hole brush. |
| `Raycast(origin, direction, [maxDistance])` | The point where the ray meets the ground (`Vector3`), or `nil`. Goes through holes. Works without physics. |
| `GetSize()` | Length of a side in meters. |

The global `GetTerrainHeight(position)` asks every terrain in the scene and returns the highest ground under the
point, or `nil`.

```lua
-- Footsteps that sound like the ground: the layer under the player picks the sound
local terrain = GetGameObjectWithName("Terrain"):GetTerrainComponent()
local sounds = { "StepGrass.wav", "StepRock.wav", "StepSnow.wav" }
function OnStep()
    local layer = terrain:GetLayer(This:GetPosition())
    if layer then PlaySound(sounds[layer] or sounds[1], This:GetPosition()) end
end

-- Drop a pickup onto the ground
local ground = GetTerrainHeight(spawnPoint)
if ground then pickup:SetPosition(Vector3(spawnPoint.x, ground + 0.5, spawnPoint.z)) end
```

### Input

`Input` is a global object.

| Method | Description |
|---|---|
| `Input:GetKeyPressed(key)` | `true` on the frame the key went down. |
| `Input:GetKeyHeld(key)` | `true` while the key is down. |
| `Input:GetKeyReleased(key)` | `true` on the frame the key went up. |
| `Input:GetMouseMovement()` | Mouse movement since the last frame as a `Vector2`. |
| `Input:GetMousePosition()` | Cursor position in pixels of the game's view as a `Vector2`, the same pixels as `WorldToScreen` and the Draw functions. Use it with an unlocked cursor (strategy games, menus). |
| `Input:GetMouseWheel()` | Wheel notches turned during the last frame, positive away from the user. |

**Key names:** a single letter or digit (`"W"`, `"e"`, `"1"`, case doesn't matter), or one of
`"space"`, `"shift"`, `"control"`, `"alt"`, `"tab"`, `"enter"` (`"return"`), `"escape"`, `"up"`, `"down"`, `"left"`,
`"right"`, `"mouse1"` (left button), `"mouse2"` (right), `"mouse3"` (middle). Any other name is an error.

### Physics

Physics queries only hit objects that have a physics actor, so they work while the simulation runs.

```lua
local hit = Raycast(origin, direction, maxDistance)
if hit.hasHit then
    Log("Hit " .. (hit.gameObject and hit.gameObject:GetName() or "nothing") .. " at " .. tostring(hit.position))
end
```

| Function | Returns | Description |
|---|---|---|
| `Raycast(origin, direction, maxDistance)` | RaycastHit | First hit along the ray. `direction` should be normalized. |
| `RaycastIgnore(origin, direction, maxDistance, object)` | RaycastHit | Same, but ignores `object` and its hierarchy. Use it to shoot from inside the player. |
| `RaycastStatic(origin, direction, maxDistance)` | RaycastHit | Same, but only static geometry (level meshes, brushes, terrain, painted detail collision): loose bodies, vehicles and characters are ignored. For chase cameras. |
| `GetTerrainHeight(position)` | number or nil | Height of the highest terrain under the point (see [TerrainComponent](#terraincomponent-ground-height-layers-and-holes)). |
| `OverlapSphere(center, radius)` | table of GameObject | Every physics object touching the sphere. |
| `CreateJoint(type, objectA, objectB, anchor, axis)` | bool | Connects two objects with physics bodies (dynamic Mesh components). `type` is `"Ball"`, `"Hinge"` or `"Fixed"`. `objectA` can be `nil` to attach `objectB` to the world. Joints are removed when the game resets. |
| `CreateHingeJoint(objectA, objectB, anchor, axis, lowerDegrees, upperDegrees)` | bool | A hinge with angle limits, e.g. a door. |

`RaycastHit` fields: `hasHit`, `position`, `normal`, `distance` and `gameObject`, which can be `nil` when the hit actor has no object.

#### Cutting trees

Trees made with the tree generator (painted on a terrain with the detail brush, or shown by a Mesh component) can be felled and cut while the game plays, nothing has to be set up. Cutting a standing tree leaves a stump and drops the rest: the trunk is one body and every main branch its own body on a springy joint that can break when the tree lands. A fallen log can be cut again, square to its length where the ray hits. Cutting a branch that is still on the tree takes the whole branch off (one growing out of a log comes off at its base; branches that snapped off on landing can't be cut, `CanCutTree` is `false` for them with no reason): it falls to the ground, collides only with static geometry (characters, logs and other bodies pass through it, so do game ray casts) and fades away after `BranchFadeDelay` seconds. Every piece is a spawned GameObject (named like `Oak_3 Log`, `Oak_3 Branch`, `Oak_3 Stump`) with a Mesh component and a Tree Piece component that owns its body; `Raycast` returns them like any other object. Logs also have a Grabbable component, so a Grabber Component picks them up when they are under its Max Mass (wood is 700 kg/m³: a meter of a 30 cm thick trunk weighs about 200 kg); check `grabber:CanGrab(log)` to tell the player a log is too heavy. When the game stops the pieces are removed and the trees are back. Details in [Vegetation.md](Vegetation.md#felling-and-cutting-trees).

```lua
-- In the player camera's script: F cuts what the crosshair points at, up to 3 m away
local canCut, why = CanCutTree(This:GetPosition(), This:GetFront(), 3.0, This:GetParent())
if canCut then
    UI.Text("Cut  [F]")
    if Input:GetKeyPressed("f") then
        CutTree(This:GetPosition(), This:GetFront(), 3.0, This:GetParent())
    end
elseif why then
    UI.Text(why) -- e.g. "Too close to the end to cut"
end
```

| Function | Returns | Description |
|---|---|---|
| `CutTree(origin, direction, maxDistance?, ignore?)` | bool | Casts the ray (ignoring `ignore` and its hierarchy, like `RaycastIgnore`; `maxDistance` defaults to 3) and cuts the tree or piece it hits at the hit point. `false` when it hits no tree, a stump, a branch that was already cut off, or a log cut that would leave a piece shorter than `MinPieceLength`. |
| `CanCutTree(origin, direction, maxDistance?, ignore?)` | bool, string or nil | The same test without cutting, for prompts. The second result says why not when the ray hits a tree that can't be cut there: `"A stump can't be cut"`, `"Too short to cut"`, `"Too close to the end to cut"`, `"Too close to the ground to cut"`, `"Too close to the top to cut"`. It is `nil` when it can cut, or when nothing cuttable is aimed at (no prompt then). |
| `IsTreePiece(object)` | bool | Whether the object is a piece of a cut tree. |
| `SetTreeCutSettings(table)` | | Changes how trees break, for the rest of the session. Keys (defaults): `WoodDensity` (700 kg/m³), `BranchStrength` (18: a joint breaks at this many times its branch's weight), `BranchStiffness` (1.4 Hz spring), `BranchDamping` (0.25), `BranchSwing` (35°, how far a branch bends before its joint stops it), `MinBranchRadius` (0.025 m: thinner main branches stay part of the trunk), `TopBranchCull` (0.35: felling drops the main branches thinner than this share of the tree's thickest one, the top of the crown with their twigs and leaves, and the trunk above them; 0 keeps all), `MinPieceLength` (0.3 m), `CutGap` (0.04 m: the gap a cut leaves between the two pieces, like a saw kerf, so cuts show), `FellPush` (0.8 m/s at the top, along the cut direction), `MaxAimDistance` (0.4 m a hit may be off the bark), `BranchFadeDelay` (8 s a cut off branch lies there), `BranchFadeTime` (2 s it fades over before it is removed), `RollingResistance` (0.4: torque against a log rolling, as a share of its weight at its radius; logs keep rolling only down slopes steeper than about 22°). Applies to trees cut afterwards. |

### Navigation

`Navigation` is a global object, all points are world positions.

The navmesh is made from the static meshes and brushes with collision inside a **Navigation Bounds** object (Create
menu), which also sets the agent size. Press **Bake Navmesh** in its inspector: the result is saved to
`Scenes/<scene>.navmesh` and loaded with the scene. Nothing is ever baked when the game starts. A scene without a
Navigation Bounds object has no navmesh (`HasNavMesh()` is false), and one whose bounds were never baked warns at
start. When the level changes after a bake, starting the game warns that the navmesh is out of date and keeps using
it until you bake again.

| Method | Returns | Description |
|---|---|---|
| `Navigation:HasNavMesh()` | bool | Whether the scene has a baked navmesh (needs a Navigation Bounds object). |
| `Navigation:GetRandomPointInRadius(center, radius)` | Vector3 | A random reachable point, handy for wandering. |
| `Navigation:GetClosestPoint(point)` | Vector3 | Snaps a point onto the navmesh. |
| `Navigation:IsPointOnNavMesh(point, tolerance)` | bool | Whether the point is within `tolerance` of the navmesh. |
| `Navigation:GetPathLength(from, to)` | number | Walking distance along the navmesh, `-1` when there is no complete path. Use it to rank cover or flank spots by how far they really are (a spot behind a wall can be 2 m away in a straight line and 30 m to walk). |

### Messages and globals

Each script has its own Lua state, so scripts talk to each other through messages and shared globals.

```lua
-- Bullet.lua: damage whatever we hit
local damageDealt = SendMessage(hit.gameObject, "Damage", 25)

-- Enemy.lua
local health = 100
function OnMessage(name, value, sender)
    if name == "Damage" then
        health = health - value
        if health <= 0 then Destroy(This) end
        return value     -- tell the sender how much damage was taken
    end
    return 0
end
```

| Function | Description |
|---|---|
| `SendMessage(target, name [, value])` | Calls `OnMessage(name, value, sender)` on every script of `target`, where `sender` is your `This`, and returns the answer. `value` can be anything (number, table, string, `Vector3`, `GameObject`...), each script gets its own copy; left out it arrives as `0`. Several values go in a table: `SendMessage(enemy, "Damage", { amount = 25, direction = dir })`. The answer is whatever `OnMessage` returned (number, boolean, string, table, `Vector3`, `Vector2`, `Transform`, `GameObject`, component). With several scripts on the target, number answers are added up, otherwise the first script's answer that isn't a number wins. 0 if the target is dead or nobody answered. |
| `SetGlobal(name, number)` / `GetGlobal(name)` / `AddGlobal(name, delta)` | Numbers shared by every script. Unknown names read as 0. `AddGlobal` returns the new value. |
| `SetGlobalString(name, text)` / `GetGlobalString(name)` | Shared strings, unknown names read as `""`. |

Globals are cleared when the simulation starts or restarts.

Anything can be sent and answered:

```lua
-- Enemy.lua
function OnMessage(name, value, sender)
    if name == "GetInfo" then
        return { health = health, target = target, lastSeen = lastSeenPosition, alert = state == COMBAT }
    elseif name == "GetTarget" then
        return target or false      -- nil would arrive as 0, false is clearer to test
    end
end

-- Another script
local info = SendMessage(enemy, "GetInfo")
if info.alert and IsAlive(info.target) then ... end
SendMessage(enemy, "SetRoute", { Vector3(0, 0, 0), Vector3(10, 0, 5) })
SendMessage(enemy, "Alert", { by = This, position = noisePosition })
```

Each script has its own Lua state, so what is sent and answered is a **copy**: changing a received table doesn't
change the other script's table (send a message back to change it). Game objects and components stay the same objects.
Metatables don't come along, and functions can't be sent (they arrive as nil, with a warning in the log).

### Audio

Sounds are looked up by file name in the project, e.g. `"explosion.wav"`.

| Function | Description |
|---|---|
| `PlaySound(name, position [, volume])` | 3D sound at a world position. |
| `PlaySound2D(name [, volume])` | Plays without position, for UI and the player's own sounds. |

Volume goes up to 4, default 1. A clip can play up to 6 times at once, after that the oldest instance restarts.

### Drawing and HUD

Screen positions are in pixels from the top left corner of the game's view: the window, or the editor's viewport
panel when the game plays in it (the Fullscreen checkbox next to the play button is off). `GetScreenSize` and
`WorldToScreen` use the same pixels. Draw calls only last for the current frame, so call them from `Update`. Colors
are 0 to 1.

| Function | Description |
|---|---|
| `DrawText(text, x, y)` / `DrawText(text, vector2)` | White text. |
| `DrawTextEx(text, x, y, r, g, b, a, scale)` | Colored and scaled text. Scales snap to the closest prebaked font size (12 to 64 px, the default size is 16). |
| `GetTextWidth(text, scale)` | Width in pixels, use it for centering. |
| `DrawRect(x, y, w, h, r, g, b, a)` | Filled rectangle. |
| `DrawRectOutline(x, y, w, h, r, g, b, a, thickness)` | Rectangle outline. |
| `GetScreenSize()` | Viewport size as a `Vector2`. |
| `WorldToScreen(position)` | `Vector3` with the screen position in `x`, `y`. `z` is `1` when on screen, `0.5` when off screen and `0` when behind the camera. |
| `DrawLine(start, end)` / `DrawLineColor(start, end, r, g, b)` | Debug lines in 3D. |
| `DrawCircle(center, radius, r, g, b)` | Horizontal circle in 3D, e.g. a selection ring under a unit. |
| `ScreenPointToRay(x, y)` | Two values: the camera position and the unit direction through a pixel. `local o, d = ScreenPointToRay(m.x, m.y)` then `Raycast(o, d, 500)` finds what is under the mouse. |
| `SetCameraFov(degrees)` | Field of view, 10 to 150. Reset to 90 when the game restarts. |

### Game UI

The `UI` table is a ready made game UI for prototyping. You say *what* to show, the UI manager decides *where*: elements
are stacked in screen regions, animate in and out, scale with the resolution and are cleared when the game stops.
Every argument after the first one is optional.

```lua
function Start()
    hp = UI.Bar("Health")              -- full 100/100 bar, bottom left
    coins = UI.Counter("Coins")        -- top right
    goal = UI.Objective("Find the keycard")
    UI.Waypoint(GetGameObjectWithName("Keycard"), "Keycard")
    UI.Crosshair()
    UI.Title("Outpost Kappa", "Chapter 1")
end

function OnMessage(name, value)
    if name == "Damage" then UI.Add(hp, -value) UI.DamageFlash() end
    if name == "Coin" then UI.Add(coins) UI.Notify("+1 coin") end
end
```

**Layout.** Objectives go top left, counters top right, timers and the compass top center, bars bottom left,
notifications bottom right, prompts and progress under the crosshair, dialogs and subtitles bottom center.
Titles, popups, subtitles, dialogs and menus are **queued**: calling `UI.Popup` three times shows them one after another.

**Colors** can be a name (`"red"`, `"green"`, `"blue"`, `"yellow"`, `"orange"`, `"gold"`, `"cyan"`, `"purple"`,
`"pink"`, `"white"`, `"black"`, `"gray"`, `"accent"`), a hex string (`"#ff8800"`, `"#ff880080"`), a table
(`{1, 0.5, 0}`, `{255, 128, 0}`, `{r = 1, g = 0, b = 0, a = 0.5}`) or a `Vector3`.

#### Screen effects

| Function | Description |
|---|---|
| `UI.FadeOut(seconds = 1, color = "black")` | Fade the screen to a color and stay there. |
| `UI.FadeIn(seconds = 1)` | Fade back to the game. |
| `UI.FadeOutIn(seconds = 0.6, hold = 0.3, color = "black")` | Dip to black and back, e.g. around a teleport. |
| `UI.FadeTo(alpha, seconds = 1, color)` | Fade to a partial alpha (0 to 1). |
| `UI.GetFade()` / `UI.IsFading()` | Current fade alpha, and whether a fade is in progress. |
| `UI.Flash(color = white, seconds = 0.3)` | Full screen flash that fades out. |
| `UI.DamageFlash(strength = 0.35)` | Short red flash. |
| `UI.Vignette(strength = 0.5, color = "black")` | Darkened screen edges, `UI.Vignette(0)` removes it. Try `UI.Vignette(0.6, "red")` at low health. |
| `UI.Letterbox(on = true)` | Cinematic black bars, the HUD hides while they are shown. |
| `UI.Hud(visible = true)` | Show or hide every HUD element (messages, dialogs and menus stay visible). |
| `UI.Crosshair(style = "cross")` | `"cross"`, `"dot"`, `"circle"` or `false`/`"none"`. |
| `UI.Hitmarker(kill = false)` | Hit confirmation around the crosshair, red and larger for kills. |
| `UI.DamageFrom(position)` | Red arc around the crosshair pointing towards where damage came from. It follows the camera as you turn. |
| `UI.Compass(on = true)` | Heading strip at the top, waypoints show up on it. |
| `UI.SetAccent(color)` | Theme color used by every element without its own color (default gold). |

#### Messages

| Function | Description |
|---|---|
| `UI.Title(text, subtitle, seconds = 3.5)` | Large centered title card, e.g. a level name. Queued. |
| `UI.Popup(text, color = accent, seconds = 2.5)` | Banner in the upper middle, e.g. `"OBJECTIVE COMPLETE"`. Queued. |
| `UI.Notify(text, color = accent, seconds = 4)` | Toast in the bottom right corner, at most 5 at once. |
| `UI.Subtitle(text, speaker, seconds)` | Subtitle at the bottom, the duration defaults to the text length. Queued. |
| `UI.Dialog(text, speaker)` | Dialog box with a typewriter effect. The player presses **E**, **Space**, **Enter** or clicks to finish the text, then again to close it. Queued, returns an id. |
| `UI.IsDialogOpen()` | Whether a dialog is showing. |
| `UI.Choice(title, option1, option2, ...)` | Modal menu, options can also be one table: `UI.Choice("Paused", {"Resume", "Quit"})`. Picked with the mouse, **W/S** or arrows and **Enter**, or the number keys. The mouse cursor is unlocked while it's open. Queued, returns an id. |
| `UI.GetChoice(id)` | `0` while the menu is open, then the picked option (1 based). |
| `UI.IsBlocking()` | `true` while a dialog or menu is open, skip gameplay input then. |
| `UI.FloatingText(text, position, color = white)` | Text that floats up from a `Vector3` or game object and fades, e.g. damage numbers. |

#### Every frame

These are only shown on the frame they are called, call them from `Update` while they should be visible.

| Function | Description |
|---|---|
| `UI.Prompt(text, key)` | Interaction hint under the crosshair, `UI.Prompt("Open door", "E")` shows a key cap. |
| `UI.Progress(value, text)` | Ring around the crosshair filled from 0 to 1, e.g. hold to hack. |
| `UI.Text(text, anchor = "center", scale = 1, color = white)` | Text placed by anchor: `"top"`, `"bottom"`, `"left"`, `"right"`, `"center"` or a combination such as `"topleft"`. Texts with the same anchor stack. |

#### HUD elements

These stay until removed and return an id used to change them.

| Function | Description |
|---|---|
| `UI.Counter(label, value = 0)` | Label and number, the number rolls and flashes when it changes. Use `UI.SetMax` to show `12 / 30`. |
| `UI.Bar(label = "Health", max = 100, color)` | Bar that starts full and shows recent damage as a fading trail. The color is picked from the label when not given (health, stamina, shield, mana, oxygen). Blinks below 25%. |
| `UI.Timer(seconds, label)` | Countdown when `seconds` is given, otherwise counts up. Turns red and shows tenths under 10 seconds. `UI.Get(id)` returns the time. |
| `UI.Objective(text, count)` | Objective with a checkbox. With a count it shows progress, e.g. `UI.Objective("Collect cells", 3)` then `UI.Set(id, 1)`. |
| `UI.Complete(id)` | Check an objective, it turns green and leaves after a moment. |
| `UI.Waypoint(target, label, color)` | Marker on a game object or `Vector3` with its distance. Off screen it becomes an arrow on the screen edge. Removed when the object is destroyed. |
| `UI.WorldBar(object, max = 100, height = 2)` | Small health bar above an object, shown while it is damaged. |

| Function | Description |
|---|---|
| `UI.Set(id, value)` / `UI.Get(id)` | Change or read a counter, bar, timer, objective count or world bar. Bars are clamped to their max. |
| `UI.Add(id, amount = 1)` | Adds to the value and returns the new value. |
| `UI.SetMax(id, max)` | Change the max of a bar, counter or objective. |
| `UI.SetText(id, text)` / `UI.SetColor(id, color)` | Change an element's text or color. |
| `UI.Remove(id)` / `UI.Exists(id)` | Remove an element (it animates out), and whether it is still shown. |
| `UI.Clear()` | Remove every element. |

### Utilities

| Function | Description |
|---|---|
| `GetTime()` | Seconds since the application started. |
| `BakeLighting()` / `BakeReflectionProbes()` | Bakes the GI volume and every reflection probe again, over the next frames. Baked lighting doesn't follow lights by itself, call this after switching lights that should change a room's bounced light (it costs rendering time while it runs, don't call it every frame). |
| `Log(message)` / `LogWarning(message)` / `LogError(message)` | Write to the editor log. Warnings and errors are colored and written right away. |
| `SetCursorLocked(bool)` | Hide and lock the mouse to the window, for mouse look. Unlocked automatically when the game stops. |
| `RestartGame()` | Resets the scene to its starting state on the next frame. |
| `SetTimeScale(scale)` / `GetTimeScale()` | Game speed from 0 (paused) to 8. Physics, navigation and every script's `dt` are scaled, `GetTime()` is not. Scripts keep running while paused (with `dt` 0), so a pause menu still works. Reset to 1 when the game restarts. |
| `HasLaunchArgument(name)` | Whether the application was started with e.g. `-autotest`. |
| `QuitApplication()` | Closes the application. |

### Mathf and Util

Two helper tables every script has, no `require` needed. Angles are radians like the rest of the engine. Functions
marked *(n/v)* take numbers or `Vector3` values.

```lua
-- Smooth camera follow, independent of the frame rate
camPos = Mathf.Damp(camPos, target, 8, dt)

-- Turn toward the player at 3 radians per second
local wanted = Mathf.DirectionToYaw(player:GetPosition() - This:GetPosition())
yaw = Mathf.MoveTowardsAngle(yaw, wanted, 3 * dt)

-- Fire rate and a pop-in animation
local fireCooldown = Util.Cooldown(0.12)
function Update(dt)
    fireCooldown:Update(dt)
    if Input:GetKeyHeld("mouse1") and fireCooldown:Trigger() then Fire() end
    local scale = Mathf.Lerp(0, 1, Mathf.Ease.OutBack(popTimer:Progress()))
end
```

**Numbers**

| Function | Description |
|---|---|
| `Mathf.Clamp(v, min, max)` / `Mathf.Clamp01(v)` | Limit a value. |
| `Mathf.Lerp(a, b, t)` *(n/v)* / `Mathf.LerpUnclamped(a, b, t)` | Blend from `a` to `b`, `t` is clamped to 0..1 by `Lerp`. |
| `Mathf.InverseLerp(a, b, v)` | Where `v` is between `a` and `b`, 0..1. |
| `Mathf.Remap(v, inMin, inMax, outMin, outMax)` / `Mathf.RemapClamped(...)` | Map a value from one range to another. |
| `Mathf.SmoothStep(a, b, t)` / `Mathf.SmootherStep(a, b, t)` | Lerp with eased start and end. |
| `Mathf.Sign(v)`, `Mathf.Round(v [, decimals])`, `Mathf.Snap(v, step)` | -1/0/1, rounding, nearest multiple of `step`. |
| `Mathf.Approximately(a, b [, epsilon])` | Equal within 0.00001 (or `epsilon`). |
| `Mathf.Repeat(t, length)` / `Mathf.PingPong(t, length)` | Wrap into 0..length, or go back and forth. |
| `Mathf.PI`, `Mathf.TAU`, `Mathf.Deg2Rad`, `Mathf.Rad2Deg`, `Mathf.Epsilon`, `Mathf.Infinity` | Constants. |

**Moving toward a target**

| Function | Description |
|---|---|
| `Mathf.MoveTowards(current, target, maxDelta)` *(n/v)* | Step toward the target at a fixed speed (`maxDelta = speed * dt`), never overshoots. |
| `Mathf.Damp(current, target, sharpness, dt)` *(n/v)* | Exponential smoothing that behaves the same at any frame rate. Higher sharpness is faster, it gets most of the way in about `1 / sharpness` seconds. Use it instead of `Lerp(a, b, 0.1)` every frame. |
| `Mathf.SmoothDamp(current, target, velocity, smoothTime, dt [, maxSpeed])` *(n/v)* | Spring-like follow that eases in and out. Returns the new value **and** velocity, keep the velocity between frames: `x, xVel = Mathf.SmoothDamp(x, goal, xVel, 0.3, dt)`. Start with `0` (numbers) or `nil` (vectors). |

**Angles (radians)**

| Function | Description |
|---|---|
| `Mathf.WrapAngle(a)` | Into -pi..pi. |
| `Mathf.DeltaAngle(a, b)` | Shortest signed turn from `a` to `b`. |
| `Mathf.LerpAngle(a, b, t)`, `Mathf.MoveTowardsAngle(a, b, maxDelta)`, `Mathf.DampAngle(a, b, sharpness, dt)` | Like the number versions, but turn the short way around. |
| `Mathf.YawToDirection(yaw)` / `Mathf.DirectionToYaw(direction)` | The facing direction of a yaw and back, matching `MakeTransform(position, Vector3(0, yaw, 0))` and `SpawnPrefabAt`'s yaw. |
| `Mathf.RotateY(v, angle)` | Turn a vector around the up axis, the same way as increasing yaw. |

**Vectors**

| Function | Description |
|---|---|
| `Mathf.Direction(from, to)` | Unit vector from one point to another, `(0, 0, 0)` if they're the same. |
| `Mathf.Flatten(v)` / `Mathf.DistanceXZ(a, b)` | Drop the height, for movement and distances on the ground. |
| `Mathf.ClampMagnitude(v, maxLength)` | Shorten a vector that is too long. |
| `Mathf.Angle(a, b)` | Angle between two directions, 0..pi. |
| `Mathf.Reflect(v, normal)`, `Mathf.Project(v, onNormal)`, `Mathf.ProjectOnPlane(v, planeNormal)` | Bounce off a surface, split a vector along a direction or a plane (sliding along walls). |

**Random**. Each script gets its own random sequence when it starts, so you don't need `math.randomseed`.

| Function | Description |
|---|---|
| `Mathf.RandomRange(min, max)` / `Mathf.RandomInt(min, max)` | Decimal number, or whole number with both ends included. |
| `Mathf.RandomChance(p)` / `Mathf.RandomSign()` | `true` with probability `p` (0..1), or -1/1. |
| `Mathf.RandomElement(list)` | A random element, `nil` for an empty list. |
| `Mathf.RandomWeighted(weights)` | Index picked by weight: `{ 70, 25, 5 }` gives 1 most of the time. |
| `Mathf.RandomOnUnitSphere()` / `Mathf.RandomInsideUnitSphere()` | Random direction, or point in a ball of radius 1. |
| `Mathf.RandomInsideCircle([radius])` | Point on the ground (y = 0) within the radius, for spawn spread. |
| `Mathf.Shuffle(list)` | Shuffles in place and returns the list. |

**Easing** (`Mathf.Ease.*`, `t` from 0 to 1, returns 0 at the start and 1 at the end): `Linear`, `InQuad`, `OutQuad`,
`InOutQuad`, `InCubic`, `OutCubic`, `InOutCubic`, `InSine`, `OutSine`, `InOutSine`, `InExpo`, `OutExpo`, `InBack`,
`OutBack`, `OutElastic`, `InBounce`, `OutBounce`. Use with Lerp: `Mathf.Lerp(a, b, Mathf.Ease.OutCubic(t))`.

**Util**

| Function | Description |
|---|---|
| `Util.Timer(duration [, loop])` | `timer:Update(dt)` returns `true` on the frame it fires (every `duration` seconds when looping, once otherwise). Also `:Reset([duration])`, `:Progress()` (0..1), `:Remaining()`. |
| `Util.Cooldown(duration)` | `cooldown:Update(dt)` every frame; `cooldown:Trigger()` starts it and returns `true` only if it was ready. Also `:Ready()`, `:Reset()`. |
| `Util.Contains(list, value)`, `Util.IndexOf(list, value)`, `Util.RemoveValue(list, value)` | Search and remove in arrays. |
| `Util.Count(t)`, `Util.Keys(t)` | Number of entries and list of keys of any table (`#` only counts the array part). |
| `Util.Copy(t)` / `Util.DeepCopy(value)` | Shallow copy, or a full copy including nested tables and `Vector3` values (game objects are shared, not copied). |
| `Util.Map(list, fn)`, `Util.Filter(list, fn)` | New list with `fn(element, index)` applied, or with the elements where it returns `true`. |
| `Util.MinBy(list, score)` | Element with the lowest `score(element)` and that score, e.g. the closest enemy: `Util.MinBy(enemies, function(e) return e:GetPosition():Distance(myPos) end)`. |
| `Util.FormatTime(seconds)` | `"1:15"`, or `"1:02:05"` past an hour, for HUD clocks. |
| `Util.Dump(value)` | Readable text for any value including nested tables: `Log(Util.Dump(state))`. |

Timers and cooldowns count the `dt` you give them, so they slow down and pause with `SetTimeScale`.

---

## Recipes

### First person controller

```lua
-- Needs a CharacterController component. "Camera" is an object with a Camera component, the game renders from it.
local SPEED, JUMP, GRAVITY, SENSITIVITY = 5.0, 5.5, -18.0, 0.002

local controller, camera
local yaw, pitch, verticalSpeed = 0.0, 0.0, 0.0

function Start()
    controller = This:GetCharacterControllerComponent()
    camera = GetGameObjectWithName("Camera")
    SetCursorLocked(true)
end

function Update(dt)
    -- Look
    local mouse = Input:GetMouseMovement()
    yaw = yaw - mouse.x * SENSITIVITY -- a smaller yaw turns right
    pitch = math.max(-1.5, math.min(1.5, pitch + mouse.y * SENSITIVITY))
    This:SetRotation(Vector3(0, yaw, 0))

    -- Walk, flattened so looking up doesn't slow you down
    local front = This:GetFront()
    local right = -This:GetLeft()
    local move = Vector3()
    if Input:GetKeyHeld("W") then move = move + front end
    if Input:GetKeyHeld("S") then move = move - front end
    if Input:GetKeyHeld("D") then move = move + right end
    if Input:GetKeyHeld("A") then move = move - right end
    if move:Length() > 0 then move = move:Normalize() * SPEED end

    -- Gravity and jumping, the controller has no gravity of its own
    if controller:IsOnGround() then
        verticalSpeed = Input:GetKeyPressed("space") and JUMP or -1.0
    else
        verticalSpeed = verticalSpeed + GRAVITY * dt
    end
    if controller:HitCeiling() and verticalSpeed > 0 then verticalSpeed = 0 end

    controller:Move(Vector3(move.x, verticalSpeed, move.z) * dt)

    if camera then
        camera:SetPosition(This:GetPosition() + Vector3(0, 0.7, 0))
        camera:SetRotation(Vector3(pitch, yaw, 0))
    end
end
```

### Shooting with a raycast

```lua
function Update(dt)
    if Input:GetKeyPressed("mouse1") then
        local origin = camera:GetPosition()
        local direction = camera:GetFront()
        local hit = RaycastIgnore(origin, direction, 200.0, This)
        if hit.hasHit then
            DrawLineColor(origin, hit.position, 1, 0.8, 0.2)
            if hit.gameObject then
                SendMessage(hit.gameObject, "Damage", { amount = 25, position = hit.position })
                local mesh = hit.gameObject:GetMeshComponent()
                if mesh and mesh:IsDynamic() then
                    mesh:AddImpulseAtPosition(direction * 5.0, hit.position)
                end
            end
        end
        PlaySound2D("shot.wav", 0.6)
    end
end
```

### Spawning and cleaning up

```lua
local spawned = {}

function Update(dt)
    if Input:GetKeyPressed("E") then
        local position = This:GetPosition() + This:GetFront() * 2.0
        local crate = SpawnPrefabAt("Crate", position, math.random() * math.pi * 2)
        if crate then table.insert(spawned, crate) end
    end

    -- Forget objects that were destroyed somewhere else
    for i = #spawned, 1, -1 do
        if not IsAlive(spawned[i]) then table.remove(spawned, i) end
    end
end
```

### A simple HUD

```lua
function Update(dt)
    local screen = GetScreenSize()

    -- Health bar
    local health = GetGlobal("PlayerHealth") / 100.0
    DrawRect(20, screen.y - 40, 200, 16, 0, 0, 0, 0.5)
    DrawRect(20, screen.y - 40, 200 * health, 16, 0.85, 0.2, 0.2, 0.9)
    DrawRectOutline(20, screen.y - 40, 200, 16, 1, 1, 1, 0.6, 1)

    -- Centered hint that fades out
    local hint = GetGlobalString("Hint")
    local age = GetTime() - GetGlobal("HintTime")
    if hint ~= "" and age < 3.0 then
        local width = GetTextWidth(hint, 1.5)
        DrawTextEx(hint, (screen.x - width) * 0.5, screen.y * 0.7, 1, 1, 1, 1.0 - age / 3.0, 1.5)
    end

    -- Name tag above an object
    local target = GetGameObjectWithName("Terminal")
    if target then
        local p = WorldToScreen(target:GetPosition() + Vector3(0, 1.5, 0))
        if p.z == 1 then DrawText("Terminal", p.x - 25, p.y) end
    end
end
```

### Prototyping with the UI library

A complete little game loop: collect three cells before the timer runs out, with a pause menu.

```lua
local timer, goal, pause

function Start()
    SetCursorLocked(true)
    UI.FadeIn(1.5)
    UI.Title("Power Outage", "Restore the generator")
    UI.Crosshair("dot")
    UI.Compass()
    timer = UI.Timer(120)
    goal = UI.Objective("Collect power cells", 3)
    for _, cell in ipairs(FindGameObjectsWithPrefix("PowerCell")) do
        UI.Waypoint(cell, "Cell")
    end
end

function Update(dt)
    if pause then
        local choice = UI.GetChoice(pause)
        if choice == 1 then pause = nil end
        if choice == 2 then RestartGame() end
        return
    end
    if UI.IsBlocking() then return end
    if Input:GetKeyPressed("escape") then
        pause = UI.Choice("Paused", "Resume", "Restart")
        return
    end

    local hit = Raycast(This:GetPosition(), This:GetFront(), 3)
    if hit.hasHit and hit.gameObject:GetName():find("PowerCell") then
        UI.Prompt("Take power cell", "E")
        if Input:GetKeyPressed("E") then
            Destroy(hit.gameObject) -- its waypoint goes away with it
            if UI.Add(goal) == 3 then
                UI.Complete(goal)
                UI.Popup("POWER RESTORED", "green")
                UI.Remove(timer)
            end
        end
    end

    if UI.Exists(timer) and UI.Get(timer) <= 0 then
        UI.Remove(timer)
        UI.FadeOut(2, "red")
        UI.Title("Out of time")
    end
end
```

### Wandering AI

```lua
-- Needs a NavmeshActor component
local agent
local nextWanderTime = 0

function Start()
    agent = This:GetNavmeshActorComponent()
    agent:SetMaxSpeed(2.0)
end

function Update(dt)
    if not Navigation:HasNavMesh() then return end

    local player = GetGameObjectWithName("Player")
    if player and player:GetPosition():Distance(This:GetPosition()) < 10 then
        agent:SetMaxSpeed(4.0)
        agent:SetTarget(player:GetPosition())
    elseif GetTime() > nextWanderTime or not agent:HasTarget() then
        agent:SetMaxSpeed(2.0)
        agent:SetTarget(Navigation:GetRandomPointInRadius(This:GetPosition(), 15.0))
        nextWanderTime = GetTime() + 5.0
    end
end
```

### Trigger volumes

Set a mesh component's **Rigidbody Type** to **Trigger** to make an area that reports what enters it. The model's
convex hull is the volume (the Default Cube works well, scale it to fit). Nothing collides with a trigger, and raycasts,
`OverlapSphere` and character controllers go through it. It follows its object, so scripts can move it.

- Scripts on the **trigger** get `OnTriggerEnter(other)`, `OnTriggerStay(other)` and `OnTriggerLeave(other)` with the
  object that entered. Scripts on the **entering object** get the same callbacks with the trigger as `other`.
- Dynamic bodies, kinematic bodies, character controllers and active ragdolls are reported. Static geometry and other
  triggers are not. An object with several bodies (a ragdoll) enters once and leaves when its last body is out.
- `OnTriggerStay` runs every frame while the objects overlap, starting the frame after `OnTriggerEnter`.
- A deactivated object leaves. A **destroyed** object gets no `OnTriggerLeave`, so check `IsAlive` if you keep a list of
  the objects inside.
- A trigger is drawn like any mesh. Untick **Visible** (or call `This:GetMeshComponent():SetVisible(false)`) to hide it.
  Triggers are left out of the GI bake.

```lua
-- Jump pad: launches whatever enters it, and slows down players standing on it
function OnTriggerEnter(other)
    local mesh = other:GetMeshComponent()
    if mesh and mesh:IsDynamic() and not mesh:IsKinematic() then
        local v = mesh:GetVelocity()
        mesh:SetVelocity(Vector3(v.x, 12, v.z))
    end
end

function OnTriggerStay(other)
    local controller = other:GetCharacterControllerComponent()
    if controller then
        Log("player speed " .. controller:GetVelocity():Length())
    end
end

function OnTriggerLeave(other)
    Log(other:GetName() .. " left " .. This:GetName())
end
```

### Groups and load zones

A **group** is a folder of the hierarchy: right click the Game Objects list > **Create Group** (or Create > Group,
or select objects and press **Ctrl+G** to put them in a new one). While a group is the *current group* (shown above
the list, and right after creating one), objects you create, drop in or build with the level builder go into it.
Drag objects onto a group to move them in.

The eye on a group's row turns the group and everything in it off: it isn't drawn, its scripts don't run and nothing
in it collides. That state is saved with the scene. A script switches areas the same way, which makes load zones:

```lua
-- LoadZone.lua on a trigger volume at the village entrance (outside the group, a disabled trigger can't fire).
-- Entering switches the village on, the forest off.
local P = Properties {
    Show = "Coastal Village",
    Hide = "Forest",
}

local function Switch(name, enabled)
    local group = GetGameObjectWithName(name)
    if group then
        group:SetEnabled(enabled)
    end
end

function OnTriggerEnter(other)
    if other:GetCharacterControllerComponent() then -- the player
        Switch(P.Show, true)
        Switch(P.Hide, false)
    end
end
```

Things to know:
- Disable a group in the editor to start the game with it off. Scripts inside it run `Start` when it is first
  enabled.
- Everything goes back to how the scene was saved when the game stops.
- Objects in a disabled group stay loaded (memory, the file is read with the scene). Switching saves the cost of
  drawing, updating and colliding, the switch itself is instant.

### Reacting to impacts

```lua
-- Breakable crate: breaks when hit hard enough
function OnContact(other, impulse, position)
    if impulse > 40 then
        PlaySound("crate_break.wav", position)
        for i = 1, 4 do
            SpawnPrefabAt("Debris", position + Vector3(math.random() - 0.5, 0.3, math.random() - 0.5))
        end
        Destroy(This)
    end
end
```

### Picking under the mouse (strategy games)

```lua
function Update(dt)
    local mouse = Input:GetMousePosition()
    local origin, direction = ScreenPointToRay(mouse.x, mouse.y)
    local hit = Raycast(origin, direction, 500.0)
    if hit.hasHit then
        DrawCircle(hit.position + Vector3(0, 0.05, 0), 1.0, 0.3, 1.0, 0.4)
        if Input:GetKeyPressed("mouse2") and hit.gameObject then
            SendMessage(hit.gameObject:GetRoot(), "Clicked", hit.position)
        end
    end
end
```

The `FPS game` project next to the engine has complete, larger examples: `Player.lua` (controller, weapons, carrying
objects), `Enemy.lua` (perception, navmesh AI, combat) and `GameDirector.lua` (mission flow and HUD). The `RTS game`
project has `Commander.lua` (RTS camera, box selection, orders, a command card and minimap), `Unit.lua` and `EnemyAI.lua`.

---

## Gotchas

- **Vectors are shared by reference.** `local a = b` makes `a` and `b` the same vector, so `a.x = 5` also changes `b`.
  Use `b:Copy()` when you want to change a vector independently. Math operators (`a + b`, `a * 2`) always return
  new vectors, so they're safe.
- **`Normalize()` returns a new vector**, write `dir = dir:Normalize()`.
- **Character controllers have no gravity.** See the [controller recipe](#first-person-controller), and multiply by `dt`
  because `Move` takes a distance, not a velocity.
- **Objects can disappear.** Anything you stored may be destroyed by another script. Check `IsAlive(object)` before
  using objects you kept between frames. `Destroy` happens at the end of the frame.
- **`GetTransform()` returns a copy.** Change it, then call `SetTransform`.
- **Parenting while playing is undone.** Objects a script reparents with `SetParent` / `Unparent` go back under
  their old parent when the game stops. A scene object attached to a spawned object that is destroyed is hidden
  instead of destroyed with it, and comes back on stop.
- **Radians everywhere.** `SetRotation(Vector3(0, math.rad(90), 0))` turns an object 90 degrees.
- **Raycasts only hit physics objects**, and only while the simulation runs.
- **Unknown key names are errors.** Use the [names listed above](#input), F keys are not mapped yet.
- **Lua 5.1.** Use `math.floor(a / b)` instead of `a // b`, and `unpack` instead of `table.unpack`.
- **UI input is shared.** Dialogs and menus listen to E, Space, Enter, W/S and the mouse. Check `UI.IsBlocking()`
  before handling those keys in gameplay scripts, and `UI.Prompt`/`UI.Progress`/`UI.Text` must be called every frame.

## Properties: values set per object in the editor

A script can declare values that show up on its Script component in the inspector, so several objects can use the
same script with different settings (a weapon's sounds, an enemy's animations, a door's speed). Call `Properties`
once, **at the top of the file**, and use the table it returns:

```lua
local P = Properties {
    Damage      = 25,                                        -- number
    Automatic   = true,                                      -- boolean
    DisplayName = "Rifle",                                   -- string
    MuzzleOffset = Vector3(0, 0.1, 0.6),                     -- Vector3
    FireSounds  = List("audio", { "shot1.wav", "shot2.wav" }), -- list of sound files
    ReloadAnim  = Asset("animation", "Rifle_Reload"),        -- one animation clip
    Spread      = List{ 0.5, 1.0, 2.0 },                     -- list, the kind comes from the first element
    Waypoints   = List("vector3"),                           -- empty list of positions
}

function Fire()
    PlaySound(P.FireSounds[math.random(#P.FireSounds)], This:GetPosition())
    This:GetAnimatorComponent():Play(P.ReloadAnim, true)
end
```

| Declaration | Inspector | Value in the script |
|---|---|---|
| a number, boolean, string or `Vector3` | field of that type | the value |
| `Asset(kind, default)` | file name field, drop a file of that kind from the asset browser | the file name (string) |
| `List(kind, defaults)` / `List{ ... }` | list with add, remove and move up buttons; drop several assets on an asset list to add them all | a Lua array |

Kinds: `"number"`, `"boolean"`, `"string"`, `"vector3"`, and the asset kinds `"audio"` (or `"sound"`), `"animation"`,
`"prefab"`, `"material"`, `"model"`, `"texture"`, `"scene"`, `"script"`. Assets are file names with the extension
(`"shot1.wav"`, `"Run.anim"`), which `PlaySound` and the AnimatorComponent take directly. `SpawnPrefab` wants the name
without `.prefab`: `SpawnPrefab(P.Enemy:gsub("%.prefab$", ""))`.

- The values in the script are the **defaults**. Only the values you change on an object are saved (in the scene or
  prefab, shown in blue in the inspector); right click a name to reset it. Changing a default in the script changes
  every object that kept it.
- Changes are undoable. While the game plays, a change goes straight into the running script's table (lists are
  refilled in place) and is undone when the game stops, like other play edits.
- The editor reads the declaration by running the file in a separate Lua state up to the `Properties` call, so code
  above it runs without `This` and must not need the game. Put `Properties` first.
- Properties are listed in the order of the file. Values that can't be shown (functions, tables of tables) are passed
  through to the script unchanged and aren't in the inspector.
- If you change a property's kind in the script, values saved with the old kind are ignored, and the inspector offers to
  remove them.

## Changing variables while the game plays

While the game plays, a script component in the inspector (the editor's Object Properties, with Fullscreen off
next to the play button) lists the script's variables and lets you change them in the
running script: numbers, booleans, strings and `Vector3` values that are

- globals the script made (`speed = 4`), or
- locals at the top of the file that its functions use (`local WALK_SPEED = 4.6` used in `Update`). A local that
  no function uses doesn't exist anymore once the file ran, so it isn't listed.

A change is seen the next time the script reads the variable, so values copied at `Start` (e.g. a health value set
from `MAX_HEALTH`) only change what is computed from them later. Like every change made while playing, they are gone
when the game stops: change the script file to keep a value.

