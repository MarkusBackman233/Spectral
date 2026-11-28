"""Translates an Unreal particle material's graph into a Spectral particle shader (SpectralParticle.hlsli).

material_bake.py evaluates a graph once into a texture, which freezes everything that moves: time, panners,
per particle randoms, dynamic parameters, refraction. This writes the graph as HLSL instead, node for node, so it
runs per pixel like in Unreal:

- every node is one float4 local (scalars are replicated, like Unreal's scalar x vector), output pins pick channels
- textures become `Texture2D` slots of the shader (the material file names the project's copies), normal maps are
  decoded to -1..1 with z rebuilt, sRGB textures are linearized
- ScalarParameter / VectorParameter become `cbuffer Material` values (material instances set them in the .material)
- Unreal units are centimeters: world positions and depths are scaled by 100 where the graph reads them
- Refraction (index of refraction) offsets the scene behind the card along the graph's normal

`translate(text, parameters, srgb)` returns a dict with the source, the textures (slot -> Unreal texture path),
whether it refracts and the nodes it didn't know (they evaluate to 1). `needs_shader(text)` says whether a material
has anything a baked texture loses. Used by unreal_import.py (step "particles").
"""
import re

import cascade

MOVING = {"Time", "Panner", "ParticleRandom", "Sine", "DynamicParameter", "CustomRotator", "Rotator", "PixelDepth",
          "WorldPosition", "ParticleSpeed", "ParticlePositionWS", "Fresnel", "CameraPositionWS"}
NORMAL_NAME = re.compile(r"(_N|_NM|Normal)[A-Za-z]?$|Normal_", re.I)


def needs_shader(text):
    objects = cascade.parse_t3d(text)
    root = _root(objects)
    if isinstance(root.get("Refraction"), dict) and "Expression" in root.get("Refraction", {}):
        return True
    for obj in objects.values():
        cls = (obj.cls or "").replace("MaterialExpression", "")
        if cls in MOVING:
            return True
        if cls == "MaterialFunctionCall" and "Rotator" in str(obj.get("MaterialFunction", "")):
            return True
    return False


def _root(objects):
    root = objects.get("") or next(iter(objects.values()))
    for obj in objects.values():
        if obj.cls == "MaterialEditorOnlyData":
            merged = cascade.T3DObject(root.path, root.cls)
            merged.props = dict(root.props, **obj.props)
            return merged
    return root


def identifier(name, used):
    base = re.sub(r"[^A-Za-z0-9_]", "_", str(name)) or "Value"
    if base[0].isdigit():
        base = "_" + base
    result, n = base, 1
    while result in used:
        n += 1
        result = "{}_{}".format(base, n)
    used.add(result)
    return result


def f(value):
    return "{:.6g}".format(float(value)) if "." in "{:.6g}".format(float(value)) or "e" in "{:.6g}".format(float(value)) else "{:.6g}.0".format(float(value))


class Translator:
    def __init__(self, text, parameters, srgb):
        """parameters: material instance overrides (name -> texture path / scalar / [r, g, b, a]). srgb: texture -> bool"""
        self.objects = cascade.parse_t3d(text)
        self.root = _root(self.objects)
        self.parameters = parameters or {}
        self.srgb = srgb or {}
        self.lines = []
        self.done = {}
        self.names = set()
        self.textures = {}      # slot -> texture path
        self.texture_slots = {}  # texture path -> slot
        self.values = []        # (name, components, default)
        self.value_names = {}   # Unreal parameter name -> HLSL name
        self.unknown = set()
        self.counter = 0

    # ---------------------------------------------------------------- helpers
    def local(self, expression):
        self.counter += 1
        name = "n{}".format(self.counter)
        self.lines.append("    float4 {} = {};".format(name, expression))
        return name

    @staticmethod
    def splat(expression):
        return "({}).xxxx".format(expression)

    @staticmethod
    def const(*values):
        values = list(values) + [values[-1]] * (4 - len(values))
        return "float4({})".format(", ".join(f(v) for v in values[:4]))

    def texture(self, path):
        if path not in self.texture_slots:
            slot = identifier(str(path).split("/")[-1], self.names)
            self.texture_slots[path] = slot
            self.textures[slot] = path
        return self.texture_slots[path]

    def parameter(self, name, components, default):
        if name not in self.value_names:
            hlsl = identifier(name, self.names)
            self.value_names[name] = hlsl
            self.values.append((hlsl, components, default))
        hlsl = self.value_names[name]
        return self.splat(hlsl) if components == 1 else hlsl

    def edge(self, value, default):
        """An input pin: the connected node's value (with the output pin and channel mask applied), else default"""
        if not isinstance(value, dict) or "Expression" not in value:
            return default
        _, path = cascade.reference(value.get("Expression"), "")
        node = self.objects.get(path)
        if node is None:
            return default
        index = int(cascade.number(value.get("OutputIndex"), 0))
        result = self.node(node, index)
        if value.get("Mask") in (1, 1.0, "1", True, "True"):
            picked = [c for c, k in zip("xyzw", ("MaskR", "MaskG", "MaskB", "MaskA")) if value.get(k) in (1, 1.0, "1", True, "True")]
            if picked and len(picked) < 4:
                swizzle = "".join(picked) + picked[-1] * (4 - len(picked))
                if len(picked) == 1:
                    swizzle = picked[0] * 4
                result = "{}.{}".format(result, swizzle)
        return result

    def node(self, node, index=0):
        key = (node.path, index)
        if key in self.done:
            return self.done[key]
        self.done[key] = self.const(1.0)  # cycles
        value = self.evaluate(node, index)
        name = self.local(value) if not re.fullmatch(r"n\d+", value) else value
        self.done[key] = name
        return name

    def pin(self, base, index, rgb_first=True):
        """Texture / particle color style pins: 0 = rgb, 1..4 = r, g, b, a, 5 = rgba"""
        if index == 0 and rgb_first:
            return "float4({0}.rgb, 1.0)".format(base)
        if 1 <= index <= 4:
            return "{}.{}".format(base, "xyzw"[index - 1] * 4)
        return base

    # ---------------------------------------------------------------- nodes
    def evaluate(self, node, index):
        cls = (node.cls or "").replace("MaterialExpression", "")
        get = node.get
        number = cascade.number
        uv = "float4(p.UV, 0.0, 1.0)"

        def binary(op, const_a, const_b):
            a = self.edge(get("A"), self.splat(f(number(get("ConstA"), const_a))))
            b = self.edge(get("B"), self.splat(f(number(get("ConstB"), const_b))))
            return op.format(a, b)

        if cls == "Multiply":
            return binary("{} * {}", 0.0, 1.0)
        if cls == "Add":
            return binary("{} + {}", 0.0, 1.0)
        if cls == "Subtract":
            return binary("{} - {}", 1.0, 1.0)
        if cls == "Divide":
            return binary("{} / SafeDivisor({})", 1.0, 2.0)
        if cls == "Constant":
            return self.splat(f(number(get("R"), 0.0)))
        if cls == "Constant2Vector":
            return self.const(number(get("R"), 0.0), number(get("G"), 0.0), 0.0, 0.0)
        if cls in ("Constant3Vector", "Constant4Vector"):
            c = get("Constant") if isinstance(get("Constant"), dict) else {}
            return self.const(number(c.get("R"), 0.0), number(c.get("G"), 0.0), number(c.get("B"), 0.0), number(c.get("A"), 1.0))
        if cls == "ScalarParameter":
            name = get("ParameterName") or "Scalar"
            value = self.parameters.get(name)
            default = float(value) if isinstance(value, (int, float)) else number(get("DefaultValue"), 0.0)
            return self.parameter(name, 1, [default])
        if cls == "VectorParameter":
            name = get("ParameterName") or "Vector"
            value = self.parameters.get(name)
            c = get("DefaultValue") if isinstance(get("DefaultValue"), dict) else {}
            default = list(value) if isinstance(value, list) else [number(c.get(k), 0.0) for k in "RGBA"]
            value = self.parameter(name, 4, default)
            return self.pin(value, index) if index else value
        if cls in ("TextureSample", "TextureSampleParameter2D", "ParticleSubUV", "TextureSampleParameterSubUV"):
            texture = cascade.asset_path(get("Texture"))
            name = get("ParameterName")
            if isinstance(name, str) and isinstance(self.parameters.get(name), str):
                texture = self.parameters[name]
            if not texture:
                self.unknown.add("texture sample without a texture")
                return self.const(1.0)
            slot = self.texture(texture)
            coordinates = self.edge(get("Coordinates"), None)
            if coordinates is None:
                sample = "SampleSheet({}, p)".format(slot)
            else:
                sample = "{}.Sample(ParticleSampler, ({}).xy)".format(slot, coordinates)
            if NORMAL_NAME.search(str(texture).split("/")[-1]):
                sample = "DecodeNormalMap({})".format(sample)
            elif self.srgb.get(texture, True):
                sample = "LinearTexel({})".format(sample)
            base = self.local(sample)
            return self.pin(base, index)
        if cls == "TextureCoordinate":
            return "{} * {}".format(uv, self.const(number(get("UTiling"), 1.0), number(get("VTiling"), 1.0), 1.0, 1.0))
        if cls == "ParticleColor":
            return self.pin("p.Color", index)
        if cls == "DynamicParameter":
            return "p.Dynamic.{}".format("xyzw"[min(max(index, 0), 3)] * 4)
        if cls == "ParticleRandom":
            return self.splat("p.Random")
        if cls == "Time":
            if get("bOverride_Period") in ("True", True) and number(get("Period"), 0.0) > 0.0:
                return self.splat("fmod(p.Time, {})".format(f(number(get("Period"), 1.0))))
            return self.splat("p.Time")
        if cls == "Panner":
            coordinate = self.edge(get("Coordinate"), uv)
            time = self.edge(get("Time"), self.splat("p.Time"))
            speed = self.edge(get("Speed"), self.const(number(get("SpeedX"), 0.0), number(get("SpeedY"), 0.0), 0.0, 0.0))
            fraction = "frac" if get("bFractionalPart") in ("True", True) else ""
            return "float4({}(({}).xy + ({}).x * ({}).xy), 0.0, 1.0)".format(fraction, coordinate, time, speed)
        if cls == "Sine":
            period = number(get("Period"), 1.0)
            x = self.edge(get("Input"), self.splat("0.0"))
            return "sin({} * {})".format(x, f(6.283185307 / period if period > 0 else 1.0))
        if cls == "Cosine":
            period = number(get("Period"), 1.0)
            x = self.edge(get("Input"), self.splat("0.0"))
            return "cos({} * {})".format(x, f(6.283185307 / period if period > 0 else 1.0))
        if cls == "Power":
            base = self.edge(get("Base"), self.splat("0.0"))
            exponent = self.edge(get("Exponent"), self.splat(f(number(get("ConstExponent"), 2.0))))
            return "pow(max({}, 0.0), {})".format(base, exponent)
        if cls == "Clamp":
            x = self.edge(get("Input"), self.splat("0.0"))
            low = self.edge(get("Min"), self.splat(f(number(get("MinDefault"), 0.0))))
            high = self.edge(get("Max"), self.splat(f(number(get("MaxDefault"), 1.0))))
            return "clamp({}, {}, {})".format(x, low, high)
        if cls == "Saturate":
            return "saturate({})".format(self.edge(get("Input"), self.splat("0.0")))
        if cls == "OneMinus":
            return "1.0 - {}".format(self.edge(get("Input"), self.splat("0.0")))
        if cls == "Abs":
            return "abs({})".format(self.edge(get("Input"), self.splat("0.0")))
        if cls == "Frac":
            return "frac({})".format(self.edge(get("Input"), self.splat("0.0")))
        if cls in ("Max", "Min"):
            return binary(cls.lower() + "({}, {})", 0.0, 1.0)
        if cls == "LinearInterpolate":
            a = self.edge(get("A"), self.splat(f(number(get("ConstA"), 0.0))))
            b = self.edge(get("B"), self.splat(f(number(get("ConstB"), 1.0))))
            t = self.edge(get("Alpha"), self.splat(f(number(get("ConstAlpha"), 0.5))))
            return "lerp({}, {}, ({}).x)".format(a, b, t)
        if cls == "ComponentMask":
            x = self.edge(get("Input"), self.splat("0.0"))
            picked = [c for c, k in zip("xyzw", "RGBA") if get(k) in ("True", True, 1.0)]
            if not picked:
                return x
            return "{}.{}".format(x, "".join(picked) + picked[-1] * (4 - len(picked)) if len(picked) > 1 else picked[0] * 4)
        if cls == "AppendVector":
            a = self.edge(get("A"), self.splat("0.0"))
            b = self.edge(get("B"), self.splat("0.0"))
            # Without knowing A's width: Unreal's common use is two scalars or float2 + scalar
            return "float4(({}).x, ({}).x, ({}).y, 1.0)".format(a, b, b)
        if cls == "ConstantBiasScale":
            x = self.edge(get("Input"), self.splat("0.0"))
            return "({} + {}) * {}".format(x, f(number(get("Bias"), 1.0)), f(number(get("Scale"), 0.5)))
        if cls == "DepthFade":
            opacity = self.edge(get("InOpacity"), self.splat(f(number(get("OpacityDefault"), 1.0))))
            distance = self.edge(get("FadeDistance"), self.splat(f(number(get("FadeDistanceDefault"), 100.0))))
            return "{} * DepthFadeFactor(p, ({}).x * 0.01)".format(opacity, distance)
        if cls == "DeriveNormalZ":
            x = self.edge(get("InXY"), self.splat("0.0"))
            return "float4(({0}).xy, sqrt(saturate(1.0 - dot(({0}).xy, ({0}).xy))), 1.0)".format(x)
        if cls == "SphereMask":
            a = self.edge(get("A"), uv)
            b = self.edge(get("B"), self.const(0.5, 0.5, 0.0, 0.0))
            radius = self.edge(get("Radius"), self.splat(f(number(get("AttenuationRadius"), 256.0))))
            hardness = self.edge(get("Hardness"), self.splat(f(number(get("HardnessPercent"), 100.0))))
            return self.splat("SphereMask(({}).xy, ({}).xy, ({}).x, ({}).x)".format(a, b, radius, hardness))
        if cls == "PixelDepth":
            return self.splat("distance(ParticleCamera.xyz, p.WorldPosition) * 100.0")
        if cls in ("WorldPosition", "ParticlePositionWS"):
            return "float4(p.WorldPosition * 100.0, 1.0)"
        if cls == "CameraPositionWS":
            return "float4(ParticleCamera.xyz * 100.0, 1.0)"
        if cls == "VertexNormalWS":
            return "float4(p.Normal, 0.0)"
        if cls == "Fresnel":
            exponent = self.edge(get("ExponentIn"), self.splat(f(number(get("Exponent"), 5.0))))
            fraction = self.edge(get("BaseReflectFractionIn"), self.splat(f(number(get("BaseReflectFraction"), 0.04))))
            return self.splat("FresnelFactor(p, ({}).x, ({}).x)".format(exponent, fraction))
        if cls == "ParticleMotionBlurFade":
            return self.const(1.0)
        if cls in ("ParticleSpeed", "ObjectOrientation", "RotateAboutAxis"):
            if cls == "ObjectOrientation":
                return self.const(0.0, 0.0, 1.0, 0.0)
            return self.const(0.0)
        if cls == "MaterialFunctionCall":
            return self.function(node, index)
        self.unknown.add(cls)
        return self.const(1.0)

    def function(self, node, index):
        function = str(node.get("MaterialFunction", "")).split(".")[-1].strip("'\"")
        inputs = {}
        for entry in (node.get("FunctionInputs") or {}).values():
            if isinstance(entry, dict) and isinstance(entry.get("Input"), dict):
                pin = entry["Input"]
                inputs[pin.get("InputName", "")] = self.edge(pin, None)
        uv = "float4(p.UV, 0.0, 1.0)"

        def arg(name, default):
            return inputs.get(name) or default

        if function == "SphereGradient-2D":
            value = "SphereGradient2D(({}).xy, ({}).xy, ({}).x)".format(arg("UVs", uv), arg("CenterPosition", self.const(0.5, 0.5, 0.0, 0.0)), arg("Radius", self.splat("0.5")))
            return self.splat(value) if index == 0 else self.splat("{} * {}".format(value, "2.0" if index == 1 else "1.0"))
        if function == "RadialGradientExponential":
            return self.splat("RadialGradientExponential(({}).xy, ({}).xy, ({}).x, ({}).x, {})".format(
                arg("UVs", uv), arg("CenterPosition", self.const(0.5, 0.5, 0.0, 0.0)), arg("Radius", self.splat("0.5")),
                arg("Density", self.splat("2.33")), "true" if "Invert" in inputs and inputs["Invert"] else "false"))
        if function == "CustomRotator":
            return "float4(RotateUV(({}).xy, ({}).xy, ({}).x), 0.0, 1.0)".format(
                arg("UVs", uv), arg("Rotation Center", self.const(0.5, 0.5, 0.0, 0.0)), arg("Rotation Angle (0-1)", self.splat("0.0")))
        self.unknown.add("function " + function)
        return self.const(0.0) if "WorldPositionOffset" in str(node.get("MaterialFunction", "")) or "Wind" in function else self.const(1.0)

    # ---------------------------------------------------------------- outputs
    def output(self, name):
        value = self.root.get(name)
        return self.edge(value, None) if isinstance(value, dict) else None

    def translate(self):
        root = self.root
        shading = str(root.get("ShadingModel", "MSM_DefaultLit"))
        lit = shading != "MSM_Unlit"
        blend = str(root.get("BlendMode", "BLEND_Opaque"))
        emissive = self.output("EmissiveColor")
        base = self.output("BaseColor") if lit else None
        opacity = self.output("Opacity") if blend not in ("BLEND_Opaque", "BLEND_Masked") else self.output("OpacityMask")
        refraction = self.output("Refraction")
        normal = self.output("Normal") if refraction else None

        body = list(self.lines)
        lines = ["    ParticleSurface s = DefaultParticleSurface(p);"] + body
        lines.append("    s.Color = {};".format("({}).rgb".format(base) if base else ("0.0" if not lit else "1.0")))
        lines.append("    s.Emission = {};".format("({}).rgb".format(emissive) if emissive else "0.0"))
        lines.append("    s.Opacity = {};".format("({}).x".format(opacity) if opacity else "1.0"))
        if refraction:
            lines.append("    // Refraction: the scene behind, moved along the normal by the index of refraction")
            lines.append("    s = Refract(p, s, ({}).xyz, ({}).x);".format(normal or "float4(0.0, 0.0, 1.0, 0.0)", refraction))
        lines.append("    return s;")

        out = ["// Translated from the Unreal material graph by Tools/UnrealImport/material_hlsl.py", '#include "SpectralParticle.hlsli"', ""]
        # Explicit registers: the pass variants include different headers, the slots must not move between them
        for i, slot in enumerate(self.textures):
            out.append("Texture2D {} : register(t{});".format(slot, i))
        if self.values:
            out.append("cbuffer Material : register(b2)")
            out.append("{")
            for hlsl, components, default in self.values:
                kind = "float" if components == 1 else "float4"
                values = ", ".join(f(v) for v in (default + [0.0] * 4)[:components])
                out.append("    {} {} = {};".format(kind, hlsl, values if components == 1 else "float4({})".format(values)))
            out.append("};")
        out += ["", "ParticleSurface ParticleMain(ParticleInput p)", "{"] + lines + ["}", ""]
        return {"source": "\n".join(out), "textures": dict(self.textures), "refraction": refraction is not None,
                "lit": lit, "unknown": sorted(self.unknown), "parameters": [(h, c, d) for h, c, d in self.values]}


def translate(text, parameters=None, srgb=None):
    translator = Translator(text, parameters, srgb)
    # Outputs first: their nodes become the locals, translate() then writes them in order
    for name in ("EmissiveColor", "BaseColor", "Opacity", "OpacityMask", "Refraction", "Normal"):
        translator.output(name)
    return translator.translate()


if __name__ == "__main__":
    import sys
    result = translate(open(sys.argv[1], encoding="utf-8", errors="replace").read())
    print(result["source"])
    print("// textures:", result["textures"], "unknown:", result["unknown"])
