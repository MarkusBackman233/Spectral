"""Unreal Cascade particle systems (T3D from ue_particles.py) to Spectral effects (.vfx, Engine/Effect.h).

Every Cascade emitter becomes an emitter of the effect and every module the matching Spectral module, with its
distributions as Spectral Values: constants, uniform ranges, constant curves and uniform curves (random between two
curves) with Unreal's interpolation modes and tangents. Positions and velocities go from Unreal (x, y, z) cm to
Spectral (x, z, -y) m, colors stay linear HDR. What has no Spectral module yet is listed in the notes.
Used by unreal_import.py (step "particles"), see Docs/UnrealImport.md.
"""
import math
import re

from cascade import parse_t3d, reference, asset_path, number, vec, Distribution, module_list

INTERP = {"CIM_Linear": "Linear", "CIM_CurveAuto": "Smooth", "CIM_CurveAutoClamped": "Smooth", "CIM_CurveUser": "Cubic",
          "CIM_CurveBreak": "Cubic", "CIM_Constant": "Step"}

HDR_SCALE = 0.5  # Unreal emissive (its exposure) to Spectral light, tuned with compare_particles.py


# ------------------------------------------------------------------------------------------------ values
def as4(value):
    """An Unreal float or vector (X, Y, Z) to four floats"""
    if isinstance(value, dict):
        return [number(value.get("X")), number(value.get("Y")), number(value.get("Z")), 0.0]
    return [number(value), 0.0, 0.0, 0.0]


def position(v):
    """Unreal cm (x, y, z) to Spectral m (x, z, -y)"""
    return [v[0] / 100.0, v[2] / 100.0, -v[1] / 100.0, 0.0]


def centimeters(v):
    return [c / 100.0 for c in v]


def turns_to_degrees(v):
    return [c * 360.0 for c in v]


def identity(v):
    return list(v)


def packed(v, components):
    v = [round(float(c), 6) for c in v[:components]]
    return v[0] if components == 1 else v


def value_json(objects, module, prop, transform=identity, components=1, default=None, curve_input="ParticleAge", input_range=None):
    """A Cascade raw distribution property to a Spectral Value (json). None when the module doesn't have it"""
    raw = module.get(prop) if module else None
    if not isinstance(raw, dict):
        if default is None:
            return None
        return packed(transform(default), components)
    _, path = reference(raw.get("Distribution"), module.path)
    dist = objects.get(path) if path else None
    cls = (dist.cls if dist else "") or ""

    def baked():
        if "MinValueVec" in raw or "MaxValueVec" in raw:
            return as4(raw.get("MinValueVec")), as4(raw.get("MaxValueVec"))
        return as4(raw.get("MinValue")), as4(raw.get("MaxValue"))

    if dist is None:
        low, high = baked()
        if low == high:
            return packed(transform(low), components)
        return {"Mode": "Random", "A": packed(transform(low), components), "B": packed(transform(high), components), "Uniform": False}
    if cls.endswith("Constant") or "ParticleParameter" in cls:
        value = dist.get("Constant") if "Constant" in dist.props else None
        low = as4(value) if value is not None else baked()[0]
        return packed(transform(low), components)
    if cls.endswith("Uniform"):
        low_b, high_b = baked()
        low = as4(dist.get("Min")) if "Min" in dist.props else low_b
        high = as4(dist.get("Max")) if "Max" in dist.props else high_b
        if low == high:
            return packed(transform(low), components)
        return {"Mode": "Random", "A": packed(transform(low), components), "B": packed(transform(high), components),
                "Uniform": bool(dist.get("bLockAxes") in ("True", True)) if components > 1 else True}
    if cls.endswith("ConstantCurve") or cls.endswith("UniformCurve"):
        uniform = cls.endswith("UniformCurve")
        curve = dist.get("ConstantCurve")
        points = curve.get("Points", []) if isinstance(curve, dict) else []
        keys_a, keys_b = [], []
        for point in points if isinstance(points, list) else []:
            point = point if isinstance(point, dict) else {}
            t = number(point.get("InVal"))
            interp = INTERP.get(str(point.get("InterpMode", "CIM_Linear")), "Linear")

            def split(v):
                """A uniform curve's value: v1 / v2 (vectors) or X / Y (floats)"""
                if not uniform:
                    return as4(v), as4(v)
                v = v if isinstance(v, dict) else {}
                if "v1" in v or "v2" in v:
                    return as4(v.get("v1")), as4(v.get("v2"))
                return [number(v.get("X")), 0, 0, 0], [number(v.get("Y")), 0, 0, 0]

            out_a, out_b = split(point.get("OutVal"))
            in_a, in_b = split(point.get("ArriveTangent"))
            leave_a, leave_b = split(point.get("LeaveTangent"))
            for keys, out, arrive, leave in ((keys_a, out_a, in_a, leave_a), (keys_b, out_b, in_b, leave_b)):
                key = {"T": round(t, 6), "V": packed(transform(out), components)}
                if interp != "Linear":
                    key["I"] = interp
                if interp == "Cubic":
                    key["In"] = packed(transform(arrive), components)
                    key["Out"] = packed(transform(leave), components)
                keys.append(key)
        if not keys_a:
            return packed(transform(default or [0, 0, 0, 0]), components)
        value = {"Mode": "RandomCurve" if uniform else "Curve", "Input": curve_input, "Keys": keys_a}
        if uniform:
            value["KeysB"] = keys_b
            value["Uniform"] = components == 1 or bool(dist.get("bLockAxes1") in ("True", True))
        if input_range:
            value["Range"] = list(input_range)
        return value
    low, high = baked()
    return packed(transform(low), components)


def merge_color(rgb, alpha):
    """A color Value (3 components) and an alpha Value (1) into one 4 component Value"""
    def kind(v):
        return "constant" if not isinstance(v, dict) else v["Mode"]

    def comps(v, n):
        return list(v) if isinstance(v, list) else [v] * n if n == 1 else list(v)

    if rgb is None:
        rgb = [1.0, 1.0, 1.0]
    if alpha is None:
        alpha = 1.0
    if kind(rgb) == "constant" and kind(alpha) == "constant":
        return list(rgb) + [alpha]
    if kind(rgb) in ("constant", "Random") and kind(alpha) in ("constant", "Random"):
        ra = rgb["A"] if isinstance(rgb, dict) else rgb
        rb = rgb["B"] if isinstance(rgb, dict) else rgb
        aa = alpha["A"] if isinstance(alpha, dict) else alpha
        ab = alpha["B"] if isinstance(alpha, dict) else alpha
        return {"Mode": "Random", "A": list(ra) + [aa], "B": list(rb) + [ab], "Uniform": False}
    # Curves: one key per time either has, both sampled there (piecewise linear between them)
    def sample(v, n, t, which="Keys"):
        if not isinstance(v, dict):
            return list(v) if n > 1 else [v]
        if v["Mode"] == "Random":
            src = v["A"] if which == "Keys" else v["B"]
            return list(src) if n > 1 else [src]
        keys = v.get(which, v["Keys"])
        if t <= keys[0]["T"]:
            k = keys[0]["V"]
        elif t >= keys[-1]["T"]:
            k = keys[-1]["V"]
        else:
            k = keys[-1]["V"]
            for a, b in zip(keys, keys[1:]):
                if a["T"] <= t <= b["T"]:
                    f = (t - a["T"]) / max(b["T"] - a["T"], 1e-9)
                    va = a["V"] if isinstance(a["V"], list) else [a["V"]]
                    vb = b["V"] if isinstance(b["V"], list) else [b["V"]]
                    k = [x + (y - x) * f for x, y in zip(va, vb)]
                    break
        return list(k) if isinstance(k, list) else [k]

    times = sorted({k["T"] for v in (rgb, alpha) if isinstance(v, dict) and "Keys" in v for k in v["Keys"]})
    random = any(isinstance(v, dict) and v["Mode"] in ("RandomCurve", "Random") for v in (rgb, alpha))
    keys_a = [{"T": t, "V": [round(x, 6) for x in sample(rgb, 3, t) + sample(alpha, 1, t)]} for t in times]
    value = {"Mode": "RandomCurve" if random else "Curve", "Input": "ParticleAge", "Keys": keys_a}
    if random:
        value["KeysB"] = [{"T": t, "V": [round(x, 6) for x in sample(rgb, 3, t, "KeysB") + sample(alpha, 1, t, "KeysB")]} for t in times]
        value["Uniform"] = False
    return value


def color_peak(modules):
    """The brightest rgb an emitter's color modules can give (Initial Color / Color Over Life Set, times Multiply)"""
    def peak(value):
        if isinstance(value, (int, float)):
            return float(value)
        if isinstance(value, list):
            return max(float(v) for v in value[:3]) if value else 1.0
        if not isinstance(value, dict):
            return 1.0
        found = [peak(value[k]) for k in ("A", "B") if k in value]
        for keys in ("Keys", "KeysB"):
            found += [peak(k["V"]) for k in value.get(keys, [])]
        return max(found) if found else 1.0

    base = 1.0
    scale = 1.0
    for m in modules:
        if m["Type"] == "Initial Color" or m["Type"] == "Color Over Life" and m.get("Mode") == "Set":
            base = peak(m["Color"])
        elif m["Type"] == "Color Over Life":
            scale *= peak(m["Color"])
    return base * scale


def merge_scalars(values):
    """Scalar Values (numbers or value dicts) into one Value with a component each (Dynamic Parameters)"""
    kinds = ["constant" if not isinstance(v, dict) else v["Mode"] for v in values]
    if all(k == "constant" for k in kinds):
        return [float(v) for v in values]
    if all(k in ("constant", "Random") for k in kinds):
        return {"Mode": "Random", "A": [v["A"] if isinstance(v, dict) else v for v in values],
                "B": [v["B"] if isinstance(v, dict) else v for v in values], "Uniform": False}

    def sample(v, t, which):
        if not isinstance(v, dict):
            return v
        if v["Mode"] == "Random":
            return v["A"] if which == "Keys" else v["B"]
        keys = v.get(which, v["Keys"])
        if t <= keys[0]["T"]:
            return keys[0]["V"]
        if t >= keys[-1]["T"]:
            return keys[-1]["V"]
        for a, b in zip(keys, keys[1:]):
            if a["T"] <= t <= b["T"]:
                f = (t - a["T"]) / max(b["T"] - a["T"], 1e-9)
                return a["V"] + (b["V"] - a["V"]) * f
        return keys[-1]["V"]

    curves = [v for v in values if isinstance(v, dict) and "Keys" in v]
    # Smooth / cubic keys between the shared times are sampled densely, so the merged linear curve keeps their shape
    times = sorted({k["T"] for v in curves for k in v["Keys"]})
    if any(k.get("I") in ("Smooth", "Cubic") for v in curves for k in v["Keys"]) and len(times) > 1:
        times = sorted(set(times) | {times[0] + (times[-1] - times[0]) * i / 16.0 for i in range(17)})
    random = any(k in ("RandomCurve", "Random") for k in kinds)
    value = {"Mode": "RandomCurve" if random else "Curve", "Input": curves[0].get("Input", "ParticleAge"),
             "Keys": [{"T": round(t, 6), "V": [round(float(sample(v, t, "Keys")), 6) for v in values]} for t in times]}
    if random:
        value["KeysB"] = [{"T": round(t, 6), "V": [round(float(sample(v, t, "KeysB")), 6) for v in values]} for t in times]
        value["Uniform"] = False
    if "Range" in curves[0]:
        value["Range"] = curves[0]["Range"]
    return value


# ------------------------------------------------------------------------------------------------ emitters
def module(type_name, **params):
    m = {"Type": type_name}
    m.update({k.replace("_", " "): v for k, v in params.items() if v is not None})
    return m


def convert_emitter(objects, emitter, materials, meshes, notes, generators=None):
    lods = emitter.array("LODLevels")
    if not lods:
        return None
    _, lod_path = reference(lods[0], emitter.path)
    lod = objects.get(lod_path)
    if lod is None or lod.get("bEnabled") in ("False", False):
        return None
    _, required_path = reference(lod.get("RequiredModule"), "")
    required = objects.get(required_path)
    _, spawn_path = reference(lod.get("SpawnModule"), "")
    spawn = objects.get(spawn_path)
    _, type_path = reference(lod.get("TypeDataModule"), "")
    type_data = objects.get(type_path)
    type_cls = (type_data.cls or "") if type_data else ""
    name = str(emitter.get("EmitterName", "Emitter"))
    ribbon = "Ribbon" in type_cls or "Trail" in type_cls
    if any(k in type_cls for k in ("Beam", "Anim")):
        notes.append("{}: {} emitter not converted yet".format(name, type_cls.replace("ParticleModuleTypeData", "")))
        return None
    generators = generators or {}
    modules = module_list(objects, lod)
    unhandled = []

    req = required or type("Empty", (), {"get": lambda self, k, d=None: d, "props": {}, "path": ""})()
    duration = number(req.get("EmitterDuration"), 1.0)
    out_modules = []

    # ---- emitter properties
    duration_value = duration
    if req.get("bEmitterDurationUseRange") in ("True", True):
        duration_value = {"Mode": "Random", "A": number(req.get("EmitterDurationLow"), 0.0), "B": duration}
    delay = number(req.get("EmitterDelay"), 0.0)
    delay_value = delay
    if req.get("bEmitterDelayUseRange") in ("True", True):
        delay_value = {"Mode": "Random", "A": number(req.get("EmitterDelayLow"), 0.0), "B": delay}
    sort_mode = str(req.get("SortMode", "PSORTMODE_None"))
    properties = module("Emitter", Duration=duration_value, Loops=int(number(req.get("EmitterLoops"), 0.0)), Delay=delay_value,
                        Delay_First_Loop_Only=req.get("bDelayFirstLoopOnly") in ("True", True),
                        Local_Space=req.get("bUseLocalSpace") in ("True", True), Max_Particles=10000,
                        Draw_Order={"PSORTMODE_Age_OldestFirst": "Oldest First", "PSORTMODE_Age_NewestFirst": "Newest First"}.get(sort_mode, "None"))
    # Spawn-time curves run on the emitter's time in seconds: Spectral's EmitterAge is 0..1 over the duration
    seconds = [0.0, 1.0 / max(duration, 1e-3)]

    # ---- spawning
    if spawn is not None:
        rate = value_json(objects, spawn, "Rate", identity, 1, None, "EmitterAge", seconds)
        scale = value_json(objects, spawn, "RateScale", identity, 1, None, "EmitterAge", seconds) if "RateScale" in spawn.props else None
        if rate is not None and rate != 0.0:
            out_modules.append(module("Spawn Rate", Rate=rate, Scale=scale))
        for entry in spawn.array("BurstList") or []:
            for item in entry if isinstance(entry, list) else [entry]:
                if not isinstance(item, dict):
                    continue
                count = number(item.get("Count"), 0.0)
                low = number(item.get("CountLow"), -1.0)
                count_value = {"Mode": "Random", "A": low, "B": count} if 0 <= low < count else count
                if count > 0:
                    out_modules.append(module("Spawn Burst", Time=round(number(item.get("Time"), 0.0) * duration, 6), Count=count_value))
    for m in modules:
        cls = re.sub(r"_Seeded$", "", m.cls or "")
        if cls == "ParticleModuleSpawnPerUnit":
            unit = number(m.get("UnitScalar"), 50.0)
            per = value_json(objects, m, "SpawnPerUnit", lambda v: [c * 100.0 / max(unit, 1e-3) for c in v], 1, [0, 0, 0, 0])
            out_modules.append(module("Spawn Per Meter", Per_Meter=per, Ignore_Rate_While_Moving=m.get("bIgnoreSpawnRateWhenMoving") in ("True", True)))

    # ---- modules in their order
    alignment = str(req.get("ScreenAlignment", "PSA_Square"))
    stretched = alignment in ("PSA_Rectangle", "PSA_Velocity")
    facing = "Velocity" if alignment == "PSA_Velocity" else "Camera Position" if alignment == "PSA_FacingCameraPosition" else "Camera"
    mesh_emitter = "Mesh" in type_cls
    color_rgb = color_alpha = None
    life_rgb = life_alpha = None
    scale_rgb = scale_alpha = None
    for m in modules:
        cls = re.sub(r"_Seeded$", "", m.cls or "")
        world = m.get("bInWorldSpace") in ("True", True)
        if cls == "ParticleModuleLifetime":
            out_modules.append(module("Lifetime", Lifetime=value_json(objects, m, "Lifetime", identity, 1, [1, 0, 0, 0], "EmitterAge", seconds)))
        elif cls == "ParticleModuleSize":
            size = value_json(objects, m, "StartSize", centimeters, 2, [10, 10, 10, 0], "EmitterAge", seconds)
            if mesh_emitter:
                extent = meshes.get(asset_path(type_data.get("Mesh")) if type_data else None, {}).get("extent", [10, 10, 10])
                factor = 2.0 * sum(extent) / 3.0
                size = scale_value(size, factor)
            out_modules.append(module("Initial Size", Size=size, Uniform=not stretched or mesh_emitter))
        elif cls == "ParticleModuleSizeScale":
            out_modules.append(module("Size Over Life", Size=value_json(objects, m, "SizeScale", identity, 2, [1, 1, 1, 0]), Mode="Multiply"))
        elif cls == "ParticleModuleSizeMultiplyLife":
            multiply_x = m.get("MultiplyX") not in ("False", False)
            multiply_y = m.get("MultiplyY") not in ("False", False)
            # Square sprites use X for both sides, rectangles and streaks X for the width and Y for the length
            if stretched:
                transform = lambda v, x=multiply_x, y=multiply_y: [v[0] if x else 1.0, v[1] if y else 1.0, 0.0, 0.0]
            else:
                transform = lambda v, x=multiply_x: [v[0] if x else 1.0, v[0] if x else 1.0, 0.0, 0.0]
            out_modules.append(module("Size Over Life", Size=value_json(objects, m, "LifeMultiplier", transform, 2, [1, 1, 1, 0]), Mode="Multiply"))
        elif cls == "ParticleModuleSizeScaleBySpeed":
            scale = vec(m.get("SpeedScale"), (1.0, 1.0, 1.0))
            maximum = vec(m.get("MaxScale"), (1.0, 1.0, 1.0))
            out_modules.append(module("Size By Speed", Scale=[float(scale[0]) * 100.0, float(scale[1]) * 100.0], Max_Scale=[float(maximum[0]), float(maximum[1])]))
        elif cls == "ParticleModuleVelocity":
            out_modules.append(module("Velocity", Velocity=value_json(objects, m, "StartVelocity", position, 3, [0, 0, 0, 0], "EmitterAge", seconds),
                                      Radial=value_json(objects, m, "StartVelocityRadial", centimeters, 1, [0, 0, 0, 0], "EmitterAge", seconds), World_Space=world))
        elif cls == "ParticleModuleVelocityCone":
            direction = position(as4(m.get("Direction"))) if isinstance(m.get("Direction"), dict) else [0, 1, 0, 0]
            if all(abs(c) < 1e-9 for c in direction[:3]):
                direction = [0, 1, 0, 0]
            out_modules.append(module("Cone Velocity", Direction=direction[:3],
                                      Angle=value_json(objects, m, "Angle", lambda v: [c * 180.0 for c in v], 1, [0, 0, 0, 0], "EmitterAge", seconds),
                                      Speed=value_json(objects, m, "Velocity", centimeters, 1, [0, 0, 0, 0], "EmitterAge", seconds)))
        elif cls == "ParticleModuleVelocityInheritParent":
            share = vec(m.get("Scale"), (1.0, 1.0, 1.0))
            out_modules.append(module("Inherit Velocity", Share=float(share[0])))
        elif cls == "ParticleModuleLocation":
            out_modules.append(module("Shape Location", Shape="Point", Offset=value_json(objects, m, "StartLocation", position, 3, [0, 0, 0, 0], "EmitterAge", seconds)))
        elif cls in ("ParticleModuleLocationPrimitiveSphere", "ParticleModuleLocationPrimitiveCylinder"):
            sphere = cls.endswith("Sphere")
            radius = value_json(objects, m, "StartRadius", centimeters, 1, [50, 0, 0, 0], "EmitterAge", seconds)
            height = value_json(objects, m, "StartHeight", centimeters, 1, [50, 0, 0, 0], "EmitterAge", seconds) if not sphere else 0.0
            shape = "Sphere"
            if sphere and m.get("Positive_Z") not in ("False", False) and m.get("Negative_Z") in ("False", False):
                shape = "Hemisphere"
            if not sphere:
                shape = "Cylinder"
            size = [constant_of(radius), constant_of(height), 0.0]
            outward = 0.0
            if m.get("Velocity") in ("True", True):
                velocity_scale = value_json(objects, m, "VelocityScale", identity, 1, [1, 0, 0, 0])
                outward = constant_of(velocity_scale) * size[0]
            out_modules.append(module("Shape Location", Shape=shape, Size=size, Surface_Only=m.get("SurfaceOnly") in ("True", True),
                                      Offset=value_json(objects, m, "StartLocation", position, 3, [0, 0, 0, 0], "EmitterAge", seconds), Outward_Speed=outward))
            if not isinstance(radius, (int, float)):
                unhandled.append("radius range of " + shape.lower())
        elif cls == "ParticleModuleRotation":
            angle = value_json(objects, m, "StartRotation", turns_to_degrees, 1, [0, 0, 0, 0], "EmitterAge", seconds)
            add_to(out_modules, "Initial Rotation", "Angle", angle)
        elif cls == "ParticleModuleMeshRotation":
            add_to(out_modules, "Initial Rotation", "Angle", {"Mode": "Random", "A": 0.0, "B": 360.0})
        elif cls in ("ParticleModuleRotationRate", "ParticleModuleMeshRotationRate"):
            rate = value_json(objects, m, "StartRotationRate", turns_to_degrees, 1, [0, 0, 0, 0], "EmitterAge", seconds)
            add_to(out_modules, "Initial Rotation", "Rotation Rate", rate)
        elif cls == "ParticleModuleRotationRateMultiplyLife":
            out_modules.append(module("Rotation Rate Over Life", Multiplier=value_json(objects, m, "LifeMultiplier", identity, 1, [1, 0, 0, 0])))
        elif cls == "ParticleModuleColor":
            color_rgb = value_json(objects, m, "StartColor", identity, 3, [1, 1, 1, 0], "EmitterAge", seconds)
            color_alpha = value_json(objects, m, "StartAlpha", identity, 1, [1, 0, 0, 0], "EmitterAge", seconds)
        elif cls == "ParticleModuleColorOverLife":
            if "ColorOverLife" in m.props:
                life_rgb = value_json(objects, m, "ColorOverLife", identity, 3, [1, 1, 1, 0])
            if "AlphaOverLife" in m.props:
                life_alpha = value_json(objects, m, "AlphaOverLife", identity, 1, [1, 0, 0, 0])
            if life_rgb is None:
                life_rgb = [1.0, 1.0, 1.0]
        elif cls == "ParticleModuleColorScaleOverLife":
            scale_rgb = value_json(objects, m, "ColorScaleOverLife", identity, 3, [1, 1, 1, 0])
            scale_alpha = value_json(objects, m, "AlphaScaleOverLife", identity, 1, [1, 0, 0, 0])
        elif cls == "ParticleModuleAccelerationConstant":
            out_modules.append(module("Acceleration", Acceleration=position(as4(m.get("Acceleration"))), World_Space=m.get("bAlwaysInWorldSpace") in ("True", True)))
        elif cls == "ParticleModuleAcceleration":
            out_modules.append(module("Acceleration", Acceleration=value_json(objects, m, "Acceleration", position, 3, [0, 0, 0, 0], "EmitterAge", seconds),
                                      World_Space=m.get("bAlwaysInWorldSpace") in ("True", True)))
        elif cls == "ParticleModuleAccelerationDrag":
            prop = "DragCoefficientRaw" if "DragCoefficientRaw" in m.props else "DragCoefficient"
            out_modules.append(module("Drag", Drag=value_json(objects, m, prop, identity, 1, [0, 0, 0, 0])))
        elif cls in ("ParticleModuleVectorFieldLocal", "ParticleModuleVectorFieldGlobalOverride"):
            intensity = number(m.get("Intensity"), 1.0)
            tightness = min(max(number(m.get("Tightness"), 0.0), 0.0), 1.0)
            relative = vec(m.get("RelativeScale3D"), (1.0, 1.0, 1.0))
            scale = max(0.3, float(max(abs(c) for c in relative)) * 0.25)
            pull = min(tightness * 60.0, 20.0)
            # The field's flow speed is the strength with pull (velocity pulled to it), a force without
            strength = min(intensity / 100.0 * 0.25, 40.0) if pull > 0 else min(intensity / 100.0, 8.0)
            out_modules.append(module("Curl Noise", Strength=strength, Scale=scale, Pull=pull, Speed=0.5))
            unhandled.append("vector field as curl noise")
        elif cls == "ParticleModuleOrbit":
            offset = value_json(objects, m, "OffsetAmount", position, 3, [0, 0, 0, 0], "EmitterAge", seconds)
            rate = value_json(objects, m, "RotationRateAmount", lambda v: [v[0], v[2], -v[1], 0.0], 3, [0, 0, 0, 0], "EmitterAge", seconds)
            out_modules.append(module("Orbit", Offset=offset, Rate=rate))
        elif cls in ("ParticleModuleCollision", "ParticleModuleCollisionGPU"):
            if cls == "ParticleModuleCollisionGPU":
                response = str(m.get("Response", "Bounce"))
                out_modules.append(module("Collision", Bounce=number(m.get("Resilience"), 0.5), Friction=number(m.get("Friction"), 0.0),
                                          Response={"Kill": "Kill", "Stop": "Stop"}.get(response, "Bounce")))
            else:
                damping = Distribution(objects, m, "DampingFactor", True, (1.0, 1.0, 1.0))
                option = str(m.get("CollisionCompletionOption", "EPCC_Kill"))
                max_collisions = int(round(float(Distribution(objects, m, "MaxCollisions", False, 1.0).mean())))
                out_modules.append(module("Collision", Bounce=round(float(sum(damping.mean()) / 3.0), 4),
                                          Response="Kill" if option == "EPCC_Kill" and max_collisions <= 1 else "Bounce",
                                          Max_Collisions=max_collisions if option == "EPCC_Kill" else 0))
        elif cls == "ParticleModuleSubUV":
            out_modules.append(module("Sub UV", Frame=value_json(objects, m, "SubImageIndex", identity, 1, [0, 0, 0, 0])))
        elif cls == "ParticleModuleLocationEmitter":
            share = vec(m.get("InheritSourceVelocityScale"), (1.0, 1.0, 1.0)) if isinstance(m.get("InheritSourceVelocityScale"), dict) else [number(m.get("InheritSourceVelocityScale"), 1.0)] * 3
            inherit = float(share[0]) if m.get("InheritSourceVelocity") in ("True", True) else 0.0
            out_modules.append(module("Location From Emitter", Source=str(m.get("EmitterName", "")), Inherit_Velocity=inherit))
        elif cls == "ParticleModuleEventReceiverSpawn":
            event_type = str(m.get("EventGeneratorType", "EPET_Any"))
            event_name = str(m.get("EventName", "None"))
            source = None
            for (generator_emitter, generator_type, generator_name) in generators.get("list", []):
                if event_name not in ("None", "") and generator_name == event_name:
                    source = (generator_emitter, generator_type)
                    break
                if source is None and (event_type == "EPET_Any" or event_type == generator_type) and generator_emitter != name:
                    source = (generator_emitter, generator_type)
            if source is None:
                unhandled.append("event receiver without a generator")
            else:
                kind = {"EPET_Death": "On Death", "EPET_Collision": "On Collision", "EPET_Spawn": "On Spawn"}.get(source[1], "On Death")
                inherit = number(vec(m.get("InheritVelocityScale"), (1.0, 1.0, 1.0))[0]) if m.get("bInheritVelocity") in ("True", True) else 0.0
                out_modules.append(module("Spawn From Emitter", Source=source[0], Event=kind,
                                          Count=value_json(objects, m, "SpawnCount", identity, 1, [0, 0, 0, 0]), Inherit_Velocity=inherit))
        elif cls == "ParticleModuleTrailSource":
            source = str(m.get("SourceName", "None"))
            if str(m.get("SourceMethod", "")) == "PET2SRCM_Particle" and source not in ("None", ""):
                # Every source particle trails a ribbon: the emitter's spawn rate per source particle
                rate = value_json(objects, spawn, "Rate", identity, 1, [10, 0, 0, 0], "EmitterAge", seconds) if spawn is not None else 10.0
                out_modules[:] = [x for x in out_modules if x["Type"] != "Spawn Rate"]
                out_modules.append(module("Spawn From Emitter", Source=source, Event="Per Second", Count=rate, Trail=True))
        elif cls == "ParticleModuleParameterDynamic":
            # Each parameter's distribution as a Value (curves over the life, or the emitter's time), merged into one
            values = []
            for entry in m.array("DynamicParams")[:4]:
                holder = type("Holder", (), {})()
                holder.props = {"Value": entry.get("ParamValue") if isinstance(entry, dict) else None}
                holder.path = m.path
                holder.get = lambda k, d=None, h=holder: h.props.get(k, d)
                emitter_time = isinstance(entry, dict) and entry.get("bUseEmitterTime") in ("True", True)
                value = value_json(objects, holder, "Value", identity, 1, [0, 0, 0, 0], "EmitterAge" if emitter_time else "ParticleAge",
                                   seconds if emitter_time else None)
                values.append(value if value is not None else 0.0)
            while len(values) < 4:
                values.append(0.0)
            out_modules.append(module("Dynamic Parameters", Values=merge_scalars(values)))
        elif cls in ("ParticleModuleRequired", "ParticleModuleSpawn", "ParticleModuleSpawnPerUnit", "ParticleModuleLight",
                     "ParticleModuleOrientationAxisLock", "ParticleModuleMeshRotationRateOverLife", "ParticleModulePivotOffset",
                     "ParticleModuleEventGenerator"):
            pass
        else:
            unhandled.append(cls.replace("ParticleModule", ""))

    # Colors: the start color, the color over life replaces it, the scale over life multiplies
    if color_rgb is not None or color_alpha is not None:
        out_modules.append(module("Initial Color", Color=merge_color(color_rgb, color_alpha)))
    if life_rgb is not None or life_alpha is not None:
        out_modules.append(module("Color Over Life", Color=merge_color(life_rgb, life_alpha), Mode="Set"))
    if scale_rgb is not None or scale_alpha is not None:
        out_modules.append(module("Color Over Life", Color=merge_color(scale_rgb, scale_alpha), Mode="Multiply"))

    # ---- drawing
    material = asset_path(req.get("Material"))
    info = materials.get(material) if material else None
    mesh = None
    if mesh_emitter:
        mesh = asset_path(type_data.get("Mesh")) if type_data else None
        mesh_info = meshes.get(mesh, {}) if mesh else {}
        mesh_material = (mesh_info.get("materials") or [None])[0]
        if not (type_data and type_data.get("bOverrideMaterial") in ("True", True)) and mesh_material:
            info = materials.get(mesh_material, info)
        facing = "Tumble"
    if info and info.get("distortion") and not info.get("alpha") and not mesh_emitter and not info.get("shader_material"):
        notes.append("{}: refraction / distortion not converted yet ({})".format(name, material.split("/")[-1]))
        return None
    blend = info["blend"] if info else "translucent"
    lock = next((m for m in modules if (m.cls or "") == "ParticleModuleOrientationAxisLock"), None)
    if lock is not None and str(lock.get("LockAxisFlags", "")).endswith(("_Z", "_NegativeZ")) and facing == "Camera":
        facing = "Horizontal"
    renderer = {"Type": "Sprite Renderer", "Facing": facing,
                "Columns": int(number(req.get("SubImages_Horizontal"), 1.0)), "Rows": int(number(req.get("SubImages_Vertical"), 1.0))}
    interpolation = str(req.get("InterpolationMethod", "PSUVIM_None"))
    renderer["Frames From"] = "Random" if interpolation.startswith("PSUVIM_Random") else "Module"
    renderer["Blend Frames"] = interpolation.endswith("_Blend")
    renderer["Sort Back To Front"] = sort_mode in ("PSORTMODE_ViewProjDepth", "PSORTMODE_DistanceToView")
    if mesh_emitter or blend in ("opaque", "masked"):
        renderer["Blend"] = "Opaque"
        renderer["Alpha Cutoff"] = 0.33 if blend == "masked" else 0.5
        renderer["Translucency"] = 0.5 if info and info["foliage"] else 0.0
        if blend == "masked" and facing == "Camera":
            renderer["Facing"] = "Tumble"
    else:
        renderer["Blend"] = "Additive" if blend == "additive" else "Transparent"
        renderer["Lit"] = bool(info["lit"]) if info else False
    renderer["Soft Distance"] = round(min(info["fade"], 2.0), 3) if info else 0.0
    if info and info.get("texture") and not mesh_emitter:
        renderer["Texture"] = info["texture"]
        renderer["Texture Curve"] = info.get("texture_curve", 1.0)
    if info and info.get("shader_material") and not mesh_emitter:
        # The graph translated to HLSL (material_hlsl.py): time, panners, randoms and refraction run per pixel
        renderer["Material"] = info["shader_material"]
        renderer.pop("Texture", None)
        renderer.pop("Texture Curve", None)
        if info.get("distortion"):
            renderer["Blend"] = "Transparent"
            renderer["Lit"] = False
    # The material's own multiplier (baked: sparks x1000), unlit materials scaled to Spectral's exposure
    multiplier = info.get("emissive_scale", 1.0) if info else 1.0
    # Unlit materials that don't glow (dust, blood, bubbles, snow, splats: their color is a surface color in a daylight
    # pack) are drawn lit, so they darken at night like the scene. Glowing ones (fire, sparks, flashes) have colors
    # above 4 or a material named like one, and stay emissive
    if (renderer["Type"] == "Sprite Renderer" and renderer["Blend"] == "Transparent" and not renderer.get("Lit")
            and info and not info.get("distortion") and color_peak(out_modules) * multiplier <= 4.0
            and not re.search(r"glow|spark|fire|flame|explo|ember|lightning|flare|flash|slash", (material or "").split("/")[-1], re.I)):
        renderer["Lit"] = True
        renderer["Translucency"] = 0.3
    lit_surface = renderer.get("Lit") or renderer["Blend"] == "Opaque"
    if not lit_surface:
        multiplier *= HDR_SCALE
    if abs(multiplier - 1.0) > 1e-4:
        out_modules.append(module("Color Over Life", Color=[round(multiplier, 6)] * 3 + [1.0], Mode="Multiply"))

    if mesh_emitter and mesh:
        # The model imported from Unreal (unreal_import.py imports the meshes mesh emitters use), its size: the
        # particle size scales the mesh like Unreal's, a card about the mesh's size became 1 x size
        extent = meshes.get(mesh, {}).get("extent", [10, 10, 10])
        factor = 2.0 * sum(extent) / 3.0
        for m in out_modules:
            if m["Type"] == "Initial Size":
                m["Size"] = scale_value(m["Size"], 1.0 / max(factor, 1e-3))
        renderer = {"Type": "Mesh Renderer", "Model": mesh.split("/")[-1] + ".model", "Facing": "Tumble",
                    "Scale": [1.0, 1.0, 1.0]}
    elif ribbon:
        tiling = number(type_data.get("TilingDistance"), 0.0) if type_data else 0.0
        renderer = {"Type": "Ribbon Renderer", "Blend": renderer["Blend"] if renderer["Blend"] != "Opaque" else "Transparent",
                    "Lit": renderer.get("Lit", False), "Soft Distance": renderer.get("Soft Distance", 0.0),
                    "UV": "Tile" if tiling > 0 else "Stretch", "Tile Length": round(tiling / 100.0, 4) if tiling > 0 else 1.0}
        if info and info.get("texture"):
            renderer["Texture"] = info["texture"]
            renderer["Texture Curve"] = info.get("texture_curve", 1.0)
    renderers = [renderer]

    light_module = next((m for m in modules if (m.cls or "") == "ParticleModuleLight"), None)
    if light_module is not None:
        brightness = float(Distribution(objects, light_module, "BrightnessOverLife", False, 1.0).average_over())
        radius_scale = float(Distribution(objects, light_module, "RadiusScale", False, 1.0).mean())
        tint = value_json(objects, light_module, "ColorScaleOverLife", identity, 3, [1, 1, 1, 0])
        size_guess = 0.3
        for m in out_modules:
            if m["Type"] == "Initial Size":
                size_guess = max(constant_of(m["Size"]), 0.01)
        # Unreal: radius = scale x particle size (often hundreds of meters as written), kept to 15 m. Spectral's
        # light renderer: attenuation = Intensity x alpha (brightness at 1 m, 1 / d^2 beyond), ending at the radius.
        # Unreal's brightness x 0.01: a camp fire (100) lights the ground around it at night, an explosion (1000)
        # flashes the street
        radius = min(radius_scale, 15.0 / size_guess)
        intensity = brightness * 0.01
        renderers.append({"Type": "Light Renderer", "Color": (list(tint) + [1.0]) if isinstance(tint, list) else [1, 1, 1, 1],
                          "Radius": round(radius, 4), "Intensity": round(min(max(intensity, 0.001), 100.0), 4),
                          "Fraction": round(min(max(number(light_module.get("SpawnFraction"), 1.0), 0.0), 1.0), 4), "Max Lights": 4})

    if unhandled:
        notes.append("{}: not converted: {}".format(name, ", ".join(sorted(set(unhandled)))))

    return {"Name": name, "Properties": properties, "Modules": out_modules, "Renderers": renderers}, None


def constant_of(value):
    """A Value's typical number (constants as they are, ranges and curves averaged)"""
    if isinstance(value, (int, float)):
        return float(value)
    if isinstance(value, list):
        return float(value[0])
    if isinstance(value, dict):
        if value["Mode"] == "Random":
            a, b = value["A"], value["B"]
            a = a[0] if isinstance(a, list) else a
            b = b[0] if isinstance(b, list) else b
            return (float(a) + float(b)) * 0.5
        keys = value.get("Keys") or []
        if keys:
            vs = [k["V"][0] if isinstance(k["V"], list) else k["V"] for k in keys]
            return float(sum(vs) / len(vs))
    return 0.0


def scale_value(value, factor):
    if isinstance(value, (int, float)):
        return value * factor
    if isinstance(value, list):
        return [c * factor for c in value]
    value = dict(value)
    for key in ("A", "B"):
        if key in value:
            value[key] = scale_value(value[key], factor)
    for key in ("Keys", "KeysB"):
        if key in value:
            value[key] = [dict(k, V=scale_value(k["V"], factor), **({"In": scale_value(k["In"], factor), "Out": scale_value(k["Out"], factor)} if "In" in k else {})) for k in value[key]]
    return value


def add_to(modules, type_name, param, value):
    """Sets a parameter on the emitter's module of that type, adding the module when it isn't there"""
    for m in modules:
        if m["Type"] == type_name:
            m[param] = value
            return
    modules.append(module(type_name, **{param.replace(" ", "_"): value}))


def convert_system(text, materials, meshes):
    """A Cascade system's T3D to (effect json, lights, notes)"""
    objects = parse_t3d(text)
    root = objects.get("")
    notes = []
    effect = {"Version": 1, "Parameters": [], "Emitters": []}
    lights = []
    if root is None:
        return effect, lights, ["no system object"]
    used = {}
    # Event generators first: receivers in any emitter spawn from them
    generators = {"list": []}
    for value in root.array("Emitters"):
        _, path = reference(value, "")
        emitter = objects.get(path)
        lods = emitter.array("LODLevels") if emitter else []
        if not lods:
            continue
        _, lod_path = reference(lods[0], emitter.path)
        lod = objects.get(lod_path)
        if lod is None:
            continue
        for m in module_list(objects, lod):
            if (m.cls or "") == "ParticleModuleEventGenerator":
                for event in m.array("Events"):
                    if isinstance(event, dict):
                        generators["list"].append((str(emitter.get("EmitterName", "Emitter")), str(event.get("Type", "EPET_Spawn")), str(event.get("CustomName", "None"))))
    for value in root.array("Emitters"):
        _, path = reference(value, "")
        emitter = objects.get(path)
        if emitter is None:
            continue
        converted = convert_emitter(objects, emitter, materials, meshes, notes, generators)
        if not converted:
            continue
        data, light = converted
        used[data["Name"]] = used.get(data["Name"], 0) + 1
        if used[data["Name"]] > 1:
            data["Name"] = "{} {}".format(data["Name"], used[data["Name"]])
        effect["Emitters"].append(data)
        if light:
            lights.append(light)
    return effect, lights, notes
