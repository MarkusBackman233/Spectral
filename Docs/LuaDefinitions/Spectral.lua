---@meta Spectral
-- Type definitions of the Spectral Lua API for the Lua Language Server (VS Code "Lua" extension by sumneko).
-- This file is never run, it only describes the bindings in Engine/Script.cpp (SetBindings) and
-- Engine/UIManager.cpp (RegisterLuaBindings). Keep it in sync with them and with Docs/LuaScripting.md.

-------------------------------------------------------------------------------- Aliases

---Key names accepted by `Input`. A single letter or digit also works ("W", "e", "1"), case doesn't matter.
---@alias KeyName
---| "space"
---| "shift"
---| "control"
---| "alt"
---| "tab"
---| "enter"
---| "return"
---| "escape"
---| "up"
---| "down"
---| "left"
---| "right"
---| "mouse1" # left button
---| "mouse2" # right button
---| "mouse3" # middle button
---| string

---A color name, a hex string ("#ff8800", "#ff880080"), a table ({1, 0.5, 0}, {255, 128, 0}, {r = 1, g = 0, b = 0, a = 0.5}) or a Vector3.
---@alias UIColor
---| "red"
---| "green"
---| "blue"
---| "yellow"
---| "orange"
---| "gold"
---| "cyan"
---| "purple"
---| "pink"
---| "white"
---| "black"
---| "gray"
---| "accent"
---| string
---| number[]
---| { r: number, g: number, b: number, a?: number }
---| Vector3

---Id of a UI element, returned by the UI functions that create one.
---@alias UIId integer

---@alias UIAnchor "center"|"top"|"bottom"|"left"|"right"|"topleft"|"topright"|"bottomleft"|"bottomright"|string

---@alias CrosshairStyle "cross"|"dot"|"circle"|"none"|false

---@alias JointType "Ball"|"Hinge"|"Fixed"

---@alias ComponentName "Mesh"|"Light"|"Rigidbody"|"CubeCollider"|"Ragdoll"|"Rope"

-------------------------------------------------------------------------------- Vector3

---3D vector. Vectors are shared by reference: `local a = b` makes both names the same vector, use `Copy()`.
---Math operators always return new vectors. With a number they apply to every component, `a * b` multiplies component by component.
---@class Vector3
---@field x number
---@field y number
---@field z number
---@operator add(Vector3|number): Vector3
---@operator sub(Vector3|number): Vector3
---@operator mul(Vector3|number): Vector3
---@operator div(Vector3|number): Vector3
---@operator unm: Vector3
---@overload fun(): Vector3
---@overload fun(x: number, y: number, z: number): Vector3
Vector3 = {}

---@param other Vector3
---@return number
function Vector3:Dot(other) end

---@param other Vector3
---@return Vector3
function Vector3:Cross(other) end

---@return number
function Vector3:Length() end

---Cheaper than `Length()` for comparisons.
---@return number
function Vector3:LengthSquared() end

---Returns a **new** unit length vector, the original is not changed.
---@return Vector3
function Vector3:Normalize() end

---An independent copy.
---@return Vector3
function Vector3:Copy() end

---Distance between two points.
---@param other Vector3
---@return number
function Vector3:Distance(other) end

---Linear interpolation, `t` from 0 to 1.
---@param other Vector3
---@param t number
---@return Vector3
function Vector3:Lerp(other, t) end

-------------------------------------------------------------------------------- Vector2

---@class Vector2
---@field x number
---@field y number
---@operator add(Vector2|number): Vector2
---@operator sub(Vector2|number): Vector2
---@operator mul(Vector2|number): Vector2
---@operator div(Vector2|number): Vector2
---@overload fun(): Vector2
---@overload fun(x: number, y: number): Vector2
Vector2 = {}

---@param other Vector2
---@return number
function Vector2:Dot(other) end

---@param other Vector2
---@return number
function Vector2:Cross(other) end

---@return number
function Vector2:Length() end

---@return Vector2
function Vector2:Normalize() end

-------------------------------------------------------------------------------- Transform

---A 4x4 world matrix. `Transform()` is the identity, `a * b` combines two transforms.
---@class Transform
---@operator mul(Transform): Transform
---@overload fun(): Transform
Transform = {}

---@return Vector3
function Transform:GetPosition() end

---@param position Vector3
function Transform:SetPosition(position) end

---@return Vector3
function Transform:GetLocalPosition() end

---@param position Vector3
function Transform:SetLocalPosition(position) end

---Turns the matrix into a **view** matrix looking from `position` to `target`.
---For an object that should face the target, use `:Inverse()` on the result.
---@param position Vector3
---@param target Vector3
---@param up? Vector3 defaults to (0, 1, 0)
function Transform:LookAt(position, target, up) end

---@return Vector3
function Transform:GetFront() end

---@return Vector3
function Transform:GetLeft() end

---@return Vector3
function Transform:GetUp() end

---@return Vector3
function Transform:GetScale() end

---Euler rotation in radians.
---@return Vector3
function Transform:GetRotation() end

---Inverted matrix, turns world space into local space.
---@return Transform
function Transform:Inverse() end

---Local point to world space.
---@param point Vector3
---@return Vector3
function Transform:TransformPoint(point) end

---Rotates a direction, ignores translation.
---@param direction Vector3
---@return Vector3
function Transform:TransformDirection(direction) end

-------------------------------------------------------------------------------- GameObject

---@class GameObject
GameObject = {}

---@return CharacterControllerComponent?
function GameObject:GetCharacterControllerComponent() end

---@return AudioSourceComponent?
function GameObject:GetAudioSourceComponent() end

---@return NavmeshActorComponent?
function GameObject:GetNavmeshActorComponent() end

---@return RigidbodyComponent?
function GameObject:GetRigidbodyComponent() end

---@return MeshComponent?
function GameObject:GetMeshComponent() end

---@return AnimatorComponent?
function GameObject:GetAnimatorComponent() end

---@return RagdollComponent?
function GameObject:GetRagdollComponent() end

---@return ArmIKComponent?
function GameObject:GetArmIKComponent() end

---@return VehicleComponent?
function GameObject:GetVehicleComponent() end

---@return GrabbableComponent?
function GameObject:GetGrabbableComponent() end

---@return CompoundBodyComponent?
function GameObject:GetCompoundBodyComponent() end

---@return GrabberComponent?
function GameObject:GetGrabberComponent() end

---@return RopeComponent?
function GameObject:GetRopeComponent() end

---@return TerrainComponent?
function GameObject:GetTerrainComponent() end

---@return LightComponent?
function GameObject:GetLightComponent() end

---@return EffectComponent?
function GameObject:GetEffectComponent() end

---The same as GetEffectComponent (older scripts).
---@return EffectComponent?
function GameObject:GetParticleComponent() end

---The full world transform. Returns a copy, call `SetTransform` after you change it.
---@return Transform
function GameObject:GetTransform() end

---@param transform Transform
function GameObject:SetTransform(transform) end

---World position.
---@return Vector3
function GameObject:GetPosition() end

---World position.
---@param position Vector3
function GameObject:SetPosition(position) end

---Euler rotation in radians (X, then Y, then Z).
---@return Vector3
function GameObject:GetRotation() end

---Euler rotation in radians (X, then Y, then Z).
---@param rotation Vector3
function GameObject:SetRotation(rotation) end

---Euler rotation in radians (X, then Y, then Z).
---@return Vector3
function GameObject:GetLocalRotation() end

---Euler rotation in radians (X, then Y, then Z).
---@param rotation Vector3
function GameObject:SetLocalRotation(rotation) end

---Adds to the current rotation (radians).
---@param rotation Vector3
function GameObject:Rotate(rotation) end

---@return Vector3
function GameObject:GetScale() end

---@param scale Vector3
function GameObject:SetScale(scale) end

---Normalized forward direction.
---@return Vector3
function GameObject:GetFront() end

---Normalized left direction.
---@return Vector3
function GameObject:GetLeft() end

---Normalized up direction.
---@return Vector3
function GameObject:GetUp() end

---@return string
function GameObject:GetName() end

---@param name string
function GameObject:SetName(name) end

---Unique id as a number.
---@return number
function GameObject:GetId() end

---Parent object, nil for roots.
---@return GameObject?
function GameObject:GetParent() end

---Makes the object a child of parent (nil unparents). It keeps its world position and then moves with the parent.
---With keepWorldPosition = false it keeps its local transform instead. False when parent is the object or its child.
---@param parent GameObject?
---@param keepWorldPosition? boolean default true
---@return boolean
function GameObject:SetParent(parent, keepWorldPosition) end

---Makes the object a root again, keeping where it is in the world.
function GameObject:Unparent() end

---Name of the parent's bone this object follows, "" if none.
---@return string
function GameObject:GetParentBone() end

---Follow a bone of the parent's skeletal mesh, "" to stop.
---@param bone string
function GameObject:SetParentBone(bone) end

---Top of the hierarchy.
---@return GameObject
function GameObject:GetRoot() end

---@return GameObject[]
function GameObject:GetChildren() end

---Turns the object and everything under it on or off (not drawn, updated or collided with). Undone when play stops.
---@param enabled boolean
function GameObject:SetEnabled(enabled) end

---The object's own switch.
---@return boolean
function GameObject:IsEnabled() end

---The object and every parent are enabled.
---@return boolean
function GameObject:IsEnabledInHierarchy() end

---A group: a folder of the hierarchy.
---@return boolean
function GameObject:IsGroup() end

---Direct child with the name, or nil.
---@param name string
---@return GameObject?
function GameObject:FindChild(name) end

---Any descendant with the name, or nil. Searches level by level, the match closest to the object wins.
---@param name string
---@return GameObject?
function GameObject:FindChildRecursive(name) end

-------------------------------------------------------------------------------- Components

---Player style movement.
---@class CharacterControllerComponent
CharacterControllerComponent = {}

---Moves the capsule by `displacement` meters in the next physics update, sliding along walls and up steps.
---There is no built in gravity and the last call in a frame wins: call it once per frame with `velocity * dt`.
---@param displacement Vector3
function CharacterControllerComponent:Move(displacement) end

---@return boolean
function CharacterControllerComponent:IsOnGround() end

---@return boolean
function CharacterControllerComponent:HitCeiling() end

---Moves the capsule instantly, without collisions.
---@param position Vector3
function CharacterControllerComponent:Teleport(position) end

---How hard the character pushes dynamic objects it walks into.
---@param strength number
function CharacterControllerComponent:SetPushStrength(strength) end

---@param height number
function CharacterControllerComponent:SetHeight(height) end

---@return number
function CharacterControllerComponent:GetHeight() end

---How fast the capsule actually moved in the last update, in meters per second (after sliding along walls), not the requested move.
---@return Vector3
function CharacterControllerComponent:GetVelocity() end

---Off: the capsule neither collides nor is hit by rays and Move does nothing (Teleport still works), e.g. riding in a vehicle.
---@param enabled boolean
function CharacterControllerComponent:SetCollisionEnabled(enabled) end

---@return boolean
function CharacterControllerComponent:IsCollisionEnabled() end

---A wheeled vehicle simulated by PhysX: engine, automatic gearbox, suspension and tires. See Docs/Vehicles.md.
---@class VehicleComponent
VehicleComponent = {}

---The usual game controls. accelerate -1..1: forward drives (brakes first when rolling backwards), backward brakes and
---then reverses, 0 coasts and holds the vehicle below 1 m/s. steer -1 left .. 1 right, handbrake 0..1.
---@param accelerate number
---@param steer number
---@param handbrake? number
function VehicleComponent:SetInput(accelerate, steer, handbrake) end

---Direct control instead of SetInput (until SetInput is called again).
---@param throttle number 0..1
function VehicleComponent:SetThrottle(throttle) end

---Direct control instead of SetInput (until SetInput is called again).
---@param brake number 0..1
function VehicleComponent:SetBrake(brake) end

---@param steer number -1 left .. 1 right
function VehicleComponent:SetSteer(steer) end

---@param handbrake number 0..1
function VehicleComponent:SetHandbrake(handbrake) end

----1 reverse, 0 neutral, 1.. forward, or "auto". Direct control, like SetThrottle.
---@param gear integer|string
function VehicleComponent:SetGear(gear) end

---m/s along the vehicle's front, negative when reversing.
---@return number
function VehicleComponent:GetSpeed() end

---@return Vector3
function VehicleComponent:GetVelocity() end

---@return number
function VehicleComponent:GetRPM() end

----1 reverse, 0 neutral, 1.. forward (during a shift the gear it shifts into).
---@return integer
function VehicleComponent:GetGear() end

---@return integer
function VehicleComponent:GetWheelCount() end

---@param wheel integer 1-based, front axle first
---@return boolean
function VehicleComponent:IsWheelOnGround(wheel) end

---Any wheel touches the ground.
---@return boolean
function VehicleComponent:IsOnGround() end

---Moves the vehicle and stops it.
---@param transformOrPosition Transform|Vector3
---@param yawDegrees? number with a position
function VehicleComponent:Teleport(transformOrPosition, yawDegrees) end

---@param impulse Vector3
---@param position? Vector3 world point, the body's center by default
function VehicleComponent:AddImpulse(impulse, position) end

---A simulated rope. While playing either end can be tied to an object (its body, or pinned at the object) or a world
---point and let go. A newly tied end is pulled over within a few frames. Calls before the rope is built (its first
---update) are applied right after.
---@class RopeComponent
RopeComponent = {}

---Ties the start: no arguments = pinned in the world where it is; object = to it where the start is now (its body, or
---pinned at it following it); object + point = to it at that world point; point = pinned in the world there.
---@overload fun(self: RopeComponent)
---@overload fun(self: RopeComponent, point: Vector3)
---@overload fun(self: RopeComponent, object: GameObject?, point: Vector3)
---@param object GameObject
function RopeComponent:AttachStart(object) end

---Ties the end, like AttachStart.
---@overload fun(self: RopeComponent)
---@overload fun(self: RopeComponent, point: Vector3)
---@overload fun(self: RopeComponent, object: GameObject?, point: Vector3)
---@param object GameObject
function RopeComponent:AttachEnd(object) end

function RopeComponent:DetachStart() end
function RopeComponent:DetachEnd() end

---@return boolean
function RopeComponent:IsStartAttached() end
---@return boolean
function RopeComponent:IsEndAttached() end

---The object the start is tied to, nil for a world point or a loose start.
---@return GameObject?
function RopeComponent:GetStartObject() end
---@return GameObject?
function RopeComponent:GetEndObject() end

---@return Vector3
function RopeComponent:GetStartPoint() end
---@return Vector3
function RopeComponent:GetEndPoint() end

---The rope's points from start to end (Segments + 1), empty before it is built.
---@return Vector3[]
function RopeComponent:GetPoints() end

---@return boolean
function RopeComponent:IsSimulated() end

---The rope's length, m.
---@return number
function RopeComponent:GetLength() end

---Builds it again from its settings on the next frame (tied ends are set from the settings again).
function RopeComponent:Rebuild() end

---For the next build (Rebuild or play). 0 with an End Object = the distance between the ends.
---@param length number
function RopeComponent:SetLength(length) end
---@param segments integer
function RopeComponent:SetSegments(segments) end
---@return integer
function RopeComponent:GetSegments() end
---@param radius number
function RopeComponent:SetRadius(radius) end
---@return number
function RopeComponent:GetRadius() end
---@param damping number
function RopeComponent:SetDamping(damping) end

---Elasticity for the next build (Rebuild or play): the ends can be pulled apart past the length against a spring.
---@param elastic boolean
function RopeComponent:SetElastic(elastic) end
---@return boolean
function RopeComponent:IsElastic() end
---N per meter the whole rope is stretched (a 10 kg weight stretches it 98 / stiffness m).
---@param stiffness number
function RopeComponent:SetStiffness(stiffness) end
---The most it stretches, share of its length (0.3 = 30%).
---@param share number
function RopeComponent:SetMaxStretch(share) end
---0 = bounces on and on, 1 = settles without bouncing.
---@param ratio number
function RopeComponent:SetStretchDamping(ratio) end
---The length along its points now: more than GetLength() while an elastic rope is stretched.
---@return number
function RopeComponent:GetStretchedLength() end

---Color of the drawn rope, right away.
---@param color Vector3
---@param alpha? number
function RopeComponent:SetColor(color, alpha) end

---Picks up and carries objects that have a GrabbableComponent. Put it on the object you look through (the camera).
---With built-in controls on: Grab Key picks up / drops, Rotate Key + mouse turns it, the scroll wheel moves it nearer /
---further, Throw Key throws it. Max Force / Max Torque / Throw Impulse against the body's mass decide how it handles.
---@class GrabberComponent
GrabberComponent = {}

---The grabbable object under the crosshair within Reach, or nil.
---@return GameObject?
function GrabberComponent:GetAimedObject() end

---True when Grab(object) would pick it up: a Grabbable with a simulated body no heavier than Max Mass.
---@param object GameObject
---@return boolean
function GrabberComponent:CanGrab(object) end

---The heaviest body it picks up, kg.
---@return number
function GrabberComponent:GetMaxMass() end

---True when Grab(object) would drag it: a grabbable body heavier than Max Mass with Allow Drag on.
---@param object GameObject
---@return boolean
function GrabberComponent:CanDrag(object) end

---Holding something too heavy to lift, by the grabbed point (a spring).
---@return boolean
function GrabberComponent:IsDragging() end

---Dragging: the spring's pull / Drag Break Force (it lets go past 1), else 0.
---@return number
function GrabberComponent:GetStrain() end

---Seconds since a drag last let go because it was too heavy.
---@return number
function GrabberComponent:GetTimeSinceDragBreak() end

---Walking speed multiplier: 1 empty handed, towards Lift Speed carrying Max Mass, Drag Speed dragging.
---@return number
function GrabberComponent:GetMoveSpeedFactor() end

---Picks up the aimed object, or the given object wherever it is. False without a GrabbableComponent, for bodies that
---aren't simulated or are over Max Mass.
---@param object? GameObject
---@return boolean
function GrabberComponent:Grab(object) end

function GrabberComponent:Release() end

---Releases it along the view: speed = Throw Impulse / mass, at most Max Throw Speed.
function GrabberComponent:Throw() end

---Turns the held object: yaw around the vertical, pitch around the grabber's right axis.
---@param yawDegrees number
---@param pitchDegrees number
function GrabberComponent:Rotate(yawDegrees, pitchDegrees) end

---@return boolean
function GrabberComponent:IsHolding() end

---@return GameObject?
function GrabberComponent:GetHeldObject() end

---True while the Rotate Key turns the held object.
---@return boolean
function GrabberComponent:IsRotating() end

---Meters from the grabber to the held object's center of mass.
---@return number
function GrabberComponent:GetHoldDistance() end

---Kept between the grabber's Hold Distance min and max.
---@param distance number
function GrabberComponent:SetHoldDistance(distance) end

---The point the held object is pulled to.
---@return Vector3
function GrabberComponent:GetHoldPoint() end

---Off: only scripts pick things up and move them.
---@param enabled boolean
function GrabberComponent:SetBuiltInControls(enabled) end

---@return boolean
function GrabberComponent:GetBuiltInControls() end

---Marks a simulated body as something a GrabberComponent can carry. Its mass decides how it handles.
---One simulated body made of the object's mesh and every colliding mesh below it.
---@class CompoundBodyComponent
CompoundBodyComponent = {}

---kg, 0 in edit mode.
---@return number
function CompoundBodyComponent:GetMass() end

---@return integer
function CompoundBodyComponent:GetPartCount() end

---@return Vector3
function CompoundBodyComponent:GetVelocity() end

---@param velocity Vector3
function CompoundBodyComponent:SetVelocity(velocity) end

---@return Vector3
function CompoundBodyComponent:GetAngularVelocity() end

---@param impulse Vector3
function CompoundBodyComponent:AddImpulse(impulse) end

---@param impulse Vector3
---@param position Vector3
function CompoundBodyComponent:AddImpulseAtPosition(impulse, position) end

---@class GrabbableComponent
GrabbableComponent = {}

---@return boolean
function GrabbableComponent:IsHeld() end

---The object of the grabber holding it.
---@return GameObject?
function GrabbableComponent:GetHolder() end

---@return number kg
function GrabbableComponent:GetMass() end


---@class AudioSourceComponent
AudioSourceComponent = {}

---Plays the clip assigned in the editor.
function AudioSourceComponent:Play() end

---Same as `Play`.
function AudioSourceComponent:PlayAudio() end

function AudioSourceComponent:Stop() end

---@return boolean
function AudioSourceComponent:IsPlaying() end

---@param volume number 0 to 1
function AudioSourceComponent:SetVolume(volume) end

---@return number
function AudioSourceComponent:GetVolume() end

---Playback rate: 1 = as recorded, 2 = an octave up and twice as fast (0.05..8). Can change every frame while playing.
---@param pitch number
function AudioSourceComponent:SetPitch(pitch) end

---@return number
function AudioSourceComponent:GetPitch() end

---@param looping boolean
function AudioSourceComponent:SetLooping(looping) end

---Skeletal animation. Clips are named by their file name, with or without `.anim`.
---@class AnimatorComponent
AnimatorComponent = {}

---Switch to the clip immediately. Safe to call every frame with the clip that is already playing,
---a one shot that has finished starts again.
---@param clip string
---@param restart? boolean start over even if the clip is still running
---@return boolean found false if the clip doesn't exist
function AnimatorComponent:Play(clip, restart) end

---Blend from the current clip to the new one.
---@param clip string
---@param seconds number
---@param restart? boolean start over even if the clip is still running
---@return boolean found
function AnimatorComponent:CrossFade(clip, seconds, restart) end

---Play the current clip again from the start.
function AnimatorComponent:Restart() end

---Stops and keeps the current pose.
function AnimatorComponent:Stop() end

---@return boolean
function AnimatorComponent:IsPlaying() end

---true when a clip that doesn't loop reached its end.
---@return boolean
function AnimatorComponent:IsFinished() end

---true when a clip that doesn't loop reached its end.
---@return boolean
function AnimatorComponent:IsLayerClipFinished() end

---Name of the playing clip, "" if none.
---@return string
function AnimatorComponent:GetCurrentAnimation() end

---Multiplier on the speed stored in each clip.
---@param speed number 1 is normal speed
function AnimatorComponent:SetSpeed(speed) end

---@return number
function AnimatorComponent:GetSpeed() end

---Override looping for the current playback, the next Play uses the clip's setting again.
---@param looping boolean
function AnimatorComponent:SetLooping(looping) end

---@return boolean
function AnimatorComponent:IsLooping() end

---@param seconds number
function AnimatorComponent:SetTime(seconds) end

---@return number
function AnimatorComponent:GetTime() end

---@return number
function AnimatorComponent:GetDuration() end

---Adds a clip to a blend space at a position, creating the blend space if needed. Give y for a 2D blend space.
---Adding the same clip again moves it.
---@param blendSpace string
---@param clip string
---@param x number
---@param y? number
---@return boolean ok
function AnimatorComponent:AddToBlendSpace(blendSpace, clip, x, y) end

---The value the blend space's clips are blended by.
---@param blendSpace string
---@param x number
---@param y? number
---@return boolean found
function AnimatorComponent:SetBlendSpaceValue(blendSpace, x, y) end

---2D blend spaces: "directional" (default, direction and speed) or "cartesian" (two independent values).
---@param blendSpace string
---@param mode "directional"|"cartesian"
---@return boolean ok
function AnimatorComponent:SetBlendSpaceMode(blendSpace, mode) end

---Plays the blend space on the base layer, cross fading from what was playing. Safe to call every frame.
---@param blendSpace string
---@param fadeSeconds? number
---@return boolean found
function AnimatorComponent:PlayBlendSpace(blendSpace, fadeSeconds) end

---Flinch: bends the bone closest to a world position (and a few parents) along the force, then springs back.
---The force's length is about how fast the point is knocked (m/s), e.g. bullet direction * 2.
---@param position Vector3
---@param force Vector3
function AnimatorComponent:AddHitReaction(position, force) end

---@class AnimatorLayerOptions
---@field weight? number 0 to 1, default 1
---@field fade? number seconds to fade in, or to cross fade to a new clip
---@field additive? boolean add the difference from the first frame instead of replacing the pose
---@field reference? string clip whose first frame is the zero pose of an additive layer
---@field mask? string only this bone and the nodes below it
---@field speed? number playback speed, 0 holds the pose
---@field time? number normalized time to start at, 0 to 1
---@field restart? boolean start the clip over even if the layer already plays it

---Plays a clip or blend space on a layer above the base animation. Calling it again with the same clip only
---changes the options.
---@param layer string
---@param clipOrBlendSpace string
---@param options? AnimatorLayerOptions
---@return boolean found
function AnimatorComponent:PlayLayer(layer, clipOrBlendSpace, options) end

---Fades the layer out and removes it.
---@param layer string
---@param fadeSeconds? number
function AnimatorComponent:StopLayer(layer, fadeSeconds) end

---true while the layer plays and isn't fading out.
---@param layer string
---@return boolean
function AnimatorComponent:HasLayer(layer) end

---@param layer string
---@param weight number 0 to 1
---@param fadeSeconds? number
function AnimatorComponent:SetLayerWeight(layer, weight, fadeSeconds) end

---@param layer string
---@return number
function AnimatorComponent:GetLayerWeight(layer) end

---@param layer string
---@param speed number 0 holds the pose
function AnimatorComponent:SetLayerSpeed(layer, speed) end

---Normalized time of the layer, 0 is the clip's start and 1 its end.
---@param layer string
---@param t number
function AnimatorComponent:SetLayerTime(layer, t) end

---@param layer string
---@return number
function AnimatorComponent:GetLayerTime(layer) end

---@class RigidbodyComponent
RigidbodyComponent = {}

---Continuous force, call it every frame.
---@param force Vector3
function RigidbodyComponent:AddForce(force) end

---Instant push.
---@param impulse Vector3
function RigidbodyComponent:AddImpulse(impulse) end

---Rendering and the physics body (physics actors live on the mesh component).
---@class MeshComponent
MeshComponent = {}

---@return boolean
function MeshComponent:IsDynamic() end

---@return boolean
function MeshComponent:IsKinematic() end

---A kinematic body is moved by code and not by forces.
---@param kinematic boolean
function MeshComponent:SetKinematic(kinematic) end

---Continuous force, call it every frame.
---@param force Vector3
function MeshComponent:AddForce(force) end

---Instant push, e.g. an explosion or a kick.
---@param impulse Vector3
function MeshComponent:AddImpulse(impulse) end

---Push at a world position, this also makes the body spin.
---@param impulse Vector3
---@param position Vector3
function MeshComponent:AddImpulseAtPosition(impulse, position) end

---Instant spin.
---@param impulse Vector3
function MeshComponent:AddTorqueImpulse(impulse) end

---@param velocity Vector3
function MeshComponent:SetVelocity(velocity) end

---A simulated body's physics velocity, otherwise how fast the object moved during the last frame
---(static, kinematic, trigger and No Collision meshes moved by scripts, animation or navigation).
---@return Vector3
function MeshComponent:GetVelocity() end

---@param velocity Vector3
function MeshComponent:SetAngularVelocity(velocity) end

---@return Vector3
function MeshComponent:GetAngularVelocity() end

---Mass in kg.
---@return number
function MeshComponent:GetMass() end

---Mass in kg.
---@param mass number
function MeshComponent:SetMass(mass) end

---@param enabled boolean
function MeshComponent:SetGravityEnabled(enabled) end

---@param damping number
function MeshComponent:SetLinearDamping(damping) end

---@param damping number
function MeshComponent:SetAngularDamping(damping) end

---Wakes a sleeping body, e.g. after its support was removed.
function MeshComponent:WakeUp() end

---@return boolean
function MeshComponent:IsVisible() end

---@param visible boolean
function MeshComponent:SetVisible(visible) end

---Replaces every material slot, e.g. `"Red.material"`.
---@param material string
function MeshComponent:SetMaterial(material) end

---A value of the material's HLSL shader (`cbuffer Material` parameter) for this object only: it draws with its own
---copy of its materials from the first call. slot = 1.. one material slot, nil = every slot.
---@param name string
---@param value number|Vector3|number[]|table
---@param slot? integer
function MeshComponent:SetShaderValue(name, value, slot) end

---A texture file (e.g. `"Noise.png"`) in one of the shader's texture slots for this object only, nil clears it.
---@param name string
---@param texture string?
---@param slot? integer
function MeshComponent:SetShaderTexture(name, texture, slot) end

---The shader value the object draws with: number (float), Vector3 (float2/float3), table {x, y, z, w} (float4), nil if unknown.
---@param name string
---@param slot? integer
---@return number|Vector3|table|nil
function MeshComponent:GetShaderValue(name, slot) end

---The material the object draws with in a slot (1 = first): the asset, or its own copy after SetShaderValue.
---@param slot? integer
---@return Material?
function MeshComponent:GetMaterial(slot) end

---@return integer
function MeshComponent:GetMaterialCount() end

---World transform of a bone in the current pose, nil when the model has no bone with that name.
---@param bone string
---@return Transform?
function MeshComponent:GetBoneTransform(bone) end

---Extra local transform applied on top of the animated bone.
---@param bone string
---@param offset Transform
function MeshComponent:SetBoneOffset(bone, offset) end

---@param bone string
function MeshComponent:ResetBoneOffset(bone) end

function MeshComponent:ResetBoneOffsets() end

---A material asset (GetMaterial) or one object's own copy (MeshComponent:GetMaterial after SetShaderValue).
---Changes to an asset show on every object using it and are undone when the game stops.
---@class Material
Material = {}

---@return string
function Material:GetName() end

---File name of the material's HLSL shader, "" without one.
---@return string
function Material:GetShaderName() end

---True for an object's own copy.
---@return boolean
function Material:IsInstance() end

---@param name string
---@param value number|Vector3|number[]|table
function Material:SetShaderValue(name, value) end

---@param name string
---@return number|Vector3|table|nil
function Material:GetShaderValue(name) end

---@param name string
---@param texture string?
function Material:SetShaderTexture(name, texture) end

---@class LightComponent
LightComponent = {}

---@param r integer 0 to 255
---@param g integer 0 to 255
---@param b integer 0 to 255
function LightComponent:SetColor(r, g, b) end

---Brightness of point and spot lights, higher reaches further (range is about `sqrt(attenuation * 200)`).
---@param attenuation number
function LightComponent:SetAttenuation(attenuation) end

---@return number
function LightComponent:GetAttenuation() end

---@param enabled boolean
function LightComponent:SetEnabled(enabled) end

---@return boolean
function LightComponent:IsEnabled() end

---Spot lights: cone half angles in degrees. `outer` is clamped to 1..89, `inner` to 0..`outer`.
---@param innerDegrees number
---@param outerDegrees number
function LightComponent:SetConeAngles(innerDegrees, outerDegrees) end

---@return number degrees
function LightComponent:GetInnerConeAngle() end

---@return number degrees
function LightComponent:GetOuterConeAngle() end

---@param castShadows boolean
function LightComponent:SetCastShadows(castShadows) end

---@return boolean
function LightComponent:GetCastShadows() end

---A particle effect file (.vfx) playing on the object. Parameters set from scripts go back to the editor's when the game stops.
---@class EffectComponent
EffectComponent = {}

---Starts every emitter (restarts their loops, bursts fire again).
function EffectComponent:Play() end

---Stops spawning, particles already out finish their life.
function EffectComponent:Stop() end

---Removes every particle.
function EffectComponent:Clear() end

---Clear + Play.
function EffectComponent:Restart() end

---Spawns particles in every emitter now, playing or not.
---@param count integer
function EffectComponent:Emit(count) end

---@return boolean
function EffectComponent:IsPlaying() end

---Playing or still has particles out.
---@return boolean
function EffectComponent:IsAlive() end

---@return integer
function EffectComponent:GetParticleCount() end

---Sets one of the effect's parameters to a number (all four components).
---@param name string
---@param value number
function EffectComponent:SetFloat(name, value) end

---@param name string
---@return number
function EffectComponent:GetFloat(name) end

---Sets a parameter to a vector (w = 0).
---@param name string
---@param value Vector3
function EffectComponent:SetVector(name, value) end

---Sets a parameter to a linear color (above 1 glows).
---@param name string
---@param r number
---@param g number
---@param b number
---@param a? number
function EffectComponent:SetColor(name, r, g, b, a) end

---Turns one emitter of the effect on or off.
---@param name string
---@param enabled boolean
function EffectComponent:SetEmitterEnabled(name, enabled) end

---Plays another effect file (e.g. "Torch.vfx").
---@param file string
function EffectComponent:SetEffect(file) end

---@return string
function EffectComponent:GetEffect() end

---AI movement on the navmesh.
---@class NavmeshActorComponent
NavmeshActorComponent = {}

---Walk to a position.
---@param position Vector3
function NavmeshActorComponent:SetTarget(position) end

---@return boolean
function NavmeshActorComponent:HasTarget() end

function NavmeshActorComponent:Stop() end

---@param speed number
function NavmeshActorComponent:SetMaxSpeed(speed) end

---@return number
function NavmeshActorComponent:GetMaxSpeed() end

---@return Vector3
function NavmeshActorComponent:GetVelocity() end

---Remaining distance.
---@return number
function NavmeshActorComponent:GetDistanceToTarget() end

---Face a point instead of the walking direction.
---@param position Vector3
function NavmeshActorComponent:SetLookTarget(position) end

function NavmeshActorComponent:ClearLookTarget() end

---A disabled actor leaves the crowd and stops moving the object.
---@param enabled boolean
function NavmeshActorComponent:SetEnabled(enabled) end

---@return boolean
function NavmeshActorComponent:IsEnabled() end

---How fast the actor turns to its look target or walking direction (share of the remaining angle per second, default 2). Put back when the game stops.
---@param rate number
function NavmeshActorComponent:SetTurnRate(rate) end

---@return number
function NavmeshActorComponent:GetTurnRate() end

---Hitbox capsules that follow the animation, and the ragdoll they turn into.
---@class RagdollComponent
RagdollComponent = {}

---Starts the ragdoll. The impulse pushes the body closest to position.
---@param impulse? Vector3
---@param position? Vector3
function RagdollComponent:Activate(impulse, position) end

---@return boolean
function RagdollComponent:IsActive() end

---Pushes the body closest to position, only while active.
---@param impulse Vector3
---@param position Vector3
function RagdollComponent:AddImpulse(impulse, position) end

---Name of the listed bone whose capsule is closest to a point, "" without bodies.
---@param position Vector3
---@return string
function RagdollComponent:GetClosestBone(position) end

---The terrain: ground height, paint layers (numbered from 1) and holes, in world space.
---@class TerrainComponent
TerrainComponent = {}

---Height of the ground under the position (its x and z), nil off the terrain or over a hole.
---@param position Vector3
---@return number?
function TerrainComponent:GetHeight(position) end

---The ground's normal under the position.
---@param position Vector3
---@return Vector3
function TerrainComponent:GetNormal(position) end

---The most painted layer under the position: its number (from 1) and name, nil off the terrain.
---@param position Vector3
---@return integer? layer
---@return string? name
function TerrainComponent:GetLayer(position) end

---0..1, how much of the layer (from 1) is painted under the position.
---@param position Vector3
---@param layer integer
---@return number
function TerrainComponent:GetLayerWeight(position, layer) end

---The layer's (from 1) material name.
---@param layer integer
---@return string
function TerrainComponent:GetLayerName(layer) end

---@return integer
function TerrainComponent:GetLayerCount() end

---True over a hole.
---@param position Vector3
---@return boolean
function TerrainComponent:IsHole(position) end

---Where the ray meets the ground, nil when it doesn't. Goes through holes, doesn't need physics.
---@param origin Vector3
---@param direction Vector3
---@param maxDistance number?
---@return Vector3?
function TerrainComponent:Raycast(origin, direction, maxDistance) end

---Length of a side in meters.
---@return number
function TerrainComponent:GetSize() end

---Two bone arm IK: hands reach targets on top of the animation. Arms are found by their name in the component.
---@class ArmIKComponent
ArmIKComponent = {}

---The hand reaches a world position and keeps its animated rotation, until ClearTarget.
---@param arm string
---@param position Vector3
---@return boolean
function ArmIKComponent:SetTarget(arm, position) end

---The hand reaches a world transform, turned like it if Match Rotation is on.
---@param arm string
---@param transform Transform
---@return boolean
function ArmIKComponent:SetTargetTransform(arm, transform) end

---Back to the bone target from the editor (none = the animation).
---@param arm string
---@return boolean
function ArmIKComponent:ClearTarget(arm) end

---Another bone of the model as the target, offset is the hand's transform in that bone's space.
---@param arm string
---@param bone string
---@param offset? Transform
---@return boolean
function ArmIKComponent:SetTargetBone(arm, bone, offset) end

---0 = animation, 1 = on the target, fades over fadeSeconds.
---@param arm string
---@param weight number
---@param fadeSeconds? number
---@return boolean
function ArmIKComponent:SetWeight(arm, weight, fadeSeconds) end

---@param arm string
---@return number
function ArmIKComponent:GetWeight(arm) end

---The elbow bends toward a world position instead of the animation's side.
---@param arm string
---@param position Vector3
---@return boolean
function ArmIKComponent:SetPole(arm, position) end

---@param arm string
---@return boolean
function ArmIKComponent:ClearPole(arm) end

-------------------------------------------------------------------------------- Physics results

---@class RaycastHit
---@field hasHit boolean
---@field position Vector3
---@field normal Vector3
---@field distance number
---@field gameObject GameObject? nil when the hit actor has no object

-------------------------------------------------------------------------------- Input / Navigation

---@class InputManager
local InputManager = {}

---true on the frame the key went down.
---@param key KeyName
---@return boolean
function InputManager:GetKeyPressed(key) end

---true on the frame the key went up.
---@param key KeyName
---@return boolean
function InputManager:GetKeyReleased(key) end

---true while the key is down.
---@param key KeyName
---@return boolean
function InputManager:GetKeyHeld(key) end

---Mouse movement since the last frame.
---@return Vector2
function InputManager:GetMouseMovement() end

---Mouse cursor in pixels of the game's view (same pixels as WorldToScreen and the Draw functions).
---@return Vector2
function InputManager:GetMousePosition() end

---Mouse wheel notches turned during the last frame, positive away from the user.
---@return number
function InputManager:GetMouseWheel() end

---@class NavigationManager
local NavigationManager = {}

---A random reachable point, handy for wandering.
---@param center Vector3
---@param radius number
---@return Vector3
function NavigationManager:GetRandomPointInRadius(center, radius) end

---Snaps a point onto the navmesh.
---@param point Vector3
---@return Vector3
function NavigationManager:GetClosestPoint(point) end

---@param point Vector3
---@param tolerance number
---@return boolean
function NavigationManager:IsPointOnNavMesh(point, tolerance) end

---Walking distance along the navmesh between two points, -1 when one can't be reached from the other.
---@param from Vector3
---@param to Vector3
---@return number
function NavigationManager:GetPathLength(from, to) end

---Whether a navmesh was built for the scene.
---@return boolean
function NavigationManager:HasNavMesh() end

-------------------------------------------------------------------------------- Globals

---The game object this script is attached to.
---@type GameObject
This = nil

---@type InputManager
Input = nil

---@type NavigationManager
Navigation = nil

-------------------------------------------------------------------------------- Objects

---First object with the exact name.
---@param name string
---@return GameObject?
function GetGameObjectWithName(name) end

---The object a GrabberComponent is carrying, nil when nothing is.
---@return GameObject?
function GetHeldObject() end

---The lowest walking speed multiplier of every active GrabberComponent (carrying or dragging something heavy): multiply
---the player's speed with it.
---@return number
function GetCarrySpeedFactor() end

---True while the carried object's Rotate Key turns it (stop mouse look meanwhile).
---@return boolean
function IsRotatingHeldObject() end

---The material asset with that file name ("Water.material"), shared by every object using it. Shader values set on it
---are undone when the game stops.
---@param name string
---@return Material?
function GetMaterial(name) end

---Every object whose name starts with `prefix`.
---@param prefix string
---@return GameObject[]
function FindGameObjectsWithPrefix(prefix) end

---Creates an empty object. It is removed when the simulation stops.
---@param name string
---@return GameObject
function CreateObject(name) end

---Adds "Mesh" (a default cube), "Light", "Rigidbody" (makes an existing Mesh dynamic) or "Rope" (tied to the object,
---laid out along its down axis, simulated from the next frame).
---@param object GameObject
---@param name ComponentName
function AddComponentToGameObject(object, name) end

---Spawns the prefab `Prefabs/<name>.prefab` and starts its scripts.
---@param name string
---@return GameObject?
function SpawnPrefab(name) end

---Spawns a prefab at `position`, rotated `yaw` radians around Y. Use this for physics objects.
---@param name string
---@param position Vector3
---@param yaw? number radians
---@return GameObject?
function SpawnPrefabAt(name, position, yaw) end

---Destroys the object and its children at the end of the frame.
---@param object GameObject
function Destroy(object) end

---false once the object was destroyed or deactivated.
---@param object GameObject?
---@return boolean
function IsAlive(object) end

-------------------------------------------------------------------------------- Messages and globals

---Calls `OnMessage(name, value, sender)` on every script of `target`, `sender` is your `This`.
---value can be anything (each script gets a copy), left out it arrives as 0. Several values go in a table.
---Returns what OnMessage returned (number, boolean, string, table, Vector3, GameObject, component...), copied into
---this script. Number answers of several scripts add up, otherwise the first non-number answer wins.
---0 if the target is dead or nobody answered.
---@param target GameObject? nothing happens when nil or dead
---@param name string
---@param value? any
---@return any
function SendMessage(target, name, value) end

---Number shared by every script. Cleared when the simulation starts or restarts.
---@param name string
---@param value number
function SetGlobal(name, value) end

---Unknown names read as 0.
---@param name string
---@return number
function GetGlobal(name) end

---@param name string
---@param delta number
---@return number newValue
function AddGlobal(name, delta) end

---@param name string
---@param value string
function SetGlobalString(name, value) end

---Unknown names read as "".
---@param name string
---@return string
function GetGlobalString(name) end

-------------------------------------------------------------------------------- Physics

---First hit along the ray. Only hits physics objects while the simulation runs.
---@param origin Vector3
---@param direction Vector3 normalized
---@param maxDistance number
---@return RaycastHit
function Raycast(origin, direction, maxDistance) end

---Like `Raycast`, but ignores `object` and its hierarchy.
---@param origin Vector3
---@param direction Vector3 normalized
---@param maxDistance number
---@param object GameObject
---@return RaycastHit
function RaycastIgnore(origin, direction, maxDistance, object) end

---Ray cast against static geometry only (level meshes, brushes, terrain, painted detail collision): dynamic bodies,
---vehicles and characters are ignored. Chase cameras use it so loose objects don't pull the camera in.
---@param origin Vector3
---@param direction Vector3 normalized
---@param maxDistance number
---@return RaycastHit
function RaycastStatic(origin, direction, maxDistance) end

---Height of the highest terrain under the point, nil when no terrain is under it.
---@param position Vector3
---@return number?
function GetTerrainHeight(position) end

---Every physics object touching the sphere.
---@param center Vector3
---@param radius number
---@return GameObject[]
function OverlapSphere(center, radius) end

---Connects two objects with physics bodies. `objectA` can be nil to attach `objectB` to the world.
---@param type JointType
---@param objectA GameObject?
---@param objectB GameObject
---@param anchor Vector3
---@param axis Vector3
---@return boolean
function CreateJoint(type, objectA, objectB, anchor, axis) end

---A hinge with angle limits, e.g. a door.
---@param objectA GameObject?
---@param objectB GameObject
---@param anchor Vector3
---@param axis Vector3
---@param lowerDegrees number
---@param upperDegrees number
---@return boolean
function CreateHingeJoint(objectA, objectB, anchor, axis, lowerDegrees, upperDegrees) end

---Fells the generated tree (painted on a terrain or on a Mesh component) the ray hits at the hit point, or cuts a fallen
---piece in two there. False when nothing cuttable is hit or a piece would be shorter than MinPieceLength.
---@param origin Vector3
---@param direction Vector3
---@param maxDistance number? Default 3
---@param ignore GameObject? Ignored with its hierarchy (the player)
---@return boolean
function CutTree(origin, direction, maxDistance, ignore) end

---Whether CutTree would cut something (prompts). The second result says why not when the ray hits a tree that can't
---be cut there ("A stump can't be cut", "Too short to cut", "Too close to the end to cut", "Too close to the ground to
---cut", "Too close to the top to cut"), nil when it can or nothing cuttable is aimed at.
---@param origin Vector3
---@param direction Vector3
---@param maxDistance number? Default 3
---@param ignore GameObject?
---@return boolean canCut
---@return string? reason
function CanCutTree(origin, direction, maxDistance, ignore) end

---Whether the object is a piece of a cut tree (log, branch or stump).
---@param object GameObject
---@return boolean
function IsTreePiece(object) end

---@class TreeCutSettings
---@field WoodDensity number? kg per cubic meter (700)
---@field BranchStrength number? A branch joint breaks at this many times the branch's weight (18)
---@field BranchStiffness number? Hz the branches spring back at (1.4)
---@field BranchDamping number? Of critical damping (0.25)
---@field BranchSwing number? Degrees a branch bends before its joint stops it (35)
---@field MinBranchRadius number? Meters, thinner main branches stay part of the trunk (0.025)
---@field TopBranchCull number? Felling drops main branches thinner than this share of the thickest one and the trunk above them (0.35, 0 = keep all)
---@field MinPieceLength number? Meters, shorter pieces aren't cut off (0.3)
---@field CutGap number? Meters a cut leaves between the two pieces, so cuts show (0.04)
---@field FellPush number? m/s the top of a felled tree is pushed along the cut direction (0.8)
---@field MaxAimDistance number? Meters a hit may be off the bark (0.4)
---@field BranchFadeDelay number? Seconds a cut off branch lies there before it fades (8)
---@field BranchFadeTime number? Seconds it fades over, then it is removed (2)
---@field RollingResistance number? Torque against a log rolling, share of its weight at its radius (0.4)

---Changes how trees break and fall for the rest of the session (trees cut afterwards).
---@param settings TreeCutSettings
function SetTreeCutSettings(settings) end

-------------------------------------------------------------------------------- Drawing and HUD

---Debug line in 3D.
---@param from Vector3
---@param to Vector3
function DrawLine(from, to) end

---Debug line in 3D, colors 0 to 1.
---@param from Vector3
---@param to Vector3
---@param r number
---@param g number
---@param b number
function DrawLineColor(from, to, r, g, b) end

---White text for this frame, pixels from the top left.
---@param text string
---@param x number
---@param y number
---@overload fun(text: string, position: Vector2)
function DrawText(text, x, y) end

---Colored and scaled text. Scales snap to the closest prebaked font size (12 to 64 px, default 16).
---@param text string
---@param x number
---@param y number
---@param r number
---@param g number
---@param b number
---@param a number
---@param scale number
function DrawTextEx(text, x, y, r, g, b, a, scale) end

---Width in pixels.
---@param text string
---@param scale number
---@return number
function GetTextWidth(text, scale) end

---Filled rectangle, colors 0 to 1.
---@param x number
---@param y number
---@param w number
---@param h number
---@param r number
---@param g number
---@param b number
---@param a number
function DrawRect(x, y, w, h, r, g, b, a) end

---@param x number
---@param y number
---@param w number
---@param h number
---@param r number
---@param g number
---@param b number
---@param a number
---@param thickness number
function DrawRectOutline(x, y, w, h, r, g, b, a, thickness) end

---Viewport size.
---@return Vector2
function GetScreenSize() end

---Screen position in x, y. z is 1 when on screen, 0.5 when off screen and 0 when behind the camera.
---@param position Vector3
---@return Vector3
function WorldToScreen(position) end

---Field of view, 10 to 150. Reset to 90 when the game restarts.
---@param degrees number
function SetCameraFov(degrees) end

---Camera ray through a pixel of the game's view: the camera position and a unit direction.
---Use it with Raycast to find what is under the mouse.
---@param x number
---@param y number
---@return Vector3 origin
---@return Vector3 direction
function ScreenPointToRay(x, y) end

---Horizontal debug circle in 3D (e.g. a selection ring), colors 0 to 1.
---@param center Vector3
---@param radius number
---@param r number
---@param g number
---@param b number
function DrawCircle(center, radius, r, g, b) end

---Matrix from a position and an euler rotation in radians.
---@param position Vector3
---@param rotation Vector3
---@return Transform
function MakeTransform(position, rotation) end

-------------------------------------------------------------------------------- Mathf and Util

---Game math helpers. Angles are radians. Functions taking `number|Vector3` work with both.
---@class Mathf
---@field PI number
---@field TAU number 2 pi
---@field Deg2Rad number
---@field Rad2Deg number
---@field Epsilon number
---@field Infinity number
---@field Ease MathfEase
Mathf = {}

---@param v number
---@param min number
---@param max number
---@return number
function Mathf.Clamp(v, min, max) end
---@param v number
---@return number
function Mathf.Clamp01(v) end
---@param v number
---@return integer -1, 0 or 1
function Mathf.Sign(v) end
---@param v number
---@param decimals? integer
---@return number
function Mathf.Round(v, decimals) end
---Nearest multiple of step.
---@param v number
---@param step number
---@return number
function Mathf.Snap(v, step) end
---@param a number
---@param b number
---@param epsilon? number default 0.00001
---@return boolean
function Mathf.Approximately(a, b, epsilon) end
---Blend from a to b, t is clamped to 0..1.
---@generic T: number|Vector3
---@param a T
---@param b T
---@param t number
---@return T
function Mathf.Lerp(a, b, t) end
---@generic T: number|Vector3
---@param a T
---@param b T
---@param t number
---@return T
function Mathf.LerpUnclamped(a, b, t) end
---Where v is between a and b, 0..1.
---@param a number
---@param b number
---@param v number
---@return number
function Mathf.InverseLerp(a, b, v) end
---@param v number
---@param inMin number
---@param inMax number
---@param outMin number
---@param outMax number
---@return number
function Mathf.Remap(v, inMin, inMax, outMin, outMax) end
---@param v number
---@param inMin number
---@param inMax number
---@param outMin number
---@param outMax number
---@return number
function Mathf.RemapClamped(v, inMin, inMax, outMin, outMax) end
---@param t number
---@param length number
---@return number
function Mathf.Repeat(t, length) end
---@param t number
---@param length number
---@return number
function Mathf.PingPong(t, length) end
---@param a number
---@param b number
---@param t number
---@return number
function Mathf.SmoothStep(a, b, t) end
---@param a number
---@param b number
---@param t number
---@return number
function Mathf.SmootherStep(a, b, t) end
---Step toward the target by at most maxDelta, never overshoots.
---@generic T: number|Vector3
---@param current T
---@param target T
---@param maxDelta number
---@return T
function Mathf.MoveTowards(current, target, maxDelta) end
---Frame rate independent smoothing, higher sharpness is faster.
---@generic T: number|Vector3
---@param current T
---@param target T
---@param sharpness number
---@param dt number
---@return T
function Mathf.Damp(current, target, sharpness, dt) end
---Spring-like follow. Returns the value and the velocity to pass in next frame.
---@generic T: number|Vector3
---@param current T
---@param target T
---@param velocity T|nil
---@param smoothTime number
---@param dt number
---@param maxSpeed? number
---@return T value
---@return T velocity
function Mathf.SmoothDamp(current, target, velocity, smoothTime, dt, maxSpeed) end
---@param a number
---@return number angle in -pi..pi
function Mathf.WrapAngle(a) end
---Shortest signed turn from a to b.
---@param a number
---@param b number
---@return number
function Mathf.DeltaAngle(a, b) end
---@param a number
---@param b number
---@param t number
---@return number
function Mathf.LerpAngle(a, b, t) end
---@param current number
---@param target number
---@param maxDelta number
---@return number
function Mathf.MoveTowardsAngle(current, target, maxDelta) end
---@param current number
---@param target number
---@param sharpness number
---@param dt number
---@return number
function Mathf.DampAngle(current, target, sharpness, dt) end
---Facing direction of a yaw, like MakeTransform(position, Vector3(0, yaw, 0)).
---@param yaw number
---@return Vector3
function Mathf.YawToDirection(yaw) end
---@param direction Vector3
---@return number yaw
function Mathf.DirectionToYaw(direction) end
---@param v Vector3
---@param angle number
---@return Vector3
function Mathf.RotateY(v, angle) end
---@param v Vector3
---@param maxLength number
---@return Vector3
function Mathf.ClampMagnitude(v, maxLength) end
---Unit vector from one point to another.
---@param from Vector3
---@param to Vector3
---@return Vector3
function Mathf.Direction(from, to) end
---@param v Vector3
---@return Vector3 v with y = 0
function Mathf.Flatten(v) end
---@param a Vector3
---@param b Vector3
---@return number
function Mathf.DistanceXZ(a, b) end
---@param a Vector3
---@param b Vector3
---@return number radians, 0..pi
function Mathf.Angle(a, b) end
---@param v Vector3
---@param normal Vector3
---@return Vector3
function Mathf.Reflect(v, normal) end
---@param v Vector3
---@param onNormal Vector3
---@return Vector3
function Mathf.Project(v, onNormal) end
---@param v Vector3
---@param planeNormal Vector3
---@return Vector3
function Mathf.ProjectOnPlane(v, planeNormal) end
---@param min number
---@param max number
---@return number
function Mathf.RandomRange(min, max) end
---Both ends included.
---@param min integer
---@param max integer
---@return integer
function Mathf.RandomInt(min, max) end
---@param probability number 0..1
---@return boolean
function Mathf.RandomChance(probability) end
---@return integer -1 or 1
function Mathf.RandomSign() end
---@generic T
---@param list T[]
---@return T|nil
function Mathf.RandomElement(list) end
---@param weights number[]
---@return integer index
function Mathf.RandomWeighted(weights) end
---@return Vector3
function Mathf.RandomOnUnitSphere() end
---@return Vector3
function Mathf.RandomInsideUnitSphere() end
---Point on the ground plane (y = 0).
---@param radius? number default 1
---@return Vector3
function Mathf.RandomInsideCircle(radius) end
---@generic T
---@param list T[]
---@return T[] the same list, shuffled
function Mathf.Shuffle(list) end

---Easing curves, t from 0 to 1.
---@class MathfEase
---@field Linear fun(t: number): number
---@field InQuad fun(t: number): number
---@field OutQuad fun(t: number): number
---@field InOutQuad fun(t: number): number
---@field InCubic fun(t: number): number
---@field OutCubic fun(t: number): number
---@field InOutCubic fun(t: number): number
---@field InSine fun(t: number): number
---@field OutSine fun(t: number): number
---@field InOutSine fun(t: number): number
---@field InExpo fun(t: number): number
---@field OutExpo fun(t: number): number
---@field InBack fun(t: number): number
---@field OutBack fun(t: number): number
---@field OutElastic fun(t: number): number
---@field InBounce fun(t: number): number
---@field OutBounce fun(t: number): number

---@class UtilTimer
---@field Duration number
---@field Loop boolean
---@field Time number
---@field Done boolean
local UtilTimer = {}
---@param dt number
---@return boolean fired
function UtilTimer:Update(dt) end
---@param duration? number
function UtilTimer:Reset(duration) end
---@return number 0..1
function UtilTimer:Progress() end
---@return number seconds
function UtilTimer:Remaining() end

---@class UtilCooldown
---@field Duration number
---@field Remaining number
local UtilCooldown = {}
---@param dt number
function UtilCooldown:Update(dt) end
---@return boolean
function UtilCooldown:Ready() end
---Starts the cooldown, false if it wasn't ready.
---@return boolean
function UtilCooldown:Trigger() end
function UtilCooldown:Reset() end

---Table, timer and text helpers.
---@class Util
Util = {}
---@param duration number
---@param loop? boolean
---@return UtilTimer
function Util.Timer(duration, loop) end
---@param duration number
---@return UtilCooldown
function Util.Cooldown(duration) end
---@param list any[]
---@param value any
---@return boolean
function Util.Contains(list, value) end
---@param list any[]
---@param value any
---@return integer|nil
function Util.IndexOf(list, value) end
---@param list any[]
---@param value any
---@return boolean removed
function Util.RemoveValue(list, value) end
---@param t table
---@return integer
function Util.Count(t) end
---@param t table
---@return any[]
function Util.Keys(t) end
---@generic T: table
---@param t T
---@return T
function Util.Copy(t) end
---@generic T
---@param value T
---@return T
function Util.DeepCopy(value) end
---@param list any[]
---@param fn fun(element: any, index: integer): any
---@return any[]
function Util.Map(list, fn) end
---@generic T
---@param list T[]
---@param fn fun(element: T, index: integer): boolean
---@return T[]
function Util.Filter(list, fn) end
---@generic T
---@param list T[]
---@param score fun(element: T): number
---@return T|nil element
---@return number score
function Util.MinBy(list, score) end
---@param seconds number
---@return string
function Util.FormatTime(seconds) end
---@param value any
---@return string
function Util.Dump(value) end

-------------------------------------------------------------------------------- Properties

---@alias PropertyKind "number"|"boolean"|"string"|"vector3"|"audio"|"sound"|"animation"|"prefab"|"material"|"model"|"texture"|"scene"|"script"

---Declares values shown on the script component in the editor and returns them, with the values changed on
---this object. Call it once at the top of the file. Plain numbers, booleans, strings and Vector3 are inferred.
---@generic T: table
---@param declaration T
---@return T
function Properties(declaration) end

---One asset file name, set by dropping a file of the kind in the inspector.
---@param kind PropertyKind
---@param default? string file name
---@return string
function Asset(kind, default) end

---A list shown in the inspector. List("audio", { "a.wav" }) names the kind, List{ 1, 2 } infers it from the first element.
---@param kind PropertyKind|any[]
---@param defaults? any[]
---@return any[]
function List(kind, defaults) end

-------------------------------------------------------------------------------- Audio

---3D sound at a world position, looked up by file name (e.g. "explosion.wav").
---@param name string
---@param position Vector3
---@param volume? number up to 4, default 1
function PlaySound(name, position, volume) end

---Plays without position, for UI and the player's own sounds.
---@param name string
---@param volume? number up to 4, default 1
function PlaySound2D(name, volume) end

-------------------------------------------------------------------------------- Game flow and utilities

---Hide and lock the mouse to the window. Unlocked automatically when the game stops.
---@param locked boolean
function SetCursorLocked(locked) end

---Resets the scene to its starting state on the next frame.
function RestartGame() end

---Seconds since the application started.
---@return number
function GetTime() end

---Game speed, 0 pauses and up to 8. Scripts still run while paused with a dt of 0, so menus keep working.
---Physics, navigation and every component's dt are scaled, GetTime is not. Reset to 1 when the game restarts.
---@param scale number
function SetTimeScale(scale) end

---@return number
function GetTimeScale() end

---Bakes the GI volume and every reflection probe again over the next frames. Don't call it every frame.
function BakeLighting() end

---Same as `BakeLighting`.
function BakeReflectionProbes() end

---@param message string
function Log(message) end

---@param message string
function LogWarning(message) end

---@param message string
function LogError(message) end

---Whether the application was started with e.g. "-autotest".
---@param name string
---@return boolean
function HasLaunchArgument(name) end

function QuitApplication() end

-------------------------------------------------------------------------------- Game UI

---Ready made game UI. Elements are placed by the UI manager and cleared when the game stops.
UI = {}

---Fade the screen to a color and stay there.
---@param seconds? number default 1
---@param color? UIColor default "black"
function UI.FadeOut(seconds, color) end

---Fade back to the game.
---@param seconds? number default 1
function UI.FadeIn(seconds) end

---Fade to a partial alpha.
---@param alpha number 0 to 1
---@param seconds? number default 1
---@param color? UIColor
function UI.FadeTo(alpha, seconds, color) end

---Dip to a color and back, e.g. around a teleport.
---@param seconds? number default 0.6
---@param hold? number default 0.3
---@param color? UIColor default "black"
function UI.FadeOutIn(seconds, hold, color) end

---@return number alpha
function UI.GetFade() end

---@return boolean
function UI.IsFading() end

---Full screen flash that fades out.
---@param color? UIColor default white
---@param seconds? number default 0.3
function UI.Flash(color, seconds) end

---Short red flash.
---@param strength? number default 0.35
function UI.DamageFlash(strength) end

---Darkened screen edges, `UI.Vignette(0)` removes it.
---@param strength? number default 0.5
---@param color? UIColor default "black"
function UI.Vignette(strength, color) end

---Cinematic black bars, the HUD hides while they are shown.
---@param on? boolean default true
function UI.Letterbox(on) end

---Show or hide every HUD element.
---@param visible? boolean default true
function UI.Hud(visible) end

---@param style? CrosshairStyle default "cross"
function UI.Crosshair(style) end

---Hit confirmation around the crosshair, red and larger for kills.
---@param kill? boolean default false
function UI.Hitmarker(kill) end

---Red arc around the crosshair pointing towards where damage came from.
---@param position Vector3
function UI.DamageFrom(position) end

---Heading strip at the top, waypoints show up on it.
---@param on? boolean default true
function UI.Compass(on) end

---Theme color used by every element without its own color (default gold).
---@param color UIColor
function UI.SetAccent(color) end

---Large centered title card. Queued.
---@param text string
---@param subtitle? string
---@param seconds? number default 3.5
function UI.Title(text, subtitle, seconds) end

---Banner in the upper middle. Queued.
---@param text string
---@param color? UIColor default accent
---@param seconds? number default 2.5
function UI.Popup(text, color, seconds) end

---Toast in the bottom right corner, at most 5 at once.
---@param text string
---@param color? UIColor default accent
---@param seconds? number default 4
function UI.Notify(text, color, seconds) end

---Subtitle at the bottom, the duration defaults to the text length. Queued.
---@param text string
---@param speaker? string
---@param seconds? number
function UI.Subtitle(text, speaker, seconds) end

---Dialog box with a typewriter effect, closed with E, Space, Enter or a click. Queued.
---@param text string
---@param speaker? string
---@return UIId
function UI.Dialog(text, speaker) end

---@return boolean
function UI.IsDialogOpen() end

---Modal menu. Options can also be one table: `UI.Choice("Paused", {"Resume", "Quit"})`. Queued.
---@param title string
---@param ... string|string[]
---@return UIId
function UI.Choice(title, ...) end

---0 while the menu is open, then the picked option (1 based).
---@param id UIId
---@return integer
function UI.GetChoice(id) end

---true while a dialog or menu is open, skip gameplay input then.
---@return boolean
function UI.IsBlocking() end

---Text that floats up from a position or game object and fades, e.g. damage numbers.
---@param text string
---@param position Vector3|GameObject
---@param color? UIColor default white
function UI.FloatingText(text, position, color) end

---Interaction hint under the crosshair. Call every frame.
---@param text string
---@param key? string shown as a key cap, e.g. "E"
function UI.Prompt(text, key) end

---Ring around the crosshair filled from 0 to 1. Call every frame.
---@param value number
---@param text? string
function UI.Progress(value, text) end

---Text placed by anchor, texts with the same anchor stack. Call every frame.
---@param text string
---@param anchor? UIAnchor default "center"
---@param scale? number default 1
---@param color? UIColor default white
function UI.Text(text, anchor, scale, color) end

---Label and number. Use `UI.SetMax` to show `12 / 30`.
---@param label string
---@param value? number default 0
---@return UIId
function UI.Counter(label, value) end

---Bar that starts full. The color is picked from the label when not given.
---@param label? string default "Health"
---@param max? number default 100
---@param color? UIColor
---@return UIId
function UI.Bar(label, max, color) end

---Countdown when `seconds` is given, otherwise counts up. `UI.Get(id)` returns the time.
---@param seconds? number
---@param label? string
---@return UIId
---@overload fun(label: string, seconds?: number): UIId
function UI.Timer(seconds, label) end

---Objective with a checkbox. With a count it shows progress, set with `UI.Set(id, n)`.
---@param text string
---@param count? integer
---@return UIId
function UI.Objective(text, count) end

---Check an objective, it turns green and leaves after a moment.
---@param id UIId
function UI.Complete(id) end

---Marker on a game object or position with its distance. Removed when the object is destroyed.
---@param target GameObject|Vector3
---@param label? string
---@param color? UIColor
---@return UIId
function UI.Waypoint(target, label, color) end

---Small health bar above an object, shown while it is damaged.
---@param object GameObject
---@param max? number default 100
---@param height? number default 2
---@return UIId
function UI.WorldBar(object, max, height) end

---Change a counter, bar, timer, objective count or world bar.
---@param id UIId
---@param value number
function UI.Set(id, value) end

---Adds to the value and returns the new value.
---@param id UIId
---@param amount? number default 1
---@return number
function UI.Add(id, amount) end

---@param id UIId
---@return number
function UI.Get(id) end

---@param id UIId
---@param max number
function UI.SetMax(id, max) end

---@param id UIId
---@param text string
function UI.SetText(id, text) end

---@param id UIId
---@param color UIColor
function UI.SetColor(id, color) end

---Remove an element (it animates out).
---@param id UIId
function UI.Remove(id) end

---@param id UIId
---@return boolean
function UI.Exists(id) end

---Remove every element.
function UI.Clear() end
