# Vehicles

A **Vehicle Component** turns an object into a wheeled vehicle simulated by PhysX: engine, clutch, automatic gearbox,
differential, suspension and a tire model. A script drives it (see `VehicleComponent` in
[LuaScripting.md](LuaScripting.md)). Huge has a ready jeep: `Prefabs/Jeep.prefab` with `Scripts/Vehicle.lua`.

## Building one

```
Jeep                 Vehicle Component (+ a script that drives it)
  Body               Mesh, Physics Type: Vehicle   <- what the vehicle collides with
  Cabin              Mesh, Physics Type: Vehicle
  Seats, lights...   Mesh, Physics Type: No Collision
  WheelFL            Mesh, Physics Type: No Collision   <- wheels never collide, they ray cast
  WheelFR / WheelRL / WheelRR
```

- The root's **front (+z)** is the vehicle's forward, **+y** its up. Model it standing on the ground at the root.
  The engine is left-handed: an imported glTF / FBX car that faces +z in its file faces -z in the engine, turn its
  body and wheels 180 degrees under the root (Huge's `Colorado.prefab` does).
- Imported cars: the wheels have to be separate models with their pivot on the axle. Huge's
  `Vehicles/Colorado/Import` has the scripts that split a Sketchfab glTF into a body and four wheels.
- Every mesh under the vehicle with physics type **Vehicle** becomes part of its body (one convex hull per mesh).
  Several boxes follow a shape better than one hull. Without any, the vehicle gets a box over its wheels.
- **Wheels** are any objects under the vehicle. Their position is the wheel center **at rest** (the springs are set
  up so the wheel sits exactly there when the vehicle stands), the size of their mesh gives the radius and width.
  The wheel object is turned, steered and moved with the suspension while playing, its own rotation and scale are
  kept, so a wheel modelled along any axis works. `Create > Cylinder` (`Default Cylinder`) is a wheel already: its
  axle is x.
- In the component, **Find Wheels** lists the objects with "wheel" in their name: the front axle steers, the rear axle
  gets the handbrake, all wheels drive. An empty list does the same when the game starts. Each wheel can be set to
  Steer / Drive / Handbrake by hand (six wheeled trucks, rear wheel drive...).
- Selected in the editor, the vehicle draws its wheels (yellow circles), the suspension travel and an arrow on
  steering wheels.

## Settings

| Setting | |
|---|---|
| Mass | The whole vehicle, kg. Tires, brakes and engine torque scale with it. |
| Center Of Mass Offset | Added to the automatic center of mass (the middle of the wheels at wheel center height). Lower = harder to roll over. |
| Moment Of Inertia | Pitch / Yaw / Roll in kg m², around the center of mass. Higher = the body tips slower over bumps and in turns. 0 on an axis = Auto, a solid box the size of the body (shown next to the field; **Set To Auto Values** copies them in to scale from). |
| Engine Torque | Nm, Auto = 0.3 Nm per kg. |
| Max RPM / Final Drive Ratio | Top speed and pulling power: a higher ratio pulls harder and tops out sooner. 5 forward gears, automatic. |
| Max Steer Angle | Degrees at full lock. |
| Suspension Travel | Meters the wheel can move. |
| Suspension Frequency | How fast the body bounces on its springs (Hz): ~1.2 soft, ~2.5 sporty. |
| Suspension Damping | 1 = settles without bouncing, lower bounces. |
| Anti-Roll | Bars between the wheels of each axle, against leaning in turns. |
| Tire Grip | Friction multiplier. |
| Brake Torque | Nm per wheel, Auto = enough to lock the wheels. The handbrake is twice that. |
| Wheel Radius / Width | Override what the wheel meshes give. |

## Driving it

`SetInput(accelerate, steer, handbrake)` every frame is all a script needs: forward accelerates, backward brakes and
then reverses, no input lets it coast and holds it still once it is slower than 1 m/s (it doesn't roll down slopes).
A vehicle no script drives stands with its handbrake on. `Vehicle.lua` in Huge adds getting in and out (E), speed
dependent steering, a speed display and R to flip it back on its wheels; `PlayerController.lua` hides the player,
turns its capsule off (`SetCollisionEnabled(false)`) and follows the vehicle with a chase camera (pulled in only by static
geometry, `RaycastStatic`).

Engine sound: an Audio Source on the vehicle (Huge: `suv_idle.wav`, looping, not Play On Start). `Vehicle.lua` plays it
while someone drives and sets `SetPitch` from `GetRPM()` (1 at Idle RPM 800, Max Pitch 2.4 at the redline, smoothed so
shifts slide) and the volume from revs and throttle, then fades it out when the driver gets out. The RPM can drop to 0
(PhysX's idle is 0), so it is floored at Idle RPM for the sound.

## Pulling it by hand (carts, carriages)

Add a **Grabbable Component** to the vehicle's object and a player with a Grabber Component can take hold of it: a light
cart (under the grabber's Max Mass) is lifted, anything heavier is dragged by the point grabbed (Docs/LuaScripting.md,
GrabberComponent). While it is held the vehicle rolls freely: no holding brake, no handbrake, neutral gear, and the
tires' lengthwise low speed stickiness is off (it held a parked vehicle still). Let go, it parks again. In the vehicle
test a grabber walking backwards pulled the 1800 kg pickup 3.4 m by its tailgate at 73% of the Drag Break Force. A
script driving it (throttle) still drives while it is held.

## Collision shapes made of other meshes

Every mesh under the vehicle with physics type **Vehicle** is one convex hull, a hollow part (a pickup's bed, a truck's
cargo box) would be filled by one hull around it. Build the collision from separate meshes instead:

- set the visible body's physics type to **No Collision**,
- add meshes with physics type **Vehicle** and **Visible** unticked under the vehicle, one per convex piece: built-in
  cubes scaled to boxes are the easiest (a floor, two side walls and a tailgate make an open bed, a box or two the
  cab). Any model works, each is one convex hull.

Selected, the vehicle draws its hulls on top of everything (green: hidden collision meshes, teal: visible meshes that
collide). Loose dynamic objects (mesh physics type Dynamic) can then ride in the bed: they lie on the floor, slide
against the walls when the vehicle brakes or turns, and are drawn in step with the vehicle. Huge's Colorado has an open
bed built this way (`Colorado.prefab`, group `Collision`).

## Collisions

The body is a normal dynamic PhysX body: it pushes loose objects, stops at walls and gets `OnContact` like other
bodies (the root object is the one hit). Wheels ray cast against static geometry, terrain and dynamic bodies heavier
than 50 kg, but not against characters or ragdoll hitboxes.
