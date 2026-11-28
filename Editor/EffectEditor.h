#pragma once
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include "Effect.h"

class EffectComponent;

// The effect editor's contents, drawn in a tab of the prefab editor's window (PrefabEditor opens .vfx files as effect
// tabs with a preview world). Niagara-like: the emitter stack (parameters, emitters, their modules by stage and their
// renderers), the selected module's settings with an animate button next to every value (Constant, Random, Curve,
// Random Curve, Parameter), a curve and gradient editor for the value being animated, and the preview's playback.
// Edits change the shared EffectAsset right away (running effects in the scene follow), undo keeps snapshots.
class EffectEditor
{
public:
	explicit EffectEditor(std::shared_ptr<EffectAsset> asset);

	// The tab's contents. drawViewport draws the preview into the space it is given. Returns true when Save was asked
	bool Draw(EffectComponent* preview, const std::function<void()>& drawViewport, bool keyboardFocus);
	void Undo();
	// The file was saved or reloaded: undo keeps going from the current state
	void Rebase();

	struct CurveView
	{
		bool Fit = true;
		float TimeMin = 0.0f, TimeMax = 1.0f;
		float ValueMin = 0.0f, ValueMax = 1.0f;
		int Curve = 0;				// 0 = A, 1 = B (random curves)
		int Key = -1;
		int Component = 0;
		int Dragging = 0;			// 0 none, 1 key, 2 arrive tangent, 3 leave tangent
		bool Visible[4] = { true, true, true, true };
	};

private:
	enum class Kind { None, Properties, Module, Renderer };
	struct Selection
	{
		int Emitter = 0;
		Kind What = Kind::Properties;
		int Index = 0;
		int Param = -1;				// the value shown in the curve editor
	};

	void DrawToolbar(EffectComponent* preview, bool& save);
	void DrawStack(EffectComponent* preview);
	void DrawDetails();
	void DrawCurvePanel();
	bool DrawModuleParams(Fx::Module& module);
	// A file slot (texture, material, model) or an emitter name (Source): a button that opens a searchable list
	bool FilePicker(std::string& text, const char* name);
	bool ValueEditor(Fx::Value& value, const Fx::ParamInfo& info, int paramIndex);
	bool CurveEditor(Fx::Value& value, const Fx::ParamInfo& info);
	// Colors: one bar with color stops instead of a curve per channel
	bool GradientEditor(Fx::Value& value);
	Fx::Module* SelectedModule();
	std::vector<std::string> ParameterNames() const;
	void Edited();
	void CommitUndo();

	std::shared_ptr<EffectAsset> m_asset;
	Selection m_selection;
	CurveView m_curve;
	std::vector<std::string> m_undo;
	std::string m_stable;		// the asset at the last undo step
	bool m_changed = false;
	float m_seekTime = 0.0f;
	bool m_motionChosen = false;	// the preview motion's default was picked (Circle for effects with ribbons)
	// The open file picker's list, read from the project folder when it opens
	std::vector<std::pair<std::string, std::string>> m_pickerFiles;	// file name, folder (relative)
	char m_pickerFilter[96] = {};
	char m_renameBuffer[128] = {};
	int m_renaming = -1;
};
