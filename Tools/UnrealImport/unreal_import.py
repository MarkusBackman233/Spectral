"""Imports an Unreal Engine content pack (uncooked .uasset files, e.g. a Fab download) into a Spectral project.

Unreal itself reads the .uasset files: a throwaway Unreal project links the pack's folder in (a directory junction,
the pack is only read), Unreal's Python exports FBX meshes, PNG textures and json descriptions of materials and the
map, and this script turns them into Spectral assets. See Docs/UnrealImport.md.

  python unreal_import.py --pack "<...>/data/Content/<PackName>" --project "<Spectral project folder>"

Options: --work <folder> (temporary files, default %TEMP%/SpectralUnrealImport/<PackName>), --max-size 2048,
--map <package path or 'none'> (default: the first map of the pack), --limit <n> (first n meshes, to try it out),
--steps setup,inventory,meshes,textures,materials,import,map,particles (default all), --mount <content path>, --ue <UnrealEditor-Cmd.exe>,
--spectral <Application.exe>.
"""
import argparse
import glob
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image

import cascade
import cascade_vfx
import material_bake
import material_hlsl

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.normpath(os.path.join(HERE, "..", ".."))
ALL_STEPS = ["setup", "inventory", "meshes", "textures", "materials", "import", "map", "particles"]

# Material parameter names of common Unreal packs, the first one found is used
BASE_PARAMS = ["BaseColor", "Base Color", "Albedo", "Diffuse", "Albedo A", "Color", "Texture"]
NORMAL_PARAMS = ["Normal", "Normal Map", "NormalMap", "Normal A"]
ORM_PARAMS = ["ORMH", "ORM", "ORMA", "ORMH A", "OcclusionRoughnessMetallic", "RMA"]
TINT_PARAMS = ["Base Color Tint", "Tint", "Albedo A Tint", "Albedo Tint", "Base Color", "Color", "Colour"]

MAX_SIZE = 2048
NO_COLLISION = re.compile(r"Wire|Cable|Rebar|Chain|Rope|Decal|Leaf|Leaves|Grass", re.IGNORECASE)


def log(*parts):
    print(*parts, flush=True)


# ------------------------------------------------------------------------------------------------ tools
def find_unreal():
    """UnrealEditor-Cmd.exe of the newest engine the Epic launcher installed"""
    installed = r"C:\ProgramData\Epic\UnrealEngineLauncher\LauncherInstalled.dat"
    candidates = []
    if os.path.exists(installed):
        with open(installed, encoding="utf-8") as stream:
            for entry in json.load(stream).get("InstallationList", []):
                if entry.get("AppName", "").startswith("UE_"):
                    candidates.append(entry["InstallLocation"])
    candidates += glob.glob(r"C:\Program Files\Epic Games\UE_*")
    for folder in sorted(set(candidates), reverse=True):
        exe = os.path.join(folder, "Engine", "Binaries", "Win64", "UnrealEditor-Cmd.exe")
        if os.path.exists(exe):
            return exe
    sys.exit("No Unreal Engine install found, pass --ue <UnrealEditor-Cmd.exe>")


def spectral_environment():
    """Application.exe outside Visual Studio needs the ASan runtime and LuaJIT on PATH"""
    env = dict(os.environ)
    paths = []
    msvc = sorted(glob.glob(r"C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64"))
    if msvc:
        paths.append(msvc[-1])
    paths.append(r"C:\Projects\VCLIB\LuaJIT-2.1\src")
    env["PATH"] = os.pathsep.join(paths + [env.get("PATH", "")])
    return env


def run_unreal(args, script, log_name):
    env = dict(os.environ, SPECTRAL_UE_WORK=args.work)
    log_path = os.path.join(args.work, log_name)
    command = [args.ue, args.uproject, "-run=pythonscript", "-script=" + os.path.join(HERE, script),
               "-unattended", "-nosplash", "-nop4", "-NullRHI", "-stdout", "-FullStdOutLogOutput"]
    with open(log_path, "w", encoding="utf-8", errors="replace") as stream:
        subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, env=env, check=False)
    with open(log_path, encoding="utf-8", errors="replace") as stream:
        lines = stream.read().splitlines()
    for line in lines:
        if "EXPORT DONE" in line or "INVENTORY" in line or "MAP EXPORT" in line or "EXPORT FAILED" in line or "Traceback" in line:
            if "LogInit" not in line:
                log("  unreal:", line.split("Warning: ")[-1].split("Error: ")[-1])
    if not any("Python script executed successfully" in line for line in lines):
        sys.exit("Unreal script {} failed, see {}".format(script, log_path))


def run_spectral(args, editor_script, log_name):
    command = [args.spectral, args.project, "-editorscript", editor_script, "-scriptout", os.path.join(args.work, "spectral_out")]
    with open(os.path.join(args.work, log_name), "w", encoding="utf-8", errors="replace") as stream:
        subprocess.run(command, cwd=os.path.dirname(args.spectral), stdout=stream, stderr=subprocess.STDOUT, env=spectral_environment(), check=False)


def load_json(path):
    with open(path) as stream:
        return json.load(stream)


def save_json(path, data, indent=None):
    with open(path, "w") as stream:
        json.dump(data, stream, indent=indent)


def short(path):
    return path.split(".")[0].split("/")[-1] if path else None


# ------------------------------------------------------------------------------------------------ setup
MINIMAL_SCENE = {
    "AmbientLight": [0.1, 0.1, 0.11, 1.0], "CameraDistance": 335.0, "FarDepth": 524.0, "FogColor": [0.3, 0.3, 0.32, 0.01],
    "LastCameraPosition": [0.0, 2.0, -3.0], "NearDepth": 18.0, "ShadowCameraSize": 600.0,
    "GameObjects": [{
        "Name": "Sun", "Children": [],
        "Components": [{"Attenuation": 40.0, "Color": [255, 255, 255, 255], "Name": "Light Component", "Type": 1}],
        "LocalMatrix": [1, 0, 0, 0, 0, 0.34202, 0.939693, 0, 0, -0.939693, 0.34202, 0, 10, 4, 0, 1],
        "Matrix": [1, 0, 0, 0, 0, 0.34202, 0.939693, 0, 0, -0.939693, 0.34202, 0, 10, 4, 0, 1],
    }],
}


def detect_mount(pack):
    """The content path the pack was made at (/Game/<mount>): its packages refer to each other by these paths, so the
    junction has to sit there. Read from the package names inside a few .uasset files"""
    files = glob.glob(os.path.join(pack, "**", "*.uasset"), recursive=True)[:20]
    for path in files:
        relative = os.path.splitext(os.path.relpath(path, pack))[0].replace("\\", "/")
        with open(path, "rb") as stream:
            data = stream.read()
        # The package's own name is stored in its header: /Game/<mount>/<path in the pack>. The pack's folder may have
        # been renamed on disk since (Content/VFX/Particles holding /Game/VFX/Realistic_Starter_VFX_Pack_Vol2)
        match = re.search(rb"/Game/([A-Za-z0-9_/ .-]+?)/" + re.escape(relative.encode()) + rb"(?![A-Za-z0-9_])", data)
        if match:
            return match.group(1).decode()
    return os.path.basename(pack)


def step_setup(args):
    os.makedirs(args.work, exist_ok=True)
    folder = os.path.join(args.work, "ueproject")
    os.makedirs(os.path.join(folder, "Content"), exist_ok=True)
    save_json(args.uproject, {"FileVersion": 3, "Plugins": [
        {"Name": "PythonScriptPlugin", "Enabled": True}, {"Name": "EditorScriptingUtilities", "Enabled": True}]}, 2)
    link = os.path.join(folder, "Content", *args.mount.split("/"))
    os.makedirs(os.path.dirname(link), exist_ok=True)
    if not os.path.exists(link):
        # Read only use of the pack (e.g. the Epic launcher's VaultCache), nothing in it is saved
        import _winapi
        _winapi.CreateJunction(args.pack, link)
    save_json(os.path.join(args.work, "job.json"), {"content_root": "/Game/" + args.mount, "map": args.map})

    for sub in ("Meshes", "Textures", "Materials", "Scenes"):
        os.makedirs(os.path.join(args.project, sub), exist_ok=True)
    description = os.path.join(args.project, "Project_Description.json")
    if not os.path.exists(description):
        save_json(description, {"LastScene": "Empty.json", "Name": os.path.basename(os.path.normpath(args.project))}, 4)
        save_json(os.path.join(args.project, "Scenes", "Empty.json"), dict(MINIMAL_SCENE, SceneName="Empty"), 4)
    log("setup: Unreal project", args.uproject, "-> pack", args.pack, "| Spectral project", args.project)


def remove_junction(args):
    link = os.path.join(args.work, "ueproject", "Content", *args.mount.split("/"))
    if os.path.lexists(link):
        # rmdir on a junction removes the link, never the pack's files (shutil.rmtree would follow it)
        os.rmdir(link)


# ------------------------------------------------------------------------------------------------ materials and textures
def selected_meshes(args, inventory):
    meshes = sorted(m for m, v in inventory["meshes"].items() if v["class"] == "StaticMesh")
    return meshes[:args.limit] if args.limit else meshes


def used_materials(args, inventory):
    used = {}
    for path in selected_meshes(args, inventory):
        for _, material in inventory["meshes"][path]["slots"]:
            key = material.split(".")[0] if material else None
            if key in inventory["materials"]:
                used[key] = inventory["materials"][key]
    map_path = os.path.join(args.work, "map.json")
    if os.path.exists(map_path):
        for placement in load_json(map_path)["placements"]:
            for material in placement["materials"]:
                key = material.split(".")[0] if material else None
                if key in inventory["materials"]:
                    used[key] = inventory["materials"][key]
    return used


def first(params, names):
    for name in names:
        if params.get(name):
            return params[name]
    return None


def blend_of(material):
    mode = material.get("blend_mode", "")
    return "masked" if "MASKED" in mode else "translucent" if ("TRANSLUCENT" in mode or "ADDITIVE" in mode) else "opaque"


def texture_plan(args, inventory):
    """Texture name -> role: base, basealpha (alpha is used), normal or orm. Other textures (detail, masks) aren't needed"""
    roles = {}
    for material in used_materials(args, inventory).values():
        textures = material["textures"]
        base, normal, orm = first(textures, BASE_PARAMS), first(textures, NORMAL_PARAMS), first(textures, ORM_PARAMS)
        if base and roles.get(short(base)) != "basealpha":
            # Opaque materials drop the alpha, Spectral cuts out pixels under 0.1 alpha
            roles[short(base)] = "basealpha" if blend_of(material) != "opaque" else "base"
        if normal:
            roles[short(normal)] = "normal"
        if orm:
            roles[short(orm)] = "orm"
    return roles


DXGI = {"BC1": 71, "BC3": 77, "BC5": 83}
BLOCK_BYTES = {"BC1": 8, "BC3": 16, "BC5": 16}
BCN_ARG = {"BC1": 1, "BC3": 3, "BC5": 5}


def resize_bands(image, size, method):
    # Pillow premultiplies RGBA by alpha when it resamples. Unreal exports textures that don't use alpha with
    # alpha 0, and ORMH keeps height in alpha: resized as RGBA their color went black. Every channel on its own
    return Image.merge(image.mode, [band.resize(size, method) for band in image.split()])


def encode_level(image, fmt):
    if image.width < 4 or image.height < 4:
        padded = Image.new(image.mode, (max(4, image.width), max(4, image.height)))
        padded.paste(image, (0, 0))
        image = padded
    return image.tobytes("bcn", BCN_ARG[fmt])


def write_dds(path, levels, fmt):
    # DX10 header with every mip level: Spectral's DDS loader uses the file as it is (no mip generation), and UNORM
    # formats like its PNG path (albedo is linearized in the shader)
    width, height = levels[0].size
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000
    top = max(1, (width + 3) // 4) * max(1, (height + 3) // 4) * BLOCK_BYTES[fmt]
    header = struct.pack("<4s7I", b"DDS ", 124, flags, height, width, top, 0, len(levels))
    header += struct.pack("<11I", *([0] * 11))
    header += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<5I", 0x1000 | 0x400000 | 0x8, 0, 0, 0, 0)
    header += struct.pack("<5I", DXGI[fmt], 3, 0, 1, 0)
    with open(path, "wb") as stream:
        stream.write(header)
        for level in levels:
            stream.write(encode_level(level, fmt))


def write_float_dds(path, rgba):
    """An RGBA float image (h, w, 4) as R16G16B16A16_FLOAT with every mip level: keeps HDR values and alpha (.hdr has
    no alpha, and its R32G32B32_FLOAT can't be linearly filtered on every GPU)"""
    levels = [np.asarray(rgba, np.float32)]
    while levels[-1].shape[0] > 1 or levels[-1].shape[1] > 1:
        a = levels[-1]
        h, w = max(1, a.shape[0] // 2), max(1, a.shape[1] // 2)
        a = a[:h * 2 if a.shape[0] > 1 else 1, :w * 2 if a.shape[1] > 1 else 1]
        a = a.reshape(h, a.shape[0] // h, w, a.shape[1] // w, 4).mean(axis=(1, 3))
        levels.append(a)
    height, width = levels[0].shape[:2]
    flags = 0x1 | 0x2 | 0x4 | 0x8 | 0x1000 | 0x20000
    header = struct.pack("<4s7I", b"DDS ", 124, flags, height, width, width * 8, 0, len(levels))
    header += struct.pack("<11I", *([0] * 11))
    header += struct.pack("<2I4s5I", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<5I", 0x1000 | 0x400000 | 0x8, 0, 0, 0, 0)
    header += struct.pack("<5I", 10, 3, 0, 1, 0)  # DXGI_FORMAT_R16G16B16A16_FLOAT, 2D
    with open(path, "wb") as stream:
        stream.write(header)
        for level in levels:
            stream.write(np.clip(level, -65000.0, 65000.0).astype("<f2").tobytes())


def renormalize(image):
    array = np.asarray(image).astype(np.float32) / 127.5 - 1.0
    x, y = array[..., 0], array[..., 1]
    vector = np.stack([x, y, np.sqrt(np.clip(1.0 - x * x - y * y, 0.0, 1.0))], axis=-1)
    vector /= np.maximum(np.linalg.norm(vector, axis=-1, keepdims=True), 1e-6)
    return Image.fromarray(np.clip((vector + 1.0) * 127.5 + 0.5, 0, 255).astype(np.uint8), "RGB")


def mip_chain(image, normal=False):
    levels = [image]
    while levels[-1].width > 1 or levels[-1].height > 1:
        current = levels[-1]
        level = resize_bands(current, (max(1, current.width // 2), max(1, current.height // 2)), Image.BOX)
        levels.append(renormalize(level) if normal else level)
    return levels


def convert_texture(job):
    name, role, source, target_folder, max_size = job
    image = Image.open(source)
    if image.mode in ("I;16", "I;16B", "I"):
        image = Image.fromarray((np.asarray(image).astype(np.float32) / 257.0).astype(np.uint8), "L")
    image = image.convert("RGBA")
    if max(image.size) > max_size:
        scale = max_size / max(image.size)
        image = resize_bands(image, (max(1, round(image.width * scale)), max(1, round(image.height * scale))), Image.LANCZOS)
    target = os.path.join(target_folder, name + ".dds")
    if role == "normal":
        # BC5 keeps x and y, GBuffer_PS rebuilds z when blue reads 0. Unreal normal maps are DirectX style like Spectral's
        fmt = "BC5"
        write_dds(target, mip_chain(renormalize(image.convert("RGB")), normal=True), fmt)
    elif role == "orm":
        # Unreal ORM(H): R occlusion, G roughness, B metallic. Spectral's combined texture: R metallic, G roughness, B AO
        r, g, b, _ = image.split()
        fmt = "BC1"
        write_dds(target, mip_chain(Image.merge("RGB", (b, g, r))), fmt)
    elif role == "basealpha" and image.getextrema()[3][0] < 250:
        fmt = "BC3"
        write_dds(target, mip_chain(image), fmt)
    else:
        fmt = "BC1"
        write_dds(target, mip_chain(image.convert("RGB")), fmt)
    os.remove(source)
    # A black result was the sign of the premultiplied alpha bug, checked on every texture
    check = np.asarray(Image.open(target).convert("RGB").resize((32, 32)))
    return name, fmt, image.size, int(check.max())


def step_textures(args, inventory):
    roles = texture_plan(args, inventory)
    target_folder = os.path.join(args.project, "Textures")
    have = {os.path.splitext(f)[0] for f in os.listdir(target_folder)}
    paths = [p for p in inventory["textures"] if short(p) in roles and short(p) not in have]
    log("textures: {} needed, {} to convert".format(len(roles), len(paths)))
    out = os.path.join(args.work, "texture_export")
    # 4K PNGs are ~30 MB each: exported and converted in batches so the disk doesn't fill up
    for start in range(0, len(paths), 40):
        save_json(os.path.join(args.work, "export_job.json"), {"out": out, "meshes": [], "textures": paths[start:start + 40]})
        run_unreal(args, "ue_export.py", "unreal_textures_{}.log".format(start // 40))
        folder = os.path.join(out, "textures")
        jobs = [(os.path.splitext(f)[0], roles[os.path.splitext(f)[0]], os.path.join(folder, f), target_folder, args.max_size)
                for f in sorted(os.listdir(folder)) if f.endswith(".png") and os.path.splitext(f)[0] in roles]
        with ProcessPoolExecutor(max_workers=max(1, min(6, (os.cpu_count() or 2) - 1))) as pool:
            for name, fmt, size, brightest in pool.map(convert_texture, jobs):
                log("  {} {} {}x{}{}".format(name, fmt, size[0], size[1], "  WARNING: all black" if brightest == 0 else ""))


def to_gamma(value):
    # Unreal tints are linear, Spectral multiplies them with the gamma space albedo before PBR_PS linearizes it
    return round(max(value, 0.0) ** (1.0 / 2.2), 4)


def step_materials(args, inventory):
    folder = os.path.join(args.project, "Materials")
    have = {os.path.splitext(f)[0] for f in os.listdir(os.path.join(args.project, "Textures"))}

    def texture(path):
        return short(path) + ".dds" if path and short(path) in have else "None"

    materials = used_materials(args, inventory)
    for key, material in materials.items():
        name = key.split("/")[-1]
        textures, scalars, vectors = material["textures"], material["scalars"], material["vectors"]
        base, normal, orm = first(textures, BASE_PARAMS), first(textures, NORMAL_PARAMS), first(textures, ORM_PARAMS)
        color = [1.0, 1.0, 1.0, 1.0]
        tint = first(vectors, TINT_PARAMS)
        if tint:
            intensity = scalars.get("Tint Intensity", scalars.get("Tint Intensity ", 1.0))
            color = [to_gamma(c * intensity) for c in tint[:3]] + [1.0]
        blend = blend_of(material)
        dithered = blend == "translucent"
        if dithered and (texture(base) == "None" or short(base) not in have):
            # See-through without an alpha texture (glass, fog sheets): a share of the pixels, else an opaque slab
            opacity = scalars.get("Opacity Add", scalars.get("Opacity", 0.35))
            color[3] = round(min(max(opacity, 0.12), 0.5), 3)
        if "water" in material.get("base", "").lower():
            dithered, color[3] = True, 0.6
        document = {
            "Name": name + ".material",
            "Albedo": texture(base), "Normal": texture(normal), "Roughness": texture(orm),
            "Metallic": "None", "AmbientOcclusion": "None",
            "RougnessFloat": float(scalars.get("Roughness", 0.8)), "MetallicFloat": float(scalars.get("Metallic", 0.0)),
            "TexelDensity": 1.0, "BackfaceCulling": not material.get("two_sided", False), "LinearFiltering": True,
            "CombinedMaterialTexture": texture(orm) != "None", "WorldSpaceUV": False, "DitheredAlpha": dithered,
            "UVOffset": [0.0, 0.0], "Color": color,
        }
        save_json(os.path.join(folder, name + ".material"), document, 4)
    log("materials: {} written".format(len(materials)))


# ------------------------------------------------------------------------------------------------ meshes
def step_meshes(args, inventory):
    meshes = selected_meshes(args, inventory)
    out = os.path.join(args.work, "mesh_export")
    save_json(os.path.join(args.work, "export_job.json"), {"out": out, "meshes": meshes, "textures": []})
    log("meshes: exporting {} as FBX (Unreal builds each one first, large ones take seconds)".format(len(meshes)))
    run_unreal(args, "ue_export.py", "unreal_meshes.log")


def rotate_models(args):
    """Unreal is Z up, the FBX comes in with Spectral (x, y, z) = Unreal (x, -y, -z): the models lie on their side.
    Positions, normals and tangents are turned so Spectral (x, y, z) = Unreal (x, z, -y), a rotation (both engines
    are left handed, nothing is mirrored). Done once per model, the list is kept in the work folder"""
    done_path = os.path.join(args.work, "rotated_models.json")
    done = set(load_json(done_path)) if os.path.exists(done_path) else set()
    folder = os.path.join(args.project, "Meshes")
    for file in sorted(os.listdir(folder)):
        if not file.endswith(".model") or file in done:
            continue
        path = os.path.join(folder, file)
        data = bytearray(open(path, "rb").read())
        pos = 0

        def read(fmt):
            nonlocal pos
            value = struct.unpack_from("<" + fmt, data, pos)
            pos += struct.calcsize("<" + fmt)
            return value

        def skip_string():
            nonlocal pos
            length = read("Q")[0]  # read moves pos, so not "pos += read(...)"
            pos += length

        skip_string()
        for _ in range(read("B")[0]):
            skip_string()
        transformed = []

        def submesh():
            nonlocal pos
            if read("?")[0]:
                skip_string()
                count = read("Q")[0]
                # Mesh::Vertex: position, color, uv, normal, tangent (12 floats)
                vertices = np.frombuffer(bytes(data[pos:pos + count * 48]), dtype=np.float32).reshape(count, 12).copy()
                for start in (0, 6, 9):
                    x, y, z = vertices[:, start].copy(), vertices[:, start + 1].copy(), vertices[:, start + 2].copy()
                    vertices[:, start], vertices[:, start + 1], vertices[:, start + 2] = x, -z, y
                data[pos:pos + count * 48] = vertices.tobytes()
                pos += count * 48
                indices = read("Q")[0]
                pos += indices * 4
                read("B")
            local = np.array(read("16f")).reshape(4, 4)
            transformed.append(not np.allclose(local, np.eye(4), atol=1e-5))
            for _ in range(read("I")[0]):
                submesh()

        submesh()
        if any(transformed):
            log("  WARNING: {} has node transforms, not rotated (static meshes are flattened on import, this is new)".format(file))
            continue
        open(path, "wb").write(bytes(data))
        done.add(file)
    save_json(done_path, sorted(done))


def step_import(args, inventory):
    meshes_out = os.path.join(args.work, "mesh_export", "meshes").replace("\\", "/")
    lines = ["importfolder " + os.path.join(args.project, "Meshes").replace("\\", "/")]
    lines += ["import " + meshes_out + "/" + f for f in sorted(os.listdir(meshes_out)) if f.lower().endswith(".fbx")]
    lines += ["wait 5", "quit"]
    script = os.path.join(args.work, "spectral_import.txt")
    with open(script, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    log("import: {} FBX into {} (models reuse the .material files of the same names)".format(len(lines) - 3, args.project))
    # Imported again = unrotated again
    done_path = os.path.join(args.work, "rotated_models.json")
    if os.path.exists(done_path):
        imported = {os.path.splitext(f)[0] + ".model" for f in os.listdir(meshes_out)}
        save_json(done_path, sorted(set(load_json(done_path)) - imported))
    run_spectral(args, script, "spectral_import.log")
    rotate_models(args)
    count = len([f for f in os.listdir(os.path.join(args.project, "Meshes")) if f.endswith(".model")])
    log("import: {} models in the project".format(count))


# ------------------------------------------------------------------------------------------------ map
# Unreal (cm, row vectors) to Spectral (m): s = u * A, a world matrix becomes A^-1 * M * A
A = np.array([[1, 0, 0, 0], [0, 0, -1, 0], [0, 1, 0, 0], [0, 0, 0, 1]], dtype=np.float64)


def to_spectral(matrix):
    m = np.array(matrix, dtype=np.float64)
    m[3, :3] /= 100.0
    return A.T @ m @ A


def flat(m):
    return [round(float(v), 6) for v in np.asarray(m).reshape(-1)]


def step_map(args, inventory):
    if args.map == "none":
        return
    # map.json is exported before the meshes (main), its overrides pick materials
    data = load_json(os.path.join(args.work, "map.json"))
    models = {os.path.splitext(f)[0] for f in os.listdir(os.path.join(args.project, "Meshes"))}

    groups, skipped = {}, 0
    for placement in data["placements"]:
        mesh_path = placement["mesh"].split(".")[0]
        mesh = mesh_path.split("/")[-1]
        if mesh not in models:
            skipped += 1  # Engine meshes (/Engine/BasicShapes) or meshes left out by --limit
            continue
        folder = mesh_path.split("/Meshes/")[-1].split("/")[0] if "/Meshes/" in mesh_path else "Other"
        world = flat(to_spectral(placement["matrix"]))
        # Static triangle mesh collision (Collision Shape Auto) for the level and its props. Decals, effects (water
        # planes, sky domes) and thin clutter (wires, cables, rebar) don't collide
        collides = folder not in ("Decals", "Effects") and not NO_COLLISION.search(mesh)
        component = {"Name": "Mesh Component", "Mesh": mesh + ".model",
                     "Physics Type": 0 if collides else 3, "Mass": 1.0, "Kinematic": False, "Visible": True}
        if any(placement["materials"]):
            component["Materials"] = [short(m) + ".material" if m else "" for m in placement["materials"]]
        groups.setdefault(folder, []).append({"Name": mesh, "Matrix": world, "LocalMatrix": world, "Components": [component], "Children": []})

    lights = []
    for light in data["lights"]:
        if not light["visible"]:
            continue
        m = to_spectral(light["matrix"])
        frame = np.eye(4)
        frame[3, :3] = m[3, :3]
        if light["spot"]:
            # Unreal spots shine along x, Spectral lights along z (GetFront)
            front = m[0, :3] / np.linalg.norm(m[0, :3])
            up = np.array([0.0, 1.0, 0.0]) if abs(front[1]) < 0.95 else np.array([1.0, 0.0, 0.0])
            right = np.cross(up, front)
            right /= np.linalg.norm(right)
            frame[0, :3], frame[1, :3], frame[2, :3] = right, np.cross(front, right), front
        candela = light["intensity"]
        if "LUMENS" in light["units"]:
            half = math.radians(max(light["outer_cone"], 1.0))
            candela /= (2.0 * math.pi * (1.0 - math.cos(half))) if light["spot"] else 4.0 * math.pi
        # Spectral: brightness = Attenuation / distance^2, range = sqrt(Attenuation / 0.005). A share of the candela,
        # and the range at most 3x Unreal's attenuation radius (uncapped, six 2000 lumen red spots lit the whole level)
        radius = max(light["radius"] / 100.0, 1.0)
        attenuation = round(min(max(candela * 0.2, 0.3), 0.005 * (3.0 * radius) ** 2, 40.0), 3)
        component = {"Name": "Light Component", "Type": 2 if light["spot"] else 0,
                     "Color": [int(round(max(0, min(255, c)))) for c in light["color"]] + [255], "Attenuation": attenuation,
                     "InnerConeAngle": round(max(light["outer_cone"] * 0.7, 1.0), 2), "OuterConeAngle": round(max(light["outer_cone"], 1.5), 2),
                     "CastShadows": True}
        lights.append({"Name": light["actor"], "Matrix": flat(frame), "LocalMatrix": flat(frame), "Components": [component], "Children": []})

    identity = flat(np.eye(4))
    name = args.map.split("/")[-1]
    scene = dict(MINIMAL_SCENE, SceneName=name)
    scene["GameObjects"] = MINIMAL_SCENE["GameObjects"] + [
        {"Name": group, "Matrix": identity, "LocalMatrix": identity, "Components": [], "Children": children}
        for group, children in sorted(groups.items())] + [
        {"Name": "Lights", "Matrix": identity, "LocalMatrix": identity, "Components": [], "Children": lights}]
    save_json(os.path.join(args.project, "Scenes", name + ".json"), scene)
    description = os.path.join(args.project, "Project_Description.json")
    save_json(description, dict(load_json(description), LastScene=name + ".json"), 4)
    log("map: Scenes/{}.json with {} objects in {} and {} lights, {} placements skipped".format(
        name, sum(len(c) for c in groups.values()), sorted(groups), len(lights), skipped))


# ------------------------------------------------------------------------------------------------ particles
def write_particle_shaders(args, materials, graphs, data, sources, srgb):
    """Materials whose graph moves (time, panners, randoms, dynamic parameters) or refracts: translated to a particle
    shader (material_hlsl.py) in Materials/Particles/<name>_Particle.hlsl + .material, sampling the pack's own
    textures (copied to Textures/Particles/Source). Their emitters draw with the shader instead of the baked texture"""
    shader_folder = os.path.join(args.project, "Materials", "Particles")
    texture_folder = os.path.join(args.project, "Textures", "Particles", "Source")
    written = 0
    for path, info in materials.items():
        if path not in graphs or not material_hlsl.needs_shader(graphs[path]):
            continue
        parameters = dict(data["materials"][path].get("scalars", {}))
        parameters.update({k: v for k, v in data["materials"][path].get("parameters", {}).items() if v})
        parameters.update({k: v for k, v in data["materials"][path].get("vectors", {}).items()})
        # Float textures (EXR) become half float DDS files, read without gamma
        linear = dict(srgb)
        for texture, file in sources.items():
            if file.endswith(".exr"):
                linear[texture] = False
        result = material_hlsl.translate(graphs[path], parameters, linear)
        missing = [t for t in result["textures"].values() if t not in sources]
        if missing:
            log("  {}: no shader, textures not exported: {}".format(short(path), ", ".join(short(t) for t in missing)))
            continue
        os.makedirs(shader_folder, exist_ok=True)
        os.makedirs(texture_folder, exist_ok=True)
        shader_textures = {}
        for slot, texture in result["textures"].items():
            source = sources[texture]
            if source.endswith(".exr"):
                target = short(texture) + "_Float.dds"
                if not os.path.exists(os.path.join(texture_folder, target)):
                    os.environ["OPENCV_IO_ENABLE_OPENEXR"] = "1"
                    import cv2
                    image = cv2.imread(source, cv2.IMREAD_UNCHANGED).astype(np.float32)
                    if image.ndim == 2:
                        image = np.dstack([image] * 3 + [np.ones_like(image)])
                    elif image.shape[-1] == 3:
                        image = np.dstack([image[..., [2, 1, 0]], np.ones(image.shape[:2], np.float32)])
                    else:
                        image = image[..., [2, 1, 0, 3]]
                    write_float_dds(os.path.join(texture_folder, target), image)
            else:
                target = short(texture) + ".png"
                if not os.path.exists(os.path.join(texture_folder, target)):
                    shutil.copyfile(source, os.path.join(texture_folder, target))
            shader_textures[slot] = target
        name = short(path) + "_Particle"
        with open(os.path.join(shader_folder, name + ".hlsl"), "w", encoding="utf-8") as stream:
            stream.write(result["source"])
        save_json(os.path.join(shader_folder, name + ".material"), {
            "Name": name + ".material", "Albedo": "None", "Normal": "None", "Roughness": "None", "Metallic": "None",
            "AmbientOcclusion": "None", "RougnessFloat": 0.8, "MetallicFloat": 0.0, "TexelDensity": 1.0, "BackfaceCulling": False,
            "LinearFiltering": True, "CombinedMaterialTexture": False, "WorldSpaceUV": False, "DitheredAlpha": False,
            "UVOffset": [0.0, 0.0], "Color": [1.0, 1.0, 1.0, 1.0], "Shader": name + ".hlsl", "ShaderTextures": shader_textures,
            "ShaderParameters": {hlsl: [float(v) for v in (default + [0.0] * 4)[:4]] for hlsl, _, default in result["parameters"]}}, 4)
        info["shader_material"] = name + ".material"
        # The shader computes the graph's own multipliers, the emitter only scales to Spectral's exposure
        info["emissive_scale"] = 1.0
        written += 1
        if result["unknown"]:
            log("  {}: shader, nodes evaluated as 1: {}".format(short(path), ", ".join(result["unknown"])))
    log("particles: {} materials translated to particle shaders".format(written))


def import_particle_meshes(args, meshes, reuse):
    """The meshes mesh emitters draw: exported as FBX, imported into Meshes/ and turned upright like the pack's
    meshes, with a plain grey material named like the Unreal one (particle materials color them in Unreal)"""
    if not meshes:
        return
    out = os.path.join(args.work, "particle_mesh_export")
    folder = os.path.join(args.project, "Meshes")
    os.makedirs(folder, exist_ok=True)
    missing = [m for m in meshes if not os.path.exists(os.path.join(folder, m.split("/")[-1] + ".model"))]
    if not missing:
        return
    if not reuse or not os.path.isdir(os.path.join(out, "meshes")):
        save_json(os.path.join(args.work, "export_job.json"), {"out": out, "meshes": missing, "textures": []})
        run_unreal(args, "ue_export.py", "unreal_particle_meshes.log")
    os.makedirs(os.path.join(args.project, "Materials"), exist_ok=True)
    for path, info in meshes.items():
        for material in info.get("materials", []):
            if material:
                name = material.split("/")[-1]
                target = os.path.join(args.project, "Materials", name + ".material")
                if not os.path.exists(target):
                    save_json(target, {"Name": name + ".material", "Albedo": "None", "Normal": "None", "Roughness": "None", "Metallic": "None",
                                       "AmbientOcclusion": "None", "RougnessFloat": 0.85, "MetallicFloat": 0.0, "TexelDensity": 1.0,
                                       "BackfaceCulling": True, "LinearFiltering": True, "CombinedMaterialTexture": False, "WorldSpaceUV": False,
                                       "DitheredAlpha": False, "UVOffset": [0.0, 0.0], "Color": [0.35, 0.33, 0.31, 1.0]}, 4)
    fbx = os.path.join(out, "meshes").replace("\\", "/")
    lines = ["importfolder " + folder.replace("\\", "/")]
    lines += ["import " + fbx + "/" + f for f in sorted(os.listdir(fbx)) if f.lower().endswith(".fbx")]
    lines += ["wait 5", "quit"]
    script = os.path.join(args.work, "spectral_particle_meshes.txt")
    with open(script, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    run_spectral(args, script, "spectral_particle_meshes.log")
    rotate_models(args)
    log("particles: imported {} meshes for mesh emitters".format(len(missing)))


def particle_matrix(rotation, offset):
    m = np.eye(4)
    m[:3, :3] = rotation
    m[3, :3] = offset
    return flat(m)


def step_particles(args):
    """Cascade particle systems to effects (Effects/Particles/<system>.vfx, cascade_vfx.py) and prefabs holding them
    (Prefabs/Particles/<system>.prefab, an Effect Component and a light), their materials baked into
    Textures/Particles, and Scenes/Particles.json showing all of them"""
    folder = os.path.join(args.work, "particles")
    # --reuse-export converts again from the last export (tuning the converter without starting Unreal)
    reuse = args.reuse_export and os.path.exists(os.path.join(folder, "materials.json"))
    if not reuse:
        run_unreal(args, "ue_particles.py", "unreal_particles.log")
    systems = sorted(f for f in os.listdir(folder) if f.endswith(".t3d"))
    if not systems:
        log("particles: the pack has no Cascade particle systems")
        return
    data = load_json(os.path.join(folder, "materials.json"))

    def read(path):
        with open(path, encoding="utf-8", errors="replace") as stream:
            return stream.read()

    # Material graphs: which texture channels give color and opacity. Instances use their parent's graph with
    # their own texture parameters
    materials = {}
    for path, material in data["materials"].items():
        source = os.path.join(folder, "materials", (material.get("base") or path).split("/")[-1] + ".t3d")
        if not os.path.exists(source):
            source = os.path.join(folder, "materials", path.split("/")[-1] + ".t3d")
        if not os.path.exists(source):
            continue
        parameters = {k: v for k, v in material.get("parameters", {}).items() if v}
        materials[path] = cascade.analyze_material(read(source), parameters)

    # Every texture the graphs sample (material_bake evaluates the whole graph), and the instances' own
    graphs = {}
    for path, material in data["materials"].items():
        source = os.path.join(folder, "materials", (material.get("base") or path).split("/")[-1] + ".t3d")
        if os.path.exists(source):
            graphs[path] = read(source)
    textures = sorted({t for text in graphs.values() for t in cascade.material_textures(text)}
                      | {v for m in data["materials"].values() for v in m.get("parameters", {}).values() if v})
    out = os.path.join(args.work, "particle_texture_export")
    save_json(os.path.join(args.work, "export_job.json"), {"out": out, "meshes": [], "textures": textures})
    log("particles: {} systems, {} materials, {} textures".format(len(systems), len(materials), len(textures)))
    if not reuse:
        run_unreal(args, "ue_export.py", "unreal_particle_textures.log")
    exported = os.path.join(out, "textures")
    sources = {}
    for t in textures:
        for extension in (".png", ".exr"):
            if os.path.exists(os.path.join(exported, short(t) + extension)):
                sources[t] = os.path.join(exported, short(t) + extension)
                break
    target_folder = os.path.join(args.project, "Textures", "Particles")
    os.makedirs(target_folder, exist_ok=True)
    # The graphs evaluated over their textures (material_bake), with the emitters' average dynamic parameters
    dynamic = {}
    for file in systems:
        for material, values in cascade.dynamic_parameters(read(os.path.join(folder, file))).items():
            dynamic.setdefault(material, values)
    srgb = {path: info.get("srgb", True) for path, info in load_json(os.path.join(args.work, "inventory.json")).get("textures", {}).items()}
    jobs = []
    for path, info in materials.items():
        if path not in graphs or not (info["color"] or info["alpha"]):
            continue
        used = [sources[t] for t in cascade.material_textures(graphs[path]) if t in sources]
        sizes = [Image.open(f).size for f in used if f.endswith(".png")]
        size = max(sizes, key=lambda wh: wh[0] * wh[1]) if sizes else (1024, 1024)
        if max(size) > args.max_size:
            factor = args.max_size / max(size)
            size = (max(4, round(size[0] * factor)), max(4, round(size[1] * factor)))
        parameters = dict(data["materials"][path].get("scalars", {}))
        parameters.update({k: v for k, v in data["materials"][path].get("parameters", {}).items() if v})
        parameters.update({k: v for k, v in data["materials"][path].get("vectors", {}).items()})
        jobs.append((path, graphs[path], size, sources, srgb, parameters, dynamic.get(path), info["lit"],
                     os.path.join(target_folder, short(path) + "_Particle.dds")))
    # A 2048 flip book evaluates a few hundred MB per graph, two at a time
    with ProcessPoolExecutor(max_workers=2) as pool:
        for path, texture, scale, unknown, ratio, glowing, curve in pool.map(material_bake.bake, jobs):
            materials[path]["texture"] = texture
            materials[path]["emissive_scale"] = scale
            materials[path]["texture_curve"] = curve
            if glowing and materials[path]["lit"]:
                materials[path]["lit"] = False
            log("  {}: x{:.3g}{}{}{}".format(short(path), scale, ", curve {}".format(curve) if curve != 1.0 else "", "" if abs(ratio - 0.5) < 0.1 else ", alpha acts x{:.2f} at half".format(ratio),
                                         ", unknown: " + ", ".join(unknown) if unknown else ""))

    write_particle_shaders(args, materials, graphs, data, sources, srgb)
    import_particle_meshes(args, data.get("meshes", {}), reuse)
    prefab_folder = os.path.join(args.project, "Prefabs", "Particles")
    effect_folder = os.path.join(args.project, "Effects", "Particles")
    os.makedirs(prefab_folder, exist_ok=True)
    os.makedirs(effect_folder, exist_ok=True)
    identity = flat(np.eye(4))
    report = {}
    written = []
    for file in systems:
        name = os.path.splitext(file)[0]
        effect, lights, notes = cascade_vfx.convert_system(read(os.path.join(folder, file)), materials, data.get("meshes", {}))
        report[name] = notes
        if not effect["Emitters"]:
            log("  {}: nothing Spectral can draw ({})".format(name, "; ".join(notes)))
            continue
        save_json(os.path.join(effect_folder, name + ".vfx"), effect, 1)
        children = []
        save_json(os.path.join(prefab_folder, name + ".prefab"),
                  {"Name": name, "Matrix": identity, "LocalMatrix": identity, "Children": children,
                   "Components": [{"Name": "Effect Component", "Effect": name + ".vfx"}]}, 4)
        written.append(name)
        if notes:
            log("  {}: {}".format(name, "; ".join(notes)))
    save_json(os.path.join(args.work, "particles_report.json"), report, 2)

    # A scene with every system on a grid, 10 m apart, to look at them
    objects = []
    columns = 8
    for i, name in enumerate(written):
        matrix = np.eye(4)
        matrix[3, :3] = [(i % columns) * 10.0, 0.0, (i // columns) * 10.0]
        objects.append({"Name": name, "IsPrefab": True, "Matrix": flat(matrix), "LocalMatrix": flat(matrix), "Components": [], "Children": []})
    rows = (len(written) + columns - 1) // columns
    ground = np.diag([columns * 10.0 + 20.0, 0.1, rows * 10.0 + 20.0, 1.0])
    ground[3, :3] = [(columns - 1) * 5.0, -0.1, (rows - 1) * 5.0]
    # Dark ground, smoke and sparks don't show on white
    os.makedirs(os.path.join(args.project, "Materials"), exist_ok=True)
    save_json(os.path.join(args.project, "Materials", "Particles_Ground.material"), {
        "Name": "Particles_Ground.material", "Albedo": "None", "Normal": "None", "Roughness": "None", "Metallic": "None",
        "AmbientOcclusion": "None", "RougnessFloat": 0.9, "MetallicFloat": 0.0, "TexelDensity": 1.0, "BackfaceCulling": True,
        "LinearFiltering": True, "CombinedMaterialTexture": False, "WorldSpaceUV": False, "DitheredAlpha": False,
        "UVOffset": [0.0, 0.0], "Color": [0.45, 0.42, 0.38, 1.0]}, 4)
    scene = dict(MINIMAL_SCENE, SceneName="Particles")
    scene["GameObjects"] = MINIMAL_SCENE["GameObjects"] + [
        {"Name": "Ground", "Matrix": flat(ground), "LocalMatrix": flat(ground), "Children": [],
         "Components": [{"Name": "Mesh Component", "Mesh": "Default Cube", "Material": "Particles_Ground.material",
                         "Physics Type": 0, "Mass": 1.0, "Kinematic": False, "Visible": True}]},
        {"Name": "Particle Systems", "Matrix": identity, "LocalMatrix": identity, "Components": [], "Children": objects, "Group": True}]
    save_json(os.path.join(args.project, "Scenes", "Particles.json"), scene, 4)
    if args.map == "none":
        description = os.path.join(args.project, "Project_Description.json")
        save_json(description, dict(load_json(description), LastScene="Particles.json"), 4)
    log("particles: {} prefabs in Prefabs/Particles, {} textures, Scenes/Particles.json".format(
        len(written), sum(1 for m in materials.values() if m.get("texture"))))


# ------------------------------------------------------------------------------------------------ main
def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pack", required=True, help="the pack's folder that holds its .uasset files, <...>/Content/<PackName>")
    parser.add_argument("--project", required=True, help="Spectral project folder, created if it doesn't exist")
    parser.add_argument("--work", help="temporary files")
    parser.add_argument("--map", help="map package path, 'none' for no scene, default: the pack's first map")
    parser.add_argument("--max-size", type=int, default=MAX_SIZE)
    parser.add_argument("--limit", type=int, default=0, help="only the first n meshes (a quick try)")
    parser.add_argument("--steps", default=",".join(ALL_STEPS))
    parser.add_argument("--mount", help="content path the pack was made at, /Game/<mount> (default: read from its packages)")
    parser.add_argument("--ue")
    parser.add_argument("--reuse-export", action="store_true", help="particles: convert the last export again, without Unreal")
    parser.add_argument("--spectral", default=os.path.join(REPO, "x64", "Debug", "Application.exe"))
    args = parser.parse_args()

    args.pack = os.path.normpath(args.pack)
    args.project = os.path.normpath(args.project)
    args.mount = (args.mount or detect_mount(args.pack)).strip("/")
    args.pack_name = args.mount.split("/")[-1]
    args.work = os.path.normpath(args.work or os.path.join(os.environ.get("TEMP", "."), "SpectralUnrealImport", args.pack_name))
    args.uproject = os.path.join(args.work, "ueproject", "UnrealImport.uproject")
    args.ue = args.ue or find_unreal()
    steps = args.steps.split(",")
    if not os.path.isdir(args.pack) or not glob.glob(os.path.join(args.pack, "**", "*.uasset"), recursive=True):
        sys.exit("No .uasset files in " + args.pack)
    if not os.path.exists(args.spectral):
        sys.exit("Spectral not built: " + args.spectral)
    log("Unreal:", args.ue, "| pack mounted at /Game/" + args.mount)

    try:
        step_setup(args)
        inventory_path = os.path.join(args.work, "inventory.json")
        if "inventory" in steps or not os.path.exists(inventory_path):
            run_unreal(args, "ue_inventory.py", "unreal_inventory.log")
        inventory = load_json(inventory_path)
        log("inventory:", inventory["classes"])
        if not args.map:
            args.map = inventory["worlds"][0] if inventory.get("worlds") else "none"
        if "map" in steps and args.map != "none":
            # The map's material overrides decide which extra materials and textures are needed, so it goes first
            save_json(os.path.join(args.work, "job.json"), {"content_root": "/Game/" + args.mount, "map": args.map})
            run_unreal(args, "ue_map_export.py", "unreal_map.log")
        if "meshes" in steps:
            step_meshes(args, inventory)
        if "textures" in steps:
            step_textures(args, inventory)
        if "materials" in steps:
            step_materials(args, inventory)
        if "import" in steps:
            step_import(args, inventory)
        if "map" in steps:
            step_map(args, inventory)
        if "particles" in steps:
            step_particles(args)
    finally:
        remove_junction(args)
    log("done. Work files (logs, exports) in", args.work)


if __name__ == "__main__":
    main()
