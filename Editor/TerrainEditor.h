#pragma once
#include "Vector3.h"
#include "TerrainComponent.h"
#include <memory>
#include <functional>
#include <random>
#include <string>
#include <unordered_map>

class GameObject;
class UndoTerrain;

// The terrain editing mode (Inspector > Terrain > Edit Terrain): sculpt, paint layers, cut holes, paint grass, scatter
// meshes and run the whole terrain generators. The rest of the editor is hidden while it is open. Every stroke is one
// undo step that only keeps the rectangle it touched
class TerrainEditor
{
public:
	TerrainEditor(TerrainComponent* terrainComponent);
	~TerrainEditor();

	// False when the user closed the terrain editor
	bool Update();

	enum class Tool
	{
		Sculpt,
		Paint,
		Holes,
		Grass,
		Details,
		Segments,	// Grow or shrink the terrain in squares
		Generate,
		Settings,
		Count,
	};

	enum class SculptMode
	{
		Raise,		// Ctrl lowers, Shift smooths
		Smooth,
		Flatten,	// To the height where the stroke started
		SetHeight,	// To a set height, Shift + click picks it
		Noise,
		Terrace,
		Erode,
		Ramp,		// Drag from start to end
		Count,
	};

private:
	// The terrain self test (-terraintest) drives the brushes
	friend class Editor;
	// "terrainpaint" in editor scripts
	friend class EditorScript;

	TerrainComponent* GetTerrain() const;

	// ---- UI
	void ToolBar();
	void BrushSettings(bool showStrength = true);
	void SculptPanel(TerrainComponent& terrain);
	void PaintPanel(TerrainComponent& terrain);
	void HolesPanel(TerrainComponent& terrain);
	void GrassPanel(TerrainComponent& terrain);
	void DetailsPanel(TerrainComponent& terrain);
	void SegmentsPanel(TerrainComponent& terrain);
	// The segment tool in the viewport: + squares around the terrain to add, Ctrl + click removes
	void UpdateSegments(TerrainComponent& terrain);
	void GeneratePanel(TerrainComponent& terrain);
	void ViewPanel(TerrainComponent& terrain);
	void Shortcuts();

	// ---- Brush strokes
	bool IsBrushTool() const;
	void UpdateBrush(TerrainComponent& terrain);
	void BeginStroke(TerrainComponent& terrain, const Math::Vector3& center);
	void ApplyStroke(TerrainComponent& terrain, const Math::Vector3& center, float deltaTime);
	void EndStroke(TerrainComponent& terrain);
	float Falloff(float normalizedDistance) const;

	void Sculpt(TerrainData& data, const Math::Vector3& center, float deltaTime, bool invert, bool smooth);
	void Paint(TerrainComponent& terrain, TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase);
	void CutHoles(TerrainData& data, const Math::Vector3& center, bool fill);
	void PaintGrass(TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase);
	void PaintDetails(TerrainComponent& terrain, TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase);
	void ApplyRamp(TerrainData& data, const Math::Vector3& start, const Math::Vector3& end);
	// Painted meshes keep their height over the ground after sculpting
	void SnapDetails(TerrainData& data, const TerrainRect& vertices);

	// Whole terrain operations with an undo step for the maps they change (MapBits)
	enum MapBits
	{
		MapHeights = 1,
		MapPaint = 2,
		MapHoles = 4,
		MapGrass = 8,
		MapDetails = 16,
	};
	void RunWholeTerrain(TerrainComponent& terrain, int maps, const std::function<void(TerrainData&)>& operation);

	// Inspector settings edited in this window get an undo step like the inspector's
	void BeginSettingsEdit(TerrainComponent& terrain);
	void EndSettingsEdit(TerrainComponent& terrain);

	GameObject* m_object;

	Tool m_tool = Tool::Sculpt;
	SculptMode m_sculptMode = SculptMode::Raise;

	struct Brush
	{
		float Radius = 12.0f;
		float Strength = 0.5f;
		float Hardness = 0.35f;
	};
	Brush m_brush;

	// Tool settings
	float m_targetHeight = 0.0f;
	bool m_onlyRaise = false;
	bool m_onlyLower = false;
	float m_noiseScale = 12.0f;
	float m_terraceStep = 3.0f;
	float m_terraceSharpness = 0.7f;
	int m_layer = 0;
	float m_paintOpacity = 1.0f;
	bool m_ruleBrush = false;
	int m_grassType = 0;
	float m_grassDensity = 1.0f;
	int m_detailType = 0;
	bool m_eraseOnlySelected = true;

	// Brush state
	bool m_hasHit = false;
	Math::Vector3 m_hitLocal;
	bool m_stroking = false;
	float m_strokeTarget = 0.0f;
	Math::Vector3 m_rampStart;
	std::shared_ptr<TerrainData> m_snapshot; // The maps the stroke changes, as they were at its start
	// Paint strokes: how far each cell has gone from its weights at the stroke's start towards the painted ones
	// (0..255). It only grows, up to the brush falloff at the cell, so the falloff stays a soft edge however long the
	// brush is held or dragged
	std::vector<uint8_t> m_paintProgress;
	TerrainRect m_strokeVertices;
	TerrainRect m_strokeCells;
	bool m_detailsChanged = false;
	std::unordered_map<long long, std::vector<Math::Vector3>> m_detailGrid; // Painted mesh positions for the spacing test
	float m_detailGridCell = 2.0f;

	std::mt19937 m_random;
	std::string m_settingsBefore;
	bool m_settingsEditing = false;
	const TerrainComponent* m_settingsTerrain = nullptr;
	bool m_showHelp = false;
	// Self test: the brush is drawn at m_hitLocal without the mouse
	bool m_pinBrush = false;
};
