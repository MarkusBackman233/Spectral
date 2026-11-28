# Runs inside a full Unreal Editor started by compare_particles.py (through the project's Content/Python/init_unreal.py:
# -ExecutePythonScript would quit the editor before the tick callback runs). Renders reference pictures of particle
# systems for comparing a conversion with the original: each system is spawned alone at the origin of a template
# level (an Emitter actor, the realtime viewport simulates it) and the viewport is saved after the given number of
# seconds into <work>/captures/<name>.png.
import json
import os
import time

import unreal

WORK = os.environ["SPECTRAL_UE_WORK"]
with open(os.path.join(WORK, "capture_job.json")) as stream:
    job = json.load(stream)
OUT = os.path.join(WORK, "captures")
os.makedirs(OUT, exist_ok=True)

level = unreal.get_editor_subsystem(unreal.LevelEditorSubsystem)
actors = unreal.get_editor_subsystem(unreal.EditorActorSubsystem)
editor = unreal.get_editor_subsystem(unreal.UnrealEditorSubsystem)

level.new_level_from_template("/Game/SpectralCapture/Capture", "/Engine/Maps/Templates/Template_Default")
level.editor_set_viewport_realtime(True)
level.editor_set_game_view(True)
editor_world = editor.get_editor_world()

width, height = int(job.get("width", 1280)), int(job.get("height", 720))

shots = job["shots"]
state = {"index": -1, "phase": "start", "until": time.time() + 5.0, "emitter": None, "busy": False, "world": None}


def look(location, aim):
    direction = unreal.Vector(aim[0] - location[0], aim[1] - location[1], aim[2] - location[2])
    rotation = unreal.MathLibrary.make_rot_from_x(direction)
    editor.set_level_viewport_camera_info(unreal.Vector(*location), rotation)


def spawn(path, location):
    # An Emitter actor in the editor world: a realtime viewport simulates it (spawning into Simulate's world from
    # Python returned nothing)
    asset = unreal.EditorAssetLibrary.load_asset(path)
    return actors.spawn_actor_from_object(asset, unreal.Vector(*location)) if asset else None


def remove(emitter):
    if emitter:
        actors.destroy_actor(emitter)


def step(now):
    if state["phase"] == "start":
        state["world"] = editor_world
        # Every system once, far away, so their materials compile during the warm up
        state["warm"] = [spawn(shot["system"], (20000.0 + i * 3000.0, 0.0, 0.0)) for i, shot in enumerate(shots)]
        state["phase"] = "warmup"
        state["until"] = now + job.get("warmup", 90.0)
        return
    if state["phase"] == "warmup":
        for emitter in state["warm"]:
            remove(emitter)
        state["phase"] = "next"
    if state["phase"] == "next":
        state["index"] += 1
        if state["index"] >= len(shots):
            unreal.log_warning("CAPTURE DONE {} shots".format(len(shots)))
            unreal.unregister_slate_post_tick_callback(handle)
            unreal.SystemLibrary.quit_editor()
            return
        shot = shots[state["index"]]
        look(shot["camera"], shot["target"])
        state["emitter"] = spawn(shot["system"], (0.0, 0.0, 0.0))
        emitter = state["emitter"]
        unreal.log_warning("CAPTURE spawned {}: {}".format(shot["system"], emitter.get_name() if emitter else "nothing"))
        state["phase"] = "shoot"
        state["until"] = now + shot["seconds"]
        return
    if state["phase"] == "shoot":
        # The viewport (it shows the simulated world, with its own exposure): the screenshot is written a few
        # frames later. Its field of view is the viewport's 90 degrees horizontal, compare_particles.py crops
        # Spectral's wider view to it
        name = shots[state["index"]]["name"]
        path = os.path.join(OUT, name + ".png")
        if os.path.exists(path):
            os.remove(path)
        if job.get("console_shot"):
            unreal.SystemLibrary.execute_console_command(state["world"], "HighResShot {}x{} filename={}".format(width, height, path.replace("\\", "/")))
        else:
            unreal.AutomationLibrary.take_high_res_screenshot(width, height, path)
        state["phase"] = "collect"
        state["deadline"] = now + 15.0
        state["until"] = now + 0.25
        return
    if state["phase"] == "collect":
        name = shots[state["index"]]["name"]
        written = os.path.exists(os.path.join(OUT, name + ".png"))
        if not written and now < state["deadline"]:
            state["until"] = now + 0.25
            return
        unreal.log_warning("CAPTURE {} {}".format(name, "ok" if written else "not written"))
        remove(state["emitter"])
        state["phase"] = "next"
        state["until"] = now + 0.5


def tick(delta):
    now = time.time()
    # Some editor calls tick Slate themselves, the callback must not run inside itself
    if state["busy"] or now < state["until"]:
        return
    state["busy"] = True
    try:
        step(now)
    except Exception as error:
        unreal.log_error("CAPTURE ERROR {} in {}".format(error, state["phase"]))
        state["phase"] = "next"
    finally:
        state["busy"] = False


handle = unreal.register_slate_post_tick_callback(tick)
