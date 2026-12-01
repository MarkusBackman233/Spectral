#pragma once
#include <map>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>
#include "Vector3.h"
#include "src/IMGUI/imgui.h"

// "-editorscript <file>" plays a script of mouse and keyboard input into the running editor, so a tool can be tried
// without a person at the mouse: real clicks and keys go through ImGui and the engine input like a user's would.
// "-scriptout <folder>" is where screenshots go (default: script_out next to the executable). One command per line,
// # starts a comment. Commands run one per frame, the input of a command stays until another changes it:
//   wait <frames>                    do nothing for a while (the editor keeps running)
//   waitseconds <s>                  the same for a time on the wall clock (catching an effect at a moment)
//   window <width> <height>          size of the editor window's client area
//   layout                           level builder window on the left, viewport filling the rest, every frame
//   ini <file>                       loads a window layout (imgui.ini) to try things in, it is never saved
//   levelbuilder                     opens the level builder
//   camera <px py pz> <tx ty tz>     editor camera at p looking at t
//   prefabcamera <px py pz> <tx ty tz>  the same for the selected tab of the prefab / effect editor window
//   move <x> <y>                     mouse to a window pixel (same pixels as the screenshots)
//   play / stop                      starts and stops the game
//   fullscreen <on|off>              play mode: fullscreen, or in the viewport panel
//   select <name>                    selects a scene object by name
//   buildgame <folder>               File > Build Game into the folder with the dialog's defaults (waits for it)
//   origin <main|prefab>             later move/moveto pixels are the main window's or the prefab editor's OS window's
//   aim <x y z>                      mouse to where a world point is on screen
//   moveto <x> <y> <frames> / aimto <x y z> <frames>   the same, moving there over several frames (drags)
//   down / up / click / dblclick     left mouse button
//   rdown / rup                      right mouse button
//   wheel <delta>                    mouse wheel (scrolls panels, and the game reads it; ctrl+click a field to type a value)
//   key <name>                       press and release: a-z, 0-9, enter, escape, backspace, delete, tab, space,
//                                    pageup, pagedown, up, down, left, right, [, ], -, =, f1-f12
//   hold <ctrl|shift|alt> / release <ctrl|shift|alt>
//   type <text>                      characters into the focused text field
//   shot <name>                      saves the editor window to <out>/<name>.bmp, other OS windows of the editor
//                                    (the prefab editor) to <out>/<name>_window<n>.bmp
//   dump                             logs the level builder state and every brush (name, bounds, solids)
//   viewmode <default|unlit|lighting|indirect>   the viewport's view mode (indirect shows GI leaks)
//   bakegi                           bakes the GI volume and waits until it is done (the scene's .gi is not touched)
//   savegi <file>                    saves the GI volume's baked data to <out>/<file>
//   openeffect <file>                opens an effect (e.g. Fire.vfx) in the effect editor tab of the prefab window
//   openprefab <file>                opens a prefab (e.g. Guard.prefab) in the prefab editor window
//   placeprobes                      Tools > Place Reflection Probes
//   importfolder <folder>            asset browser folder that later imports are saved in (created if missing)
//   import <file>                    imports a file like dropping it on the editor (models, animations, textures...),
//                                    models without the import window, with the settings below
//   importsplit on|off               models: one .model per object in the file (children of one object) or one model
//   importmaterial <name>|none       models: this .material on every mesh instead of the file's materials
//   terrainpaint <layer> <radius> <hardness> <strength> <steps> <x y z> <object>   a terrain paint dab at a world
//                                    point, held for <steps> 60 fps steps (opens the terrain editor on that object)
//   terraintoggle <grounddetails|grass> <on|off> <object>   a terrain's ground details or all its grass types
//   terrainview<none|layers|slope|lod>   the terrains' debug view (layers = paint weights in colors)
//   log <text>                   writes the text to the log
//   profile <frames> <name>          vsync off, GPU profiler on, measures the next frames (the script waits) and writes
//                                    <out>/<name>.txt: frame time average / 95%, GPU ms + draws per pass, CPU stages
//   quit                             closes the editor
class EditorScript
{
public:
	// Called right after the ImGui backend's new frame, before ImGui::NewFrame, so the scripted mouse wins over the
	// real cursor position the backend reads
	void Step();
	// After ImGui::NewFrame: window layout
	void LateStep();
	bool IsRunning() const { return m_loaded && m_line < m_lines.size(); }

private:
	void Load();
	void RunCommand(const std::string& line);
	void SetMouse(float x, float y);
	void SetButton(int button, bool down);
	void SetKey(const std::string& name, bool down);
	void ApplyLayout();

	bool m_loaded = false;
	bool m_enabled = false;
	std::vector<std::string> m_lines;
	size_t m_line = 0;
	int m_wait = 0;
	std::chrono::steady_clock::time_point m_waitUntil; // waitseconds
	bool m_waitForBake = false;

	// "profile": frames left to measure and the sums
	void ProfileFrame();
	int m_profileFrames = 0;
	std::string m_profileName;
	struct ProfileStats
	{
		std::vector<float> FrameTimes;
		std::vector<std::string> GpuOrder, CpuOrder;
		std::map<std::string, double> Gpu, GpuDraws, GpuTriangles, Cpu;
		double GpuFrame = 0.0, Draws = 0.0, Triangles = 0.0;
		int Samples = 0;
		int Skip = 20;
		std::chrono::steady_clock::time_point Last;
	} m_profile;
	int m_frame = 0;
	std::filesystem::path m_outDirectory;

	// Added to move and moveto positions ("origin prefab": pixels of the prefab editor's window)
	ImVec2 m_origin = ImVec2(0.0f, 0.0f);
	float m_mouseX = 0.0f;
	// Where the raw mouse movement was last sent from
	float m_rawMouseX = 0.0f;
	float m_rawMouseY = 0.0f;
	float m_mouseY = 0.0f;
	bool m_buttons[2] = { false, false };
	bool m_layout = false;
	bool m_focused = false;

	// Mouse moving over several frames
	int m_moveFrames = 0;
	int m_moveFrame = 0;
	float m_moveFromX = 0.0f, m_moveFromY = 0.0f;
	float m_moveToX = 0.0f, m_moveToY = 0.0f;
	bool m_moveAim = false;
	Math::Vector3 m_aimFrom, m_aimTo;

	// Keys pressed with "key" are released a few frames later
	std::vector<std::pair<std::string, int>> m_pendingReleases;
	std::vector<std::string> m_heldModifiers;
};
