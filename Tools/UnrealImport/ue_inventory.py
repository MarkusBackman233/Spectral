# Runs inside Unreal (UnrealEditor-Cmd -run=pythonscript), started by unreal_import.py.
# Lists the pack's meshes (material slots), materials (textures, scalars, vectors, blend mode) and textures
# (sRGB, compression, size) into <work>/inventory.json.
import json
import os

import unreal

WORK = os.environ["SPECTRAL_UE_WORK"]
with open(os.path.join(WORK, "job.json")) as stream:
    ROOT = json.load(stream)["content_root"]

registry = unreal.AssetRegistryHelpers.get_asset_registry()
registry.search_all_assets(True)
assets = registry.get_assets_by_path(ROOT, recursive=True)
mel = unreal.MaterialEditingLibrary
result = {"classes": {}, "meshes": {}, "materials": {}, "textures": {}, "worlds": []}


def class_of(data):
    try:
        return str(data.asset_class_path.asset_name)
    except Exception:
        return str(data.asset_class)


def material_info(material):
    info = {"class": material.get_class().get_name(), "textures": {}, "scalars": {}, "vectors": {}}
    instance = isinstance(material, unreal.MaterialInstance)
    try:
        base = material.get_base_material()
        info["base"] = base.get_name()
        info["blend_mode"] = str(base.get_editor_property("blend_mode"))
        info["two_sided"] = bool(base.get_editor_property("two_sided"))
    except Exception as error:
        info["base_error"] = str(error)
    try:
        for name in mel.get_texture_parameter_names(material):
            texture = mel.get_material_instance_texture_parameter_value(material, name) if instance else mel.get_material_default_texture_parameter_value(material, name)
            info["textures"][str(name)] = texture.get_path_name() if texture else None
        for name in mel.get_scalar_parameter_names(material):
            info["scalars"][str(name)] = mel.get_material_instance_scalar_parameter_value(material, name) if instance else mel.get_material_default_scalar_parameter_value(material, name)
        for name in mel.get_vector_parameter_names(material):
            value = mel.get_material_instance_vector_parameter_value(material, name) if instance else mel.get_material_default_vector_parameter_value(material, name)
            info["vectors"][str(name)] = [value.r, value.g, value.b, value.a]
    except Exception as error:
        info["param_error"] = str(error)
    return info


for data in assets:
    cls = class_of(data)
    result["classes"][cls] = result["classes"].get(cls, 0) + 1
    path = str(data.package_name)
    if cls in ("StaticMesh", "SkeletalMesh"):
        mesh = unreal.EditorAssetLibrary.load_asset(path)
        slots = []
        materials = mesh.get_editor_property("static_materials") if cls == "StaticMesh" else mesh.get_editor_property("materials")
        for slot in materials:
            material = slot.get_editor_property("material_interface")
            slots.append([str(slot.get_editor_property("material_slot_name")), material.get_path_name() if material else None])
        result["meshes"][path] = {"class": cls, "slots": slots}
    elif cls in ("Material", "MaterialInstanceConstant"):
        result["materials"][path] = material_info(unreal.EditorAssetLibrary.load_asset(path))
    elif cls == "Texture2D":
        texture = unreal.EditorAssetLibrary.load_asset(path)
        result["textures"][path] = {
            "srgb": bool(texture.get_editor_property("srgb")),
            "compression": str(texture.get_editor_property("compression_settings")),
            "size": [texture.blueprint_get_size_x(), texture.blueprint_get_size_y()],
        }
    elif cls == "World":
        result["worlds"].append(path)

with open(os.path.join(WORK, "inventory.json"), "w") as stream:
    json.dump(result, stream, indent=1)
unreal.log_warning("INVENTORY written: {} assets".format(len(assets)))
