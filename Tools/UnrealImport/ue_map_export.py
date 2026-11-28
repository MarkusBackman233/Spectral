# Runs inside Unreal, started by unreal_import.py. Writes the static mesh placements (also instanced meshes, with
# per object material overrides) and the point / spot lights of <job>["map"] to <work>/map.json
import json
import os

import unreal

WORK = os.environ["SPECTRAL_UE_WORK"]
with open(os.path.join(WORK, "job.json")) as stream:
    job = json.load(stream)

unreal.EditorLoadingAndSavingUtils.load_map(job["map"])
actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem).get_all_level_actors()


def matrix_of(transform):
    # FMatrix is row vector style like Spectral: rows are x, y, z axes and the translation (cm)
    m = transform.to_matrix()
    return [[row.x, row.y, row.z, row.w] for row in (m.x_plane, m.y_plane, m.z_plane, m.w_plane)]


placements = []
lights = []
for actor in actors:
    for component in actor.get_components_by_class(unreal.StaticMeshComponent):
        mesh = component.get_editor_property("static_mesh")
        if mesh is None or not component.is_visible():
            continue
        defaults = [slot.get_editor_property("material_interface") for slot in mesh.get_editor_property("static_materials")]
        materials = []
        for index, material in enumerate(component.get_materials()):
            default = defaults[index] if index < len(defaults) else None
            materials.append(material.get_path_name() if material and material != default else None)
        entry = {"actor": actor.get_actor_label(), "mesh": mesh.get_path_name(), "materials": materials}
        if isinstance(component, unreal.InstancedStaticMeshComponent):
            for i in range(component.get_instance_count()):
                placements.append(dict(entry, matrix=matrix_of(component.get_instance_transform(i, True))))
        else:
            placements.append(dict(entry, matrix=matrix_of(component.get_world_transform())))
    for component in actor.get_components_by_class(unreal.PointLightComponent):
        color = component.get_editor_property("light_color")
        spot = isinstance(component, unreal.SpotLightComponent)
        lights.append({
            "actor": actor.get_actor_label(),
            "spot": spot,
            "matrix": matrix_of(component.get_world_transform()),
            "color": [color.r, color.g, color.b],
            "intensity": component.get_editor_property("intensity"),
            "units": str(component.get_editor_property("intensity_units")),
            "radius": component.get_editor_property("attenuation_radius"),
            "outer_cone": component.get_editor_property("outer_cone_angle") if spot else 0.0,
            "visible": component.is_visible(),
        })

with open(os.path.join(WORK, "map.json"), "w") as stream:
    json.dump({"placements": placements, "lights": lights}, stream)
unreal.log_warning("MAP EXPORT {} placements, {} lights".format(len(placements), len(lights)))
