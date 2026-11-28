"""Unreal Cascade T3D reading shared by the particle import (cascade_vfx.py, material_bake.py): the T3D text parser
(parse_t3d), raw distributions (Distribution), material graph analysis (analyze_material: which textures and channels
give color and opacity, blend mode, depth fade) and the emitters' dynamic parameter averages. See Docs/UnrealImport.md.
"""
import math
import os
import re

import numpy as np

# ------------------------------------------------------------------------------------------------ T3D text
TOKEN = re.compile(r'\s*(?:(\()|(\))|(,)|(=)|("(?:[^"\\]|\\.)*")|([^\s(),="]+(?:\'[^\']*\')?))')


def parse_value(text):
    """Unreal's ExportText: numbers, names, "strings", Class'Path' references, (Key=Value,...) structs and
    (Value,...) arrays. Structs become dicts, arrays lists"""
    tokens = [m for m in TOKEN.finditer(text)]
    position = [0]

    def peek():
        return tokens[position[0]] if position[0] < len(tokens) else None

    def take():
        token = peek()
        position[0] += 1
        return token

    def atom(token):
        if token.group(5):
            return token.group(5)[1:-1]
        word = token.group(6)
        try:
            return float(word)
        except ValueError:
            return word

    def value():
        token = peek()
        if token is None:
            return None
        if token.group(1):
            take()
            return group()
        if token.group(2) or token.group(3):
            return None  # empty value, (,) or ()
        take()
        return atom(token)

    def group():
        items, keyed = [], {}
        while True:
            token = peek()
            if token is None:
                break
            if token.group(2):
                take()
                break
            if token.group(3):
                take()
                continue
            # Key=Value or a bare value
            start = position[0]
            if token.group(6) and position[0] + 1 < len(tokens) and tokens[position[0] + 1].group(4):
                key = token.group(6)
                take()
                take()
                keyed[key] = value()
            else:
                position[0] = start
                items.append(value())
        if keyed and not items:
            return keyed
        if keyed:
            keyed["_items"] = items
            return keyed
        # (()) is an empty struct inside an array: a curve point with every value at its default
        return items

    return value()


class T3DObject:
    def __init__(self, path, cls):
        self.path = path      # inside the package: Emitter_1.ParticleLODLevel_0
        self.cls = cls        # ParticleModuleSize
        self.props = {}       # name -> parsed value, arrays as name -> {index: value}

    def get(self, name, default=None):
        return self.props.get(name, default)

    def array(self, name):
        values = self.props.get(name)
        if isinstance(values, dict) and all(isinstance(k, int) for k in values):
            return [values[k] for k in sorted(values)]
        return [] if values is None else [values]


BEGIN = re.compile(r'^\s*Begin Object (?:Class=\S+ )?Name="([^"]+)"(?: ExportPath="([^"]*)")?')
PROPERTY = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)(?:\((\d+)\))?=(.*)$')


def parse_t3d(text):
    """Every object of the file by its path inside the package (after the ':' of its ExportPath)"""
    objects = {}
    stack = []
    for line in text.splitlines():
        begin = BEGIN.match(line)
        if begin:
            export = begin.group(2) or ""
            match = re.match(r"/Script/[A-Za-z]+\.([A-Za-z0-9_]+)'([^']*)'", export)
            cls = match.group(1) if match else None
            full = match.group(2) if match else begin.group(1)
            path = full.split(":", 1)[1] if ":" in full else ""
            if not match and stack:
                # Definitions without an ExportPath sit inside their outer
                path = (stack[-1].path + "." if stack[-1].path else "") + begin.group(1)
            obj = objects.get(path)
            if obj is None:
                obj = objects[path] = T3DObject(path, cls)
            elif cls and not obj.cls:
                obj.cls = cls
            stack.append(obj)
            continue
        if line.strip() == "End Object":
            if stack:
                stack.pop()
            continue
        prop = PROPERTY.match(line)
        if prop and stack:
            name, index, raw = prop.group(1), prop.group(2), prop.group(3)
            value = parse_value(raw)
            if index is not None:
                existing = stack[-1].props.get(name)
                if not isinstance(existing, dict) or not all(isinstance(k, int) for k in existing):
                    existing = {}
                existing[int(index)] = value
                stack[-1].props[name] = existing
            else:
                stack[-1].props[name] = value
    return objects


def reference(value, owner_path=""):
    """/Script/Engine.Class'Package:Path' or Class'Name' (relative to the owner) to (class, path)"""
    if not isinstance(value, str):
        return None, None
    match = re.match(r"(?:/Script/[A-Za-z]+\.)?([A-Za-z0-9_]+)'([^']*)'", value)
    if not match:
        return None, None
    cls, path = match.group(1), match.group(2)
    if ":" in path:
        return cls, path.split(":", 1)[1]
    if path.startswith("/"):
        return cls, path  # an asset (material, mesh, texture)
    return cls, (owner_path + "." if owner_path else "") + path


def asset_path(value):
    """Class'/Game/Folder/Name.Name' to /Game/Folder/Name"""
    _, path = reference(value)
    return path.split(".")[0] if path and path.startswith("/") else None


# ------------------------------------------------------------------------------------------------ distributions
def number(value, default=0.0):
    return float(value) if isinstance(value, (int, float)) else default


def vec(value, default=(0.0, 0.0, 0.0)):
    if isinstance(value, dict):
        return np.array([number(value.get("X"), default[0]), number(value.get("Y"), default[1]), number(value.get("Z"), default[2])])
    return np.array(default, dtype=float)


class Distribution:
    """A raw distribution property of a module (Lifetime=(Distribution=..., ...)) evaluated from its object. Values
    are (low, high) pairs of floats or 3 vectors at a relative time"""

    def __init__(self, objects, module, prop, vector, default=0.0):
        self.vector = vector
        self.kind = "constant"
        zero = np.zeros(3) if vector else 0.0
        if vector and np.ndim(default) == 0:
            default = (default, default, default)
        self.low = self.high = np.array(default, dtype=float) if vector else float(default)
        self.points = []
        self.present = False
        raw = module.get(prop) if module else None
        if not isinstance(raw, dict):
            return
        _, path = reference(raw.get("Distribution"), module.path)
        dist = objects.get(path) if path else None
        if dist is None:
            # Only the baked range is known
            if vector:
                if "MinValueVec" in raw or "MaxValueVec" in raw:
                    self.low, self.high = vec(raw.get("MinValueVec")), vec(raw.get("MaxValueVec"))
                elif "MinValue" in raw or "MaxValue" in raw:
                    self.low, self.high = np.full(3, number(raw.get("MinValue"))), np.full(3, number(raw.get("MaxValue")))
            elif "MinValue" in raw or "MaxValue" in raw:
                self.low, self.high = number(raw.get("MinValue")), number(raw.get("MaxValue"))
            self.present = "MinValue" in raw or "MaxValue" in raw or "MinValueVec" in raw
            return
        self.present = True
        cls = dist.cls or ""
        convert = vec if vector else number
        # Fields equal to the distribution's archetype are left out of the T3D (a module's default subobject may
        # hold 9, not 0). The raw property's baked range has them
        if vector:
            baked_low, baked_high = vec(raw.get("MinValueVec")), vec(raw.get("MaxValueVec"))
        else:
            baked_low, baked_high = number(raw.get("MinValue")), number(raw.get("MaxValue"))
        if cls.endswith("Constant"):
            self.low = self.high = convert(dist.get("Constant")) if "Constant" in dist.props else baked_low
        elif cls.endswith("Uniform"):
            self.low = convert(dist.get("Min")) if "Min" in dist.props else baked_low
            self.high = convert(dist.get("Max")) if "Max" in dist.props else baked_high
        elif cls.endswith("ConstantCurve") or cls.endswith("UniformCurve"):
            self.kind = "curve"
            curve = dist.get("ConstantCurve")
            points = curve.get("Points", []) if isinstance(curve, dict) else []
            uniform = cls.endswith("UniformCurve")
            for point in points if isinstance(points, list) else []:
                point = point if isinstance(point, dict) else {}
                t = number(point.get("InVal"))
                out = point.get("OutVal")
                if uniform:
                    if vector:
                        out = out if isinstance(out, dict) else {}
                        low, high = vec(out.get("v1")), vec(out.get("v2"))
                    else:
                        out = out if isinstance(out, dict) else {}
                        low, high = number(out.get("X")), number(out.get("Y"))
                else:
                    low = high = convert(out)
                self.points.append((t, low, high))
            self.points.sort(key=lambda p: p[0])
            if not self.points:
                self.kind = "constant"
                self.low = self.high = zero
        elif "ParticleParameter" in cls:
            # Set by gameplay code in Unreal, its default output
            if vector:
                self.low = self.high = vec(dist.get("Constant"), (1.0, 1.0, 1.0))
            else:
                self.low = self.high = number(dist.get("Constant"), 1.0)
        else:
            self.low = self.high = zero

    def at(self, t):
        if self.kind != "curve":
            return self.low, self.high
        points = self.points
        if t <= points[0][0]:
            return points[0][1], points[0][2]
        for (t0, l0, h0), (t1, l1, h1) in zip(points, points[1:]):
            if t <= t1:
                f = (t - t0) / (t1 - t0) if t1 > t0 else 0.0
                return l0 + (l1 - l0) * f, h0 + (h1 - h0) * f
        return points[-1][1], points[-1][2]

    def mean(self, t=0.0):
        low, high = self.at(t)
        return (low + high) * 0.5

    def keys(self):
        return [p[0] for p in self.points] if self.kind == "curve" else [0.0]

    def average_over(self):
        """Mean value over relative time 0..1 (spawn rate curves over the emitter's duration)"""
        if self.kind != "curve":
            return self.mean()
        samples = [self.mean(i / 16.0) for i in range(17)]
        return sum(samples) / len(samples)


# ------------------------------------------------------------------------------------------------ space
# ------------------------------------------------------------------------------------------------ materials
SKIP_INPUTS = {"Coordinates", "UVs", "FadeDistance", "Exponent", "Time", "Speed", "Coordinate", "Position", "TextureObject"}
CHANNEL = {0: "rgb", 1: "r", 2: "g", 3: "b", 4: "a"}


def analyze_material(text, parameter_textures=None):
    """Which texture (and channel) gives a particle material its color and its opacity, its blend mode, shading
    model and depth fade distance, from the material's T3D graph"""
    objects = parse_t3d(text)
    root = objects.get("") or next(iter(objects.values()))
    # UE5 keeps the graph's outputs (BaseColor, Opacity...) on the MaterialEditorOnlyData subobject
    for obj in objects.values():
        if obj.cls == "MaterialEditorOnlyData":
            merged = T3DObject(root.path, root.cls)
            merged.props = dict(root.props, **obj.props)
            root = merged
            break
    parameter_textures = parameter_textures or {}
    info = {"blend": "translucent", "lit": True, "foliage": False, "fade": 0.0, "color": None, "alpha": None, "emissive_scale": 1.0}
    blend = str(root.get("BlendMode", "BLEND_Opaque"))
    info["blend"] = {"BLEND_Translucent": "translucent", "BLEND_Additive": "additive", "BLEND_Masked": "masked",
                     "BLEND_Modulate": "translucent", "BLEND_AlphaComposite": "translucent"}.get(blend, "opaque")
    shading = str(root.get("ShadingModel", "MSM_DefaultLit"))
    info["lit"] = shading != "MSM_Unlit"
    info["foliage"] = "Foliage" in shading or "Subsurface" in shading
    info["distortion"] = isinstance(root.get("Refraction"), dict) and "Expression" in root.get("Refraction", {})

    def texture_of(node):
        texture = node.get("Texture")
        name = node.get("ParameterName")
        if isinstance(name, str) and name in parameter_textures:
            return parameter_textures[name]
        return asset_path(texture)

    def trace(edge, owner_path, channel=None, depth=0, seen=None):
        """Texture samples feeding an input edge, as (texture, channel). Follows value inputs, not UVs"""
        seen = seen if seen is not None else set()
        if not isinstance(edge, dict) or depth > 40:
            return []
        _, path = reference(edge.get("Expression"), "")
        node = objects.get(path) if path else None
        if node is None or path in seen:
            return []
        seen.add(path)
        index = int(number(edge.get("OutputIndex"), 0))
        cls = node.cls or ""
        found = []
        if cls in ("MaterialExpressionTextureSample", "MaterialExpressionTextureSampleParameter2D",
                   "MaterialExpressionParticleSubUV", "MaterialExpressionTextureSampleParameterSubUV"):
            texture = texture_of(node)
            # Normal maps feed refraction and distortion, never the color
            if texture and not re.search(r"(_N|_NM|Normal)[A-Za-z]?$|Normal_", texture.split("/")[-1]):
                found.append((texture, channel or CHANNEL.get(index, "rgb"), "SubUV" in cls))
            return found
        if cls == "MaterialExpressionComponentMask":
            for c in "RGBA":
                if node.get(c) in ("True", True, 1.0):
                    channel = channel or c.lower()
                    break
        if cls == "MaterialExpressionDepthFade":
            info["fade"] = max(info["fade"], number(node.get("FadeDistanceDefault"), 100.0) / 100.0)
        for key, value in node.props.items():
            if key in SKIP_INPUTS or not isinstance(value, dict) or "Expression" not in value:
                continue
            found += trace(value, owner_path, channel, depth + 1, seen)
        return found

    color_edges = [root.get("EmissiveColor"), root.get("BaseColor")] if not info["lit"] else [root.get("BaseColor"), root.get("EmissiveColor")]
    for edge in color_edges:
        found = trace(edge, "")
        if found:
            # The flip book (ParticleSubUV) first, it is what the emitter's sheet settings animate, then a full
            # color sample, a single channel (a grey mask used as color) last
            best = min(found, key=lambda f: (not f[2], f[1] != "rgb"))
            info["color"] = best[:2]
            break
    for edge in (root.get("Opacity"), root.get("OpacityMask")):
        found = trace(edge, "")
        if found:
            best = min(found, key=lambda f: (not f[2], f[1] == "rgb"))
            info["alpha"] = (best[0], best[1] if best[1] != "rgb" else "r")
            break
    # Depth fade connected anywhere
    for node in objects.values():
        if node.cls == "MaterialExpressionDepthFade" and info["fade"] == 0.0:
            info["fade"] = number(node.get("FadeDistanceDefault"), 100.0) / 100.0
    return info


# ------------------------------------------------------------------------------------------------ emitters
def module_list(objects, lod):
    modules = []
    for value in lod.array("Modules"):
        cls, path = reference(value, "")
        module = objects.get(path)
        if module is None:
            continue
        module.cls = module.cls or cls
        if module.get("bEnabled") in ("False", False):
            continue
        modules.append(module)
    return modules


def material_textures(text):
    """Every texture a material's graph samples"""
    return sorted(set(asset_path(m) for m in re.findall(r"Texture2D'[^']+'", text)) - {None})


def dynamic_parameters(text):
    """Material -> the average of each Parameter Dynamic value of the first emitter drawing with it (the bake's
    stand in for per particle values)"""
    objects = parse_t3d(text)
    root = objects.get("")
    found = {}
    for value in root.array("Emitters") if root else []:
        _, path = reference(value, "")
        emitter = objects.get(path)
        lods = emitter.array("LODLevels") if emitter else []
        if not lods:
            continue
        _, lod_path = reference(lods[0], emitter.path)
        lod = objects.get(lod_path)
        if lod is None:
            continue
        _, required_path = reference(lod.get("RequiredModule"), "")
        required = objects.get(required_path)
        material = asset_path(required.get("Material")) if required else None
        if not material or material in found:
            continue
        for module in module_list(objects, lod):
            if (module.cls or "") != "ParticleModuleParameterDynamic":
                continue
            values = []
            for entry in module.array("DynamicParams")[:4]:
                holder = T3DObject(module.path, None)
                holder.props = {"Value": entry.get("ParamValue") if isinstance(entry, dict) else None}
                values.append(float(Distribution(objects, holder, "Value", False).average_over()))
            while len(values) < 4:
                values.append(0.0)
            found[material] = values
            break
    return found
