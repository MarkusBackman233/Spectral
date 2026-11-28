# Runs inside Unreal, started by unreal_import.py. Writes every Cascade particle system of the pack as T3D text
# (the system with its emitters, LOD levels, modules and distributions, every property that differs from the
# defaults) to <work>/particles/<name>.t3d, and the materials they use with their textures and blend modes to
# <work>/particles/materials.json. Cascade's emitter list isn't visible to Python, the T3D exporter writes it all
import json
import os
import re

import unreal

WORK = os.environ["SPECTRAL_UE_WORK"]
with open(os.path.join(WORK, "job.json")) as stream:
    job = json.load(stream)
ROOT = job["content_root"]
ONLY = job.get("particles")
out = os.path.join(WORK, "particles")
os.makedirs(out, exist_ok=True)

registry = unreal.AssetRegistryHelpers.get_asset_registry()
registry.search_all_assets(True)
assets = registry.get_assets_by_path(ROOT, recursive=True)


def class_of(data):
    try:
        return str(data.asset_class_path.asset_name)
    except Exception:
        return str(data.asset_class)


done = failed = 0
for data in assets:
    if class_of(data) != "ParticleSystem":
        continue
    path = str(data.package_name)
    name = path.split("/")[-1]
    if ONLY and name not in ONLY:
        continue
    system = unreal.EditorAssetLibrary.load_asset(path)
    task = unreal.AssetExportTask()
    task.object = system
    task.filename = os.path.join(out, name + ".t3d")
    task.automated = True
    task.prompt = False
    task.replace_identical = True
    if unreal.Exporter.run_asset_export_task(task) and os.path.exists(task.filename):
        done += 1
    else:
        failed += 1
        unreal.log_error("EXPORT FAILED {}".format(path))

# Materials the systems draw with (the Required module's Material, mesh emitters' meshes and overrides), found by
# their paths in the T3D text
materials = {}
mel = unreal.MaterialEditingLibrary
for name in os.listdir(out):
    if not name.endswith(".t3d"):
        continue
    with open(os.path.join(out, name), encoding="utf-8", errors="replace") as stream:
        text = stream.read()
    for path in re.findall(r"Material(?:InstanceConstant)?'(/Game/[^'.]+)\.[^']+'", text):
        if path in materials:
            continue
        material = unreal.EditorAssetLibrary.load_asset(path)
        if not material:
            continue
        info = {"textures": [], "parameters": {}, "scalars": {}, "vectors": {}}
        try:
            base = material.get_base_material()
            info["base"] = base.get_path_name().split(".")[0]
            info["blend_mode"] = str(base.get_editor_property("blend_mode"))
            info["shading_model"] = str(base.get_editor_property("shading_model"))
            info["two_sided"] = bool(base.get_editor_property("two_sided"))
            info["textures"] = sorted({t.get_path_name().split(".")[0] for t in mel.get_used_textures(material) if t})
            instance = isinstance(material, unreal.MaterialInstance)
            for param in mel.get_texture_parameter_names(material):
                texture = mel.get_material_instance_texture_parameter_value(material, param) if instance else mel.get_material_default_texture_parameter_value(material, param)
                info["parameters"][str(param)] = texture.get_path_name().split(".")[0] if texture else None
            for param in mel.get_scalar_parameter_names(material):
                info["scalars"][str(param)] = mel.get_material_instance_scalar_parameter_value(material, param) if instance else mel.get_material_default_scalar_parameter_value(material, param)
            for param in mel.get_vector_parameter_names(material):
                value = mel.get_material_instance_vector_parameter_value(material, param) if instance else mel.get_material_default_vector_parameter_value(material, param)
                info["vectors"][str(param)] = [value.r, value.g, value.b, value.a]
        except Exception as error:
            info["error"] = str(error)
        materials[path] = info
        # The graph (which texture channel feeds opacity, color, emissive) as T3D
        os.makedirs(os.path.join(out, "materials"), exist_ok=True)
        task = unreal.AssetExportTask()
        task.object = material
        task.filename = os.path.join(out, "materials", path.split("/")[-1] + ".t3d")
        task.automated = True
        task.prompt = False
        task.replace_identical = True
        unreal.Exporter.run_asset_export_task(task)

# Meshes drawn by mesh emitters
meshes = {}
for name in os.listdir(out):
    if name.endswith(".t3d"):
        with open(os.path.join(out, name), encoding="utf-8", errors="replace") as stream:
            for path in re.findall(r"StaticMesh'(/Game/[^'.]+)\.[^']+'", stream.read()):
                mesh = unreal.EditorAssetLibrary.load_asset(path)
                if mesh and path not in meshes:
                    extent = mesh.get_bounds().box_extent
                    meshes[path] = {
                        "materials": [m.get_editor_property("material_interface").get_path_name().split(".")[0]
                                      if m.get_editor_property("material_interface") else None for m in mesh.get_editor_property("static_materials")],
                        "extent": [extent.x, extent.y, extent.z]}

with open(os.path.join(out, "materials.json"), "w") as stream:
    json.dump({"materials": materials, "meshes": meshes}, stream, indent=1)
unreal.log_warning("EXPORT DONE {} ok, {} failed, {} materials, {} meshes".format(done, failed, len(materials), len(meshes)))
