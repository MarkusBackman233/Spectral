# Runs inside Unreal, started by unreal_import.py. Exports static meshes as FBX and textures as PNG (the source art
# of uncooked assets) as listed in <work>/export_job.json: {"out": folder, "meshes": [...], "textures": [...]}
import json
import os

import unreal

WORK = os.environ["SPECTRAL_UE_WORK"]
with open(os.path.join(WORK, "export_job.json")) as stream:
    job = json.load(stream)
out = job["out"]
os.makedirs(os.path.join(out, "meshes"), exist_ok=True)
os.makedirs(os.path.join(out, "textures"), exist_ok=True)


def export(asset, filename, options=None, quiet=False):
    task = unreal.AssetExportTask()
    task.object = asset
    task.filename = filename
    task.automated = True
    task.prompt = False
    task.replace_identical = True
    if options is not None:
        task.options = options
    if not unreal.Exporter.run_asset_export_task(task) or not os.path.exists(filename):
        if not quiet:
            unreal.log_error("EXPORT FAILED {}".format(asset.get_path_name()))
        return False
    return True


done = failed = 0
for path in job.get("meshes", []):
    mesh = unreal.EditorAssetLibrary.load_asset(path)
    options = unreal.FbxExportOption()
    options.collision = False
    options.level_of_detail = False
    options.vertex_color = True
    options.ascii = False
    ok = export(mesh, os.path.join(out, "meshes", mesh.get_name() + ".fbx"), options)
    done, failed = done + ok, failed + (not ok)

for path in job.get("textures", []):
    texture = unreal.EditorAssetLibrary.load_asset(path)
    png = os.path.join(out, "textures", texture.get_name() + ".png")
    # Float sources (RGBA16F flip books) have no PNG exporter, EXR keeps them with their alpha
    ok = export(texture, png, quiet=True)
    if not ok:
        ok = export(texture, os.path.join(out, "textures", texture.get_name() + ".exr"))
    done, failed = done + ok, failed + (not ok)

unreal.log_warning("EXPORT DONE {} ok, {} failed".format(done, failed))
