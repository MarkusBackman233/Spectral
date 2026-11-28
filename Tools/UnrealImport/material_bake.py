"""Bakes an Unreal particle material's graph into one RGBA texture for Spectral's particle shader.

Spectral draws a particle as texture * particle color (rgb) and texture alpha * particle alpha. Unreal particle
materials do more: multiply the emissive by parameters (sparks x1000), shape the opacity with powers and clamps,
mix several textures, offset UVs. This evaluates the material's graph numerically over the whole texture (every
pixel of the flip book at once, numpy), with the particle color as white and alpha 1, the time at 0 and per particle
inputs (random, dynamic parameters) at their average, and stores:

- rgb: the color output (emissive for unlit materials, base color + emissive for lit ones), divided by its bright
  level, which becomes `scale` (an HDR multiplier the converter folds into the emitter's Intensity),
- alpha: the opacity output.

Nodes it doesn't know evaluate to 1 and are listed in `unknown`. Used by unreal_import.py (step "particles").
"""
import math
import os
import re

import numpy as np
from PIL import Image

import cascade

CHANNELS = {"R": 0, "G": 1, "B": 2, "A": 3}


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(c):
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1.0 / 2.4) - 0.055)


class Graph:
    def __init__(self, text, size, textures, srgb, parameters, dynamic):
        """text: the material's T3D. size: (width, height) evaluated. textures: texture path -> image file.
        srgb: texture path -> bool. parameters: name -> texture path / scalar / vector overrides (instances).
        dynamic: the four dynamic parameter values (emitter averages)"""
        self.objects = cascade.parse_t3d(text)
        root = self.objects.get("") or next(iter(self.objects.values()))
        for obj in self.objects.values():
            if obj.cls == "MaterialEditorOnlyData":
                merged = cascade.T3DObject(root.path, root.cls)
                merged.props = dict(root.props, **obj.props)
                root = merged
                break
        self.root = root
        self.width, self.height = size
        self.textures = textures
        self.srgb = srgb
        self.parameters = parameters
        self.dynamic = dynamic
        self.alpha = 1.0
        self.cache = {}
        self.images = {}
        self.unknown = set()
        v, u = np.meshgrid((np.arange(self.height) + 0.5) / self.height, (np.arange(self.width) + 0.5) / self.width, indexing="ij")
        self.uv = np.stack([u, v, np.zeros_like(u), np.ones_like(u)], axis=-1).astype(np.float32)

    # ---------------------------------------------------------------- values are (h, w, 4) arrays or 4 vectors
    def constant(self, *values):
        values = list(values) + [values[-1]] * (4 - len(values)) if len(values) < 4 else list(values[:4])
        return np.array(values, dtype=np.float32)

    def scalar(self, value):
        return self.constant(float(value))

    def image(self, path):
        if path not in self.images:
            file = self.textures.get(path)
            if not file:
                self.images[path] = None
                return None
            if file.endswith(".exr"):
                os.environ["OPENCV_IO_ENABLE_OPENEXR"] = "1"
                import cv2
                data = cv2.imread(file, cv2.IMREAD_UNCHANGED).astype(np.float32)
                if data.ndim == 2:
                    data = np.dstack([data] * 3 + [np.ones_like(data)])
                elif data.shape[-1] == 3:
                    data = np.dstack([data[..., [2, 1, 0]], np.ones(data.shape[:2], np.float32)])
                else:
                    data = data[..., [2, 1, 0, 3]]
            else:
                picture = Image.open(file)
                if picture.mode in ("I;16", "I;16B", "I"):
                    picture = Image.fromarray((np.asarray(picture).astype(np.float32) / 257.0).astype(np.uint8), "L")
                data = np.asarray(picture.convert("RGBA")).astype(np.float32) / 255.0
                if self.srgb.get(path, True):
                    data[..., :3] = srgb_to_linear(data[..., :3])
            self.images[path] = data
        return self.images[path]

    def sample(self, path, uv):
        data = self.image(path)
        if data is None:
            self.unknown.add("missing texture " + str(path).split("/")[-1])
            return self.scalar(1.0)
        h, w = data.shape[:2]
        uv = np.broadcast_to(uv, (self.height, self.width, 4))
        # Bilinear, wrapping
        x = uv[..., 0] * w - 0.5
        y = uv[..., 1] * h - 0.5
        x0, y0 = np.floor(x), np.floor(y)
        fx, fy = (x - x0)[..., None], (y - y0)[..., None]
        x0, y0 = x0.astype(np.int64) % w, y0.astype(np.int64) % h
        x1, y1 = (x0 + 1) % w, (y0 + 1) % h
        top = data[y0, x0] * (1 - fx) + data[y0, x1] * fx
        bottom = data[y1, x0] * (1 - fx) + data[y1, x1] * fx
        return top * (1 - fy) + bottom * fy

    # ---------------------------------------------------------------- graph
    def edge(self, value, default=None):
        """An input struct: (Expression=..., OutputIndex=n, Mask...) to a value, or the default"""
        if not isinstance(value, dict) or "Expression" not in value:
            return default
        _, path = cascade.reference(value.get("Expression"), "")
        node = self.objects.get(path)
        if node is None:
            return default
        result = self.node(node)
        index = int(cascade.number(value.get("OutputIndex"), 0))
        if index > 0:
            return np.repeat(result[..., index - 1:index], 4, axis=-1)
        return result

    def node(self, node):
        if node.path in self.cache:
            return self.cache[node.path]
        self.cache[node.path] = self.scalar(1.0)  # cycles
        value = self.evaluate(node)
        self.cache[node.path] = value
        return value

    def binary(self, node, op, const_a, const_b):
        a = self.edge(node.get("A"), self.scalar(cascade.number(node.get("ConstA"), const_a)))
        b = self.edge(node.get("B"), self.scalar(cascade.number(node.get("ConstB"), const_b)))
        return op(a, b)

    def evaluate(self, node):
        cls = (node.cls or "").replace("MaterialExpression", "")
        get = node.get
        number = cascade.number
        if cls == "Multiply":
            return self.binary(node, lambda a, b: a * b, 0.0, 1.0)
        if cls == "Add":
            return self.binary(node, lambda a, b: a + b, 0.0, 1.0)
        if cls == "Subtract":
            return self.binary(node, lambda a, b: a - b, 1.0, 1.0)
        if cls == "Divide":
            return self.binary(node, lambda a, b: a / np.where(np.abs(b) < 1e-6, 1e-6, b), 1.0, 2.0)
        if cls == "Constant":
            return self.scalar(number(get("R"), 0.0))
        if cls == "Constant2Vector":
            return self.constant(number(get("R"), 0.0), number(get("G"), 0.0), 0.0, 0.0)
        if cls in ("Constant3Vector", "Constant4Vector"):
            c = get("Constant") if isinstance(get("Constant"), dict) else {}
            return self.constant(number(c.get("R"), 0.0), number(c.get("G"), 0.0), number(c.get("B"), 0.0), number(c.get("A"), 1.0))
        if cls == "ScalarParameter":
            name = get("ParameterName")
            value = self.parameters.get(name) if isinstance(self.parameters.get(name), (int, float)) else number(get("DefaultValue"), 0.0)
            return self.scalar(value)
        if cls == "VectorParameter":
            name = get("ParameterName")
            override = self.parameters.get(name)
            if isinstance(override, list):
                return self.constant(*override)
            c = get("DefaultValue") if isinstance(get("DefaultValue"), dict) else {}
            return self.constant(number(c.get("R"), 0.0), number(c.get("G"), 0.0), number(c.get("B"), 0.0), number(c.get("A"), 0.0))
        if cls in ("TextureSample", "TextureSampleParameter2D", "ParticleSubUV", "TextureSampleParameterSubUV"):
            texture = cascade.asset_path(get("Texture"))
            name = get("ParameterName")
            if isinstance(name, str) and isinstance(self.parameters.get(name), str):
                texture = self.parameters[name]
            uv = self.edge(get("Coordinates"), self.uv)
            return self.sample(texture, uv)
        if cls == "TextureCoordinate":
            tiling = self.constant(number(get("UTiling"), 1.0), number(get("VTiling"), 1.0), 1.0, 1.0)
            return self.uv * tiling
        if cls == "ParticleColor":
            return self.constant(1.0, 1.0, 1.0, self.alpha)
        if cls == "DynamicParameter":
            if self.dynamic:
                return self.constant(*self.dynamic)
            c = get("DefaultValue") if isinstance(get("DefaultValue"), dict) else {}
            return self.constant(number(c.get("R"), 1.0), number(c.get("G"), 1.0), number(c.get("B"), 1.0), number(c.get("A"), 1.0))
        if cls == "ParticleRandom":
            return self.scalar(0.5)
        if cls in ("Time", "ParticleSpeed", "WorldPosition", "VertexNormalWS", "ObjectOrientation", "ParticlePositionWS", "RotateAboutAxis"):
            return self.scalar(0.0)
        if cls in ("ParticleMotionBlurFade",):
            return self.scalar(1.0)
        if cls == "PixelDepth":
            return self.scalar(1000.0)
        if cls == "Fresnel":
            return self.scalar(0.5)
        if cls == "Sine":
            period = number(get("Period"), 1.0)
            x = self.edge(get("Input"), self.scalar(0.0))
            return np.sin(x * (2.0 * math.pi / period if period > 0 else 1.0))
        if cls == "Power":
            base = self.edge(get("Base"), self.scalar(0.0))
            exponent = self.edge(get("Exponent"), self.scalar(number(get("ConstExponent"), 2.0)))
            return np.power(np.maximum(base, 0.0), exponent)
        if cls == "Clamp":
            x = self.edge(get("Input"), self.scalar(0.0))
            low = self.edge(get("Min"), self.scalar(number(get("MinDefault"), 0.0)))
            high = self.edge(get("Max"), self.scalar(number(get("MaxDefault"), 1.0)))
            return np.minimum(np.maximum(x, low), high)
        if cls == "Saturate":
            return np.clip(self.edge(get("Input"), self.scalar(0.0)), 0.0, 1.0)
        if cls == "OneMinus":
            return 1.0 - self.edge(get("Input"), self.scalar(0.0))
        if cls == "Abs":
            return np.abs(self.edge(get("Input"), self.scalar(0.0)))
        if cls == "LinearInterpolate":
            a = self.edge(get("A"), self.scalar(number(get("ConstA"), 0.0)))
            b = self.edge(get("B"), self.scalar(number(get("ConstB"), 1.0)))
            t = self.edge(get("Alpha"), self.scalar(number(get("ConstAlpha"), 0.5)))
            return a + (b - a) * t
        if cls == "ComponentMask":
            x = self.edge(get("Input"), self.scalar(0.0))
            picked = [i for c, i in CHANNELS.items() if get(c) in ("True", True, 1.0)]
            if not picked:
                return x
            if len(picked) == 1:
                return np.repeat(x[..., picked[0]:picked[0] + 1], 4, axis=-1)
            parts = [x[..., i:i + 1] for i in picked]
            while len(parts) < 4:
                parts.append(parts[-1])
            return np.concatenate(parts, axis=-1)
        if cls == "ConstantBiasScale":
            x = self.edge(get("Input"), self.scalar(0.0))
            return (x + number(get("Bias"), 1.0)) * number(get("Scale"), 0.5)
        if cls == "DepthFade":
            return self.edge(get("InOpacity"), self.scalar(number(get("OpacityDefault"), 1.0)))
        if cls == "Panner":
            return self.edge(get("Coordinate"), self.uv)
        if cls == "DeriveNormalZ":
            x = self.edge(get("InXY"), self.scalar(0.0))
            z = np.sqrt(np.clip(1.0 - x[..., 0:1] ** 2 - x[..., 1:2] ** 2, 0.0, 1.0))
            return np.concatenate([x[..., 0:2], z, np.ones_like(z)], axis=-1)
        if cls == "SphereMask":
            a = self.edge(get("A"), self.uv)
            b = self.edge(get("B"), self.constant(0.5, 0.5, 0.0, 0.0))
            radius = cascade.number(get("AttenuationRadius"), 256.0)
            hardness = cascade.number(get("HardnessPercent"), 100.0) / 100.0
            distance = np.linalg.norm((np.broadcast_to(a, (self.height, self.width, 4)) - b)[..., :2], axis=-1, keepdims=True)
            mask = np.clip((1.0 - distance / max(radius, 1e-6)) / max(1.0 - hardness, 1e-3), 0.0, 1.0)
            return np.repeat(mask, 4, axis=-1)
        self.unknown.add(cls)
        return self.scalar(1.0)

    def output(self, name, default):
        value = self.edge(self.root.get(name), None)
        if value is None:
            return default
        return np.broadcast_to(value, (self.height, self.width, 4)).astype(np.float32)

    def evaluate_outputs(self, lit, alpha=1.0):
        self.alpha = alpha
        self.cache = {}
        black = np.zeros((self.height, self.width, 4), np.float32)
        emissive = self.output("EmissiveColor", black)[..., :3]
        base = self.output("BaseColor", black + 1.0)[..., :3] if lit else black[..., :3]
        opacity = self.output("Opacity", None)
        if opacity is None:
            opacity = self.output("OpacityMask", black + 1.0)
        return base, emissive, np.clip(opacity[..., 0], 0.0, None)


def bake(job):
    """job: (key, t3d text, size, textures, srgb, parameters, dynamic, lit, target file). Writes the texture and
    returns (key, file name, scale, unknown nodes, alpha behaviour)"""
    key, text, size, textures, srgb, parameters, dynamic, lit, target = job
    graph = Graph(text, size, textures, srgb, parameters, dynamic)
    base, emissive, opacity = graph.evaluate_outputs(lit, 1.0)
    # How the particle's alpha acts: a plain multiply in almost every material
    _, _, half = graph.evaluate_outputs(lit, 0.5)
    covered = opacity > 0.02

    def level(values, percentile=99.5):
        peak = np.max(values, axis=-1)
        picked = peak[covered] if np.any(covered) else peak.ravel()
        return float(np.percentile(picked, percentile)) if picked.size else 0.0

    # A lit material whose emissive outshines its base color (explosions: fire inside smoke) is drawn as light,
    # Spectral's particles are either lit or emissive
    glowing = not lit or level(emissive) > level(base)
    color = base + emissive if lit else emissive
    ratio = float(np.median(half[covered] / opacity[covered])) if np.any(covered) else 0.5

    scale = level(color)
    scale = scale if scale > 1e-4 else 1.0
    # Explosions: specks thousands of times brighter than the smoke around them. With the usual gamma the smoke
    # rounded to black (scaled by the specks) or the fire lost its brightness (scaled by the smoke). A steeper
    # curve (the particle's Texture Curve, color^(2.2 x curve)) keeps both in 8 bits
    middle = level(color, 50.0)
    curve = 2.0 if middle > 0.0 and scale / middle > 30.0 else 1.0
    rgb = np.power(np.clip(color / scale, 0.0, 1.0), 1.0 / (2.2 * curve)) if curve != 1.0 else linear_to_srgb(color / scale)
    rgba = np.concatenate([rgb, np.clip(opacity, 0.0, 1.0)[..., None]], axis=-1)
    image = Image.fromarray((rgba * 255.0 + 0.5).astype(np.uint8), "RGBA")
    import unreal_import
    unreal_import.write_dds(target, unreal_import.mip_chain(image), "BC3")
    return key, os.path.basename(target), scale, sorted(graph.unknown), ratio, glowing, curve
