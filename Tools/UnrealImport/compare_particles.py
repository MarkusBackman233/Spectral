"""Side by side pictures of imported particle systems: Unreal's original (left) and Spectral's conversion (right),
from the same camera at the same moment. See Docs/UnrealImport.md, "Particle systems".

  python compare_particles.py --pack "<...>/Content/VFX/Particles" --project "C:/Projects/Spectral/StarterVFX"

Unreal renders in a full editor window (ue_capture.py, a few minutes, most of it compiling the materials the first
time). Spectral renders a copy of the project with only the compared prefabs. Output: <work>/compare/<name>.png.
--skip-unreal reuses the last Unreal captures (after changing the converter or the engine).
"""
import argparse
import json
import math
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw

import unreal_import as ui

WIDTH, HEIGHT = 882, 636  # the Viewport panel of the editor layout the scripts load
PREFIX = "/Game/{mount}/Particles/"

# name, system path in the pack, camera and target in Unreal units (cm, z up, system at the origin), seconds after spawn
# One shot effects are compared a second or so in: Unreal writes its screenshot a few frames after asking
SHOTS = [
    ("fire_small", "Fire/P_Fire_Small", (-300, 0, 110), (0, 0, 50), 4.0),
    ("fire_big", "Fire/P_Fire_Big", (-900, 0, 300), (0, 0, 220), 4.0),
    ("explosion_grenade", "Explosion/P_Explosion_Grenade", (-1100, 0, 300), (0, 0, 180), 1.0),
    ("explosion_big_a", "Explosion/P_Explosion_Big_A", (-2400, 0, 600), (0, 0, 450), 1.5),
    ("smoke_a", "Smoke/P_Smoke_A", (-1200, 0, 300), (0, 0, 300), 6.0),
    ("sparks_a", "Sparks/P_Sparks_A", (-500, 0, 150), (0, 0, 150), 3.0),
    ("leaves_vortex", "Environment/P_Leaves_Vortex", (-900, 0, 250), (0, 0, 200), 6.0),
    ("impact_concrete", "Hit/P_Concrete", (-250, 0, 80), (0, 0, 30), 0.6),
]
SPACING = 300.0  # meters between the compared prefabs in Spectral


def to_spectral(point):
    return np.array([point[0], point[2], -point[1]]) / 100.0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--pack", required=True)
    parser.add_argument("--project", required=True, help="the Spectral project the systems were imported into")
    parser.add_argument("--work")
    parser.add_argument("--mount")
    parser.add_argument("--ue")
    parser.add_argument("--spectral", default=os.path.join(ui.REPO, "x64", "Debug", "Application.exe"))
    parser.add_argument("--only", help="comma separated shot names")
    parser.add_argument("--skip-unreal", action="store_true")
    args = parser.parse_args()
    args.pack = os.path.normpath(args.pack)
    args.project = os.path.normpath(args.project)
    args.mount = (args.mount or ui.detect_mount(args.pack)).strip("/")
    args.pack_name = args.mount.split("/")[-1]
    args.work = os.path.normpath(args.work or os.path.join(os.environ.get("TEMP", "."), "SpectralUnrealImport", args.pack_name))
    args.uproject = os.path.join(args.work, "ueproject", "UnrealImport.uproject")
    args.ue = args.ue or ui.find_unreal()
    args.map = "none"
    shots = [s for s in SHOTS if not args.only or s[0] in args.only.split(",")]
    # Spectral's vertical 90 degrees as Unreal's horizontal angle at this aspect
    fov = math.degrees(2.0 * math.atan(math.tan(math.radians(45.0)) * WIDTH / HEIGHT))

    if not args.skip_unreal:
        job = {"width": WIDTH, "height": HEIGHT, "fov": fov, "warmup": float(os.environ.get("SPECTRAL_CAPTURE_WARMUP", 120.0)),
               "console_shot": bool(os.environ.get("SPECTRAL_CAPTURE_CONSOLE")), "shots": [
            {"name": n, "system": PREFIX.format(mount=args.mount) + path, "camera": list(c), "target": list(t), "seconds": s}
            for n, path, c, t, s in shots]}
        ui.save_json(os.path.join(args.work, "capture_job.json"), job, 2)
        project_root = os.path.dirname(args.project)
        try:
            ui.step_setup(argparse.Namespace(**dict(vars(args), project=os.path.join(args.work, "compare_scratch"))))
            editor = os.path.join(os.path.dirname(args.ue), "UnrealEditor.exe")
            env = dict(os.environ, SPECTRAL_UE_WORK=args.work, SPECTRAL_UE_CAPTURE="1")
            # -ExecutePythonScript quits the editor when the script returns, before its tick callback runs. A project
            # startup script keeps the editor open; it only runs the capture when started from here
            startup = os.path.join(args.work, "ueproject", "Content", "Python")
            os.makedirs(startup, exist_ok=True)
            with open(os.path.join(startup, "init_unreal.py"), "w") as stream:
                stream.write("import os\nif os.environ.get('SPECTRAL_UE_CAPTURE'):\n    exec(open(r'{}').read())\n".format(
                    os.path.join(ui.HERE, "ue_capture.py")))
            print("unreal: rendering {} shots in an editor window".format(len(shots)), flush=True)
            with open(os.path.join(args.work, "unreal_capture.log"), "w", encoding="utf-8", errors="replace") as stream:
                subprocess.run([editor, args.uproject, "-nosplash", "-nop4", "-stdout", "-FullStdOutLogOutput"], stdout=stream, stderr=subprocess.STDOUT,
                               env=env, check=False, timeout=3600)
        finally:
            ui.remove_junction(args)

    # Spectral: a copy of the project whose start scene holds only the compared prefabs, far apart
    copy = os.path.join(args.work, "compare_project")
    if os.path.exists(copy):
        shutil.rmtree(copy)
    shutil.copytree(args.project, copy, ignore=shutil.ignore_patterns("*.gi", "*.navmesh"))
    objects = []
    for i, (name, path, _, _, _) in enumerate(shots):
        m = np.eye(4)
        m[3, :3] = [i * SPACING, 0.0, 0.0]
        objects.append({"Name": path.split("/")[-1], "IsPrefab": True, "Matrix": ui.flat(m), "LocalMatrix": ui.flat(m), "Components": [], "Children": []})
    ground = np.diag([len(shots) * SPACING + 100.0, 0.1, 200.0, 1.0])
    ground[3, :3] = [(len(shots) - 1) * SPACING * 0.5, -0.1, 0.0]
    scene = dict(ui.MINIMAL_SCENE, SceneName="Compare")
    scene["GameObjects"] = ui.MINIMAL_SCENE["GameObjects"] + [
        {"Name": "Ground", "Matrix": ui.flat(ground), "LocalMatrix": ui.flat(ground), "Children": [],
         "Components": [{"Name": "Mesh Component", "Mesh": "Default Cube", "Material": "Particles_Ground.material",
                         "Physics Type": 0, "Mass": 1.0, "Kinematic": False, "Visible": True}]}] + objects
    ui.save_json(os.path.join(copy, "Scenes", "Compare.json"), scene, 4)
    description = os.path.join(copy, "Project_Description.json")
    ui.save_json(description, dict(ui.load_json(description), LastScene="Compare.json"), 4)

    out = os.path.join(args.work, "spectral_captures")
    os.makedirs(out, exist_ok=True)
    layout = os.path.join(ui.REPO, "x64", "Debug", "imgui.ini")
    # Fullscreen play at the capture's size: the game fills the window (the Viewport panel shows a part of a
    # window sized render, its middle isn't the camera's)
    lines = ["ini " + layout.replace("\\", "/"), "window {} {}".format(WIDTH, HEIGHT), "fullscreen on", "wait 60"]
    for i, (name, _, camera, target, seconds) in enumerate(shots):
        offset = np.array([i * SPACING, 0.0, 0.0])
        c, t = to_spectral(camera) + offset, to_spectral(target) + offset
        lines += ["camera {} {} {} {} {} {}".format(*np.round(c, 3), *np.round(t, 3)), "wait 3", "play",
                  "waitseconds {}".format(seconds), "shot " + name, "stop", "wait 5"]
    lines.append("quit")
    script = os.path.join(args.work, "compare_script.txt")
    with open(script, "w") as stream:
        stream.write("\n".join(lines) + "\n")
    with open(os.path.join(args.work, "spectral_compare.log"), "w", encoding="utf-8", errors="replace") as stream:
        subprocess.run([args.spectral, copy, "-editorscript", script, "-scriptout", out], cwd=os.path.dirname(args.spectral),
                       stdout=stream, stderr=subprocess.STDOUT, env=ui.spectral_environment(), check=False, timeout=1800)

    # Side by side
    compare = os.path.join(args.work, "compare")
    os.makedirs(compare, exist_ok=True)
    for name, *_ in shots:
        left_path = os.path.join(args.work, "captures", name + ".png")
        right_path = os.path.join(out, name + ".bmp")
        canvas = Image.new("RGB", (WIDTH * 2, HEIGHT), (0, 0, 0))
        if os.path.exists(left_path):
            canvas.paste(Image.open(left_path).convert("RGB").resize((WIDTH, HEIGHT)), (0, 0))
        if os.path.exists(right_path):
            # The viewport panel of the editor window
            shot = Image.open(right_path).convert("RGB").resize((WIDTH, HEIGHT))
            # Unreal's viewport is 90 degrees horizontal, Spectral's camera 90 degrees vertical (wider here): the
            # middle of Spectral's picture is what Unreal sees
            keep = HEIGHT / WIDTH
            w, h = WIDTH * keep, HEIGHT * keep
            shot = shot.crop((round((WIDTH - w) / 2), round((HEIGHT - h) / 2), round((WIDTH + w) / 2), round((HEIGHT + h) / 2)))
            canvas.paste(shot.resize((WIDTH, HEIGHT), Image.LANCZOS), (WIDTH, 0))
        draw = ImageDraw.Draw(canvas)
        draw.text((8, 8), "Unreal  " + name, fill=(255, 255, 0))
        draw.text((WIDTH + 8, 8), "Spectral  " + name, fill=(255, 255, 0))
        canvas.save(os.path.join(compare, name + ".png"))
    print("compare:", compare, flush=True)


if __name__ == "__main__":
    main()
